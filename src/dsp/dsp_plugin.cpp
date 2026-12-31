// vxt-module/dsp_plugin.cpp — Phase 2 Roland V-Synth XT Schwung Sound Generator (api_version: 2)
//
// Features:
//   - 3-core forked child process (Core 0: XtSynth A, Core 1: XtSynth B, Core 2: ARM64 ESP JIT FX + async loader,
//     Core 3: 100% untouched for Move SPI IRQ/driver)
//   - 512 real factory patches pre-indexed at boot (< 50 ms) + optional user .p00 patches in banks/
//   - Async background patch loader (previous patch keeps playing cleanly with ZERO audio dropout!)
//   - Persistent binary wave cache in /data/UserData/.../vxt/cache/ (BACKING/ENSEMBLE: ~5 ms cached!)
//   - 163 real V-Synth XT parameters unified across DSP, OLED (ui_hierarchy), module.json, and web_ui.html
//   - Live Time Trip Pad (trip_x / trip_y / trip_k) + Web UI playable keyboard (note_on / note_off)
//   - Strict Schwung realtime safety: ZERO malloc/free/new/delete, I/O, locks, or logs in RT callbacks.
//
// SPDX-License-Identifier: GPL-3.0-only

#include "plugin_api_v1.h"
#include "vxt_audio_load.h"
#include "vxt_params.h"
#include "vxt_wave_cache.h"

#if !defined(__linux__)
#error "vxt dsp_plugin.cpp targets Ableton Move (aarch64 Linux)."
#endif

#include "XtAnalog.h"
#include "XtCosm.h"
#include "XtEnvelope.h"
#include "XtFiles.h"
#include "XtFirmware.h"
#include "XtFxControl.h"
#include "XtLfo.h"
#include "XtMsm.h"
#include "XtMultiBandPlayer.h"
#include "XtOsc.h"
#include "XtPatch.h"
#include "XtPresetWaves.h"
#include "XtSoloEncoder.h"
#include "XtSynth.h"

#include "esp_native.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <sched.h>
#include <string>
#include <sys/mman.h>
#include <sys/wait.h>
#include <thread>
#include <time.h>
#include <unistd.h>
#include <unordered_map>
#include <vector>

namespace {

constexpr int kSampleRate = MOVE_SAMPLE_RATE;          // 44100 Hz (native V-Synth XT rate)
constexpr int kBlockFrames = MOVE_FRAMES_PER_BLOCK;    // 128 frames (2902.5 us)
constexpr uint32_t kEspClocks = 768;
constexpr uint32_t kEspLg2Eram = 19;
constexpr uint32_t kAudioRingCap = 8192;               // ~186 ms capacity
constexpr uint32_t kTargetPrefill = 1024;              // ~23.2 ms cushion against startup JIT/load spikes
constexpr uint32_t kMidiRingCap = 512;
constexpr int kMaxBanks = 8;
constexpr int kBankSize = 128;
constexpr double kPeriodUs = 1e6 * kBlockFrames / kSampleRate;

inline uint64_t monotonicMs() {
    struct timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ull + (uint64_t)(ts.tv_nsec / 1000000);
}

std::atomic<bool> g_romReady { false };

struct MidiEvent {
    uint8_t data[3];
    uint8_t len;
};

struct SharedState {
    // SPSC Audio ring (child -> Move SPI callback)
    std::atomic<uint32_t> audioWrite { 0 };
    std::atomic<uint32_t> audioRead { 0 };
    int16_t audio[kAudioRingCap * 2] = {};

    // SPSC MIDI ring (Move SPI callback -> child)
    std::atomic<uint32_t> midiWrite { 0 };
    std::atomic<uint32_t> midiRead { 0 };
    MidiEvent midi[kMidiRingCap] = {};

    // Control state (lock-free atomics)
    std::atomic<int32_t> patchWanted { 0 };
    std::atomic<int32_t> patchCurrent { 0 };
    std::atomic<int32_t> patchCount { 512 };
    std::atomic<int32_t> loading { 1 };
    std::atomic<int32_t> octaveTranspose { 0 };
    std::atomic<uint32_t> allNotesOffReq { 0 };
    std::atomic<uint32_t> tripDirty { 0 };
    std::atomic<uint32_t> tripKnobDirty { 0 };
    std::atomic<int32_t> params[P_COUNT] = {};
    std::atomic<uint32_t> paramDirty { 0 };
    std::atomic<uint32_t> shutdown { 0 };
    std::atomic<uint32_t> ready { 0 };
    std::atomic<uint32_t> errorCode { 0 }; // 0=ok, 1=rom_missing, 2=rom_failed

    // Fixed-size text metadata (double-buffered patchName for tear-free reads)
    char patchName[2][32] = { "Loading...", "Loading..." };
    std::atomic<uint32_t> patchNameIdx { 0 };
    char patchNames[kMaxBanks * kBankSize][20] = {};
    std::atomic<uint64_t> lastBankSelectMs { 0 };
    std::atomic<int32_t> lastBankSelectIdx { 0 };
    char statusText[48] = "Starting...";
    // Pre-indexed JSON arrays of up to 128 patch names per bank (served to web_ui.html instantly!)
    // Worst-case 128 * (16 chars + quotes + comma + escapes) ~= 2.6 KB -> 3072 B safe headroom.
    char bankNamesJson[kMaxBanks][3072] = {};

    // User sample (VariPhrase WAV/AIFF/VPW) slots for OSC 1 & OSC 2
    char samplePath[2][320] = {};
    char sampleInfo[2][96] = {};
    char samplePeaks[2][68] = {};
    char sampleEvents[2][1024] = {};
    std::atomic<uint32_t> sampleReqGen[2] = {};
    std::atomic<uint32_t> sampleClearReq[2] = {};
    std::atomic<uint32_t> sampleTruncReq[2] = {};
    std::atomic<uint32_t> sampleSaveReq[2] = {};
    std::atomic<uint32_t> sampleRevertReq[2] = {};
    std::atomic<uint32_t> eventEditGen[2] = {};
    std::atomic<int32_t> eventEditOp[2] = {};  // 1=add, 2=del
    std::atomic<int32_t> eventEditPos[2] = {}; // 0..1000 permille
    std::atomic<int32_t> truncStart[2] = { 0, 0 };
    std::atomic<int32_t> truncEnd[2] = { 1000, 1000 };
    std::atomic<uint32_t> rescanReq { 0 };
    char userSamplesJson[8192] = "[]";

    // Telemetry
    std::atomic<uint32_t> cpuPctX10 { 0 };
    std::atomic<uint32_t> underruns { 0 };
    std::atomic<uint32_t> cacheHits { 0 };
};

struct Instance {
    SharedState* shm = nullptr;
    pid_t childPid = -1;
    uint32_t prefilled = 0;
    char romPath[320] = {};
    char diskPath[320] = {};
    char banksDir[320] = {};
    char cacheDir[320] = {};
    char samplesDir[320] = {};
};

const host_api_v1_t* g_host = nullptr;

void setText(char* dst, size_t cap, const char* src) {
    if (!cap) return;
    size_t i = 0;
    for (; i + 1 < cap && src && src[i]; ++i) dst[i] = src[i];
    dst[i] = '\0';
}

void pushMidi(SharedState* shm, const uint8_t* msg, int len) {
    const uint32_t mw = shm->midiWrite.load(std::memory_order_relaxed);
    const uint32_t mr = shm->midiRead.load(std::memory_order_acquire);
    if (mw - mr >= kMidiRingCap) return;
    MidiEvent& ev = shm->midi[mw % kMidiRingCap];
    ev.len = (uint8_t)std::min(len, 3);
    ev.data[0] = msg[0];
    ev.data[1] = msg[1];
    ev.data[2] = (len >= 3) ? msg[2] : 0;
    shm->midiWrite.store(mw + 1, std::memory_order_release);
}

void pinCore(int core) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(core, &set);
    sched_setaffinity(0, sizeof(set), &set);
}

void pinCores0to2() {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(0, &set);
    CPU_SET(1, &set);
    CPU_SET(2, &set);
    sched_setaffinity(0, sizeof(set), &set);
}

bool loadVSynthRom(const char* path) {
    if (!(xtLoadTables(path) && xtMbLoadTables(path) && xtEnvLoadTables(path) && xtLfoLoadTables(path)
          && xtOscLoadTables(path) && xtCosmLoadTables(path) && xtAnalogLoadTables(path) && xtMsmLoadTables(path)
          && xtFwOpen(path))) {
        return false;
    }
    std::vector<uint32_t> ks;
    if (xtFwEnvKeyScales(ks)) xtEnvSetKeyScales(ks.data());
    std::vector<float> ts;
    if (xtFwOscTimeKeyScales(ts)) xtOscSetTimeKeyScales(ts.data());
    if (xtFwOscWaveGains(ts)) xtOscSetWaveGains(ts.data());
    if (xtFwOscOutGains(ts)) xtOscSetOutGains(ts.data());
    if (xtFwOscPitchRatios(ts)) xtOscSetPitchRatios(ts.data());
    if (xtFwCosmKeySquares(ts)) xtCosmSetKeySquares(ts.data());
    std::vector<uint8_t> mxSlots;
    std::vector<int16_t> mxSens;
    if (xtFwMatrixTables(mxSlots, mxSens)) xtOscSetMatrixTables(mxSlots.data(), mxSens.data());
    g_romReady.store(true, std::memory_order_release);
    return true;
}

// =========================================================================
// ARM64 JIT ESP4 Effects Unit (gearmulator + asmjit via esp-native)
// =========================================================================
class EspNativeFxUnit {
public:
    struct BusAdapter : XtFxControl::Bus {
        EspNativeChip* chip = nullptr;
        void write(uint8_t cmd, uint16_t idx, uint32_t word) override {
            esp_native_host_write(chip, 0x2003, cmd);
            for (uint32_t k = 0; k < 4; ++k)
                esp_native_host_write(chip, idx * 4u + k, (uint8_t)(word >> (8u * k)));
        }
        uint32_t read(uint16_t idx) override {
            esp_native_host_write(chip, 0x2003, 0x37);
            for (uint32_t k = 0; k < 4; ++k)
                esp_native_host_write(chip, idx * 4u + k, 0);
            uint32_t w = 0;
            for (uint32_t k = 0; k < 4; ++k)
                w |= (uint32_t)esp_native_host_read(chip, idx * 4u + k) << (8u * k);
            return w;
        }
        void wait(uint32_t samples) override {
            int32_t zeros[8] = {}, dac[8] = {}, dma[8] = {};
            uint64_t edges = 0, falls = 0;
            const uint32_t n = std::min<uint32_t>(samples, 2048);
            for (uint32_t i = 0; i < n; ++i)
                esp_native_run_audio_frame(chip, kEspClocks, zeros, nullptr, dac, dma, &edges, &falls);
        }
    };

    explicit EspNativeFxUnit(const char* romPath)
        : chip_(esp_native_create(kEspLg2Eram, 1 /* JIT */, 0 /* sync compile */)) {
        if (!chip_) return;
        esp_native_set_external_clock(chip_, 1);
        bus_.chip = chip_;
        ctl_ = std::make_unique<XtFxControl>(romPath, &bus_, xtVSynthFx());
        if (ctl_->ok()) {
            ctl_->loadPatch();
            settle(128);
        }
    }

    ~EspNativeFxUnit() {
        ctl_.reset();
        if (chip_) esp_native_destroy(chip_);
    }

    bool ok() const { return chip_ && ctl_ && ctl_->ok(); }

    void applyPatchEffects(const std::vector<XtPatchFx>& fxList) {
        if (!ok()) return;
        for (const auto& kv : fxList) ctl_->set(kv.id, kv.value);
        ctl_->loadPatch();
        settle(96);
    }

    void settle(int frames) {
        if (!chip_) return;
        int32_t zeros[8] = {}, dac[8] = {}, dma[8] = {};
        uint64_t edges = 0, falls = 0;
        for (int i = 0; i < frames; ++i) {
            if (ctl_) ctl_->pump();
            esp_native_run_audio_frame(chip_, kEspClocks, zeros, nullptr, dac, dma, &edges, &falls);
        }
    }

    void processStereo(const float* inL, const float* inR, float* outL, float* outR, int frames,
                       float mfxSend, float choSend, float revSend) {
        if (!ok()) {
            std::memcpy(outL, inL, (size_t)frames * sizeof(float));
            std::memcpy(outR, inR, (size_t)frames * sizeof(float));
            return;
        }
        constexpr float kBusScale = 0x1p30f;
        int32_t inW[kBlockFrames * 8];
        int32_t dac[kBlockFrames * 8];
        int32_t dma[kBlockFrames * 8];
        for (int i = 0; i < frames; ++i) {
            const float l = std::clamp(inL[i], -1.0f, 1.0f);
            const float r = std::clamp(inR[i], -1.0f, 1.0f);
            const float mono = 0.5f * (l + r);
            inW[8 * i + 0] = XtFxUnit::toChip(l * kBusScale * (1.0f - mfxSend)) << 8;
            inW[8 * i + 1] = XtFxUnit::toChip(r * kBusScale * (1.0f - mfxSend)) << 8;
            inW[8 * i + 2] = XtFxUnit::toChip(mono * kBusScale * revSend) << 8;
            inW[8 * i + 3] = XtFxUnit::toChip(mono * kBusScale * choSend) << 8;
            inW[8 * i + 4] = XtFxUnit::toChip(l * kBusScale * mfxSend) << 8;
            inW[8 * i + 5] = XtFxUnit::toChip(r * kBusScale * mfxSend) << 8;
            inW[8 * i + 6] = 0;
            inW[8 * i + 7] = 0;
        }
        uint64_t edges = 0, falls = 0;
        esp_native_run_audio_frames(chip_, (uint32_t)frames, kEspClocks, inW, nullptr, dac, dma, &edges, &falls);
        for (int i = 0; i < frames; ++i) {
            const int32_t l = (dac[8 * i + 0] >> 8) + (dac[8 * i + 2] >> 8);
            const int32_t r = (dac[8 * i + 1] >> 8) + (dac[8 * i + 3] >> 8);
            outL[i] = (float)l * 0x1p-23f;
            outR[i] = (float)r * 0x1p-23f;
        }
    }

private:
    EspNativeChip* chip_ = nullptr;
    BusAdapter bus_;
    std::unique_ptr<XtFxControl> ctl_;
};

// =========================================================================
// Factory + User Patch Library with Persistent Binary Wave Cache
// =========================================================================
struct LoadedPatch {
    int index = 0;
    std::string name;
    XtControls ctl;
    std::shared_ptr<const XtEncoded> waves[2];
    std::vector<XtPatchFx> fxList;
    bool ok = false;
};

class PatchLibrary {
public:
    bool open(const char* diskPath, const char* banksDir, const char* cacheDir, SharedState* shm) {
        cacheDir_ = cacheDir ? cacheDir : "";
        if (!cacheDir_.empty()) vxtcache::ensureDir(cacheDir_);

        if (diskPath && access(diskPath, R_OK) == 0 && disk_.open(diskPath)) {
            std::string why;
            if (preset_.build(disk_, &why)) {
                hasDisk_ = true;
                for (const auto& e : disk_.list("Internal.prj/Patch")) {
                    if (!e.isDir && hasSuffixCI(e.name, ".p00")) {
                        PatchRef ref;
                        ref.isUser = false;
                        ref.diskEntry = e;
                        const auto b = disk_.read(e);
                        ref.name = xtPatchName(b.data(), b.size());
                        if (ref.name.empty()) ref.name = e.name;
                        patches_.push_back(std::move(ref));
                    }
                }
                std::sort(patches_.begin(), patches_.end(), [](const auto& a, const auto& b) {
                    return a.diskEntry.name < b.diskEntry.name;
                });

                for (const auto& e : disk_.list("Internal.prj/Wave")) {
                    if (!e.isDir && e.name.size() >= 3 && std::isdigit((unsigned char)e.name[0])) {
                        const int num = std::atoi(e.name.c_str());
                        if (num > 0) waveEntries_[num] = e;
                    }
                }
            }
        }

        // Optional user .p00 patches from banks/
        if (banksDir && banksDir[0]) {
            if (DIR* d = opendir(banksDir)) {
                std::vector<std::string> userFiles;
                while (dirent* ent = readdir(d)) {
                    std::string fn = ent->d_name;
                    if (hasSuffixCI(fn, ".p00")) userFiles.push_back(std::string(banksDir) + "/" + fn);
                }
                closedir(d);
                std::sort(userFiles.begin(), userFiles.end());
                for (const auto& path : userFiles) {
                    if ((int)patches_.size() >= kMaxBanks * kBankSize) break;
                    PatchRef ref;
                    ref.isUser = true;
                    ref.userPath = path;
                    auto b = readFile(path);
                    ref.name = xtPatchName(b.data(), b.size());
                    if (ref.name.empty()) ref.name = "User";
                    patches_.push_back(std::move(ref));
                }
            }
        }

        // Populate pre-indexed bank name JSON arrays for instant Web UI patch browser!
        for (int b = 0; b < kMaxBanks; ++b) setText(shm->bankNamesJson[b], sizeof(shm->bankNamesJson[b]), "[]");
        const int banks = std::min(kMaxBanks, std::max(1, ((int)patches_.size() + kBankSize - 1) / kBankSize));
        for (int b = 0; b < banks; ++b) {
            std::string json = "[";
            const int start = b * kBankSize;
            const int end = std::min((int)patches_.size(), start + kBankSize);
            for (int i = start; i < end; ++i) {
                setText(shm->patchNames[i], sizeof(shm->patchNames[i]), patches_[(size_t)i].name.c_str());
                if (i > start) json += ",";
                json += "\"";
                for (char ch : patches_[(size_t)i].name) {
                    if (ch == '"' || ch == '\\') { json += '\\'; json += ch; }
                    else if ((unsigned char)ch >= 32 && (unsigned char)ch < 127) json += ch;
                }
                json += "\"";
            }
            json += "]";
            setText(shm->bankNamesJson[b], sizeof(shm->bankNamesJson[b]), json.c_str());
        }
        shm->patchCount.store((int)patches_.size(), std::memory_order_release);
        return !patches_.empty();
    }

    int count() const { return (int)patches_.size(); }

    LoadedPatch loadPatch(int idx, SharedState* shm, const std::atomic<uint32_t>& wantedGen, uint32_t myGen) {
        LoadedPatch out;
        out.index = idx;
        if (idx < 0 || idx >= (int)patches_.size()) return out;
        const auto& ref = patches_[(size_t)idx];
        std::vector<uint8_t> bytes = ref.isUser ? readFile(ref.userPath) : disk_.read(ref.diskEntry);
        XtPatchFile pf;
        std::string why;
        if (!xtPatchRead(bytes.data(), bytes.size(), pf, &why)) return out;

        XtControls base;
        out.ctl = xtPatchControls(pf.store, 0, base);
        out.fxList = xtPatchEffects(pf.store);
        out.name = pf.name.empty() ? ref.name : pf.name;

        for (int osc = 0; osc < 2; ++osc) {
            if (wantedGen.load(std::memory_order_relaxed) != myGen) return out; // cancelled by newer request!
            XtOscControls& oc = (osc == 0) ? static_cast<XtOscControls&>(out.ctl) : out.ctl.osc2;
            if (!oc.on || oc.oscType != 1) continue;
            const int wn = xtPatchWaveNumber(pf.store, 0, osc);
            if (wn <= 0) continue;
            auto loaded = loadWave(wn, shm);
            if (loaded.first) {
                xtWaveOntoControls(loaded.second, oc);
                out.waves[osc] = loaded.first;
            } else {
                oc.oscType = 0;
            }
        }
        out.ok = true;
        return out;
    }

private:
    struct PatchRef {
        bool isUser = false;
        XtDiskImage::Entry diskEntry;
        std::string userPath;
        std::string name;
    };

    static bool hasSuffixCI(const std::string& s, const char* suf) {
        const size_t n = std::strlen(suf);
        if (s.size() < n) return false;
        for (size_t i = 0; i < n; ++i)
            if (std::tolower((unsigned char)s[s.size() - n + i]) != std::tolower((unsigned char)suf[i])) return false;
        return true;
    }

    static std::vector<uint8_t> readFile(const std::string& path) {
        FILE* f = std::fopen(path.c_str(), "rb");
        if (!f) return {};
        std::fseek(f, 0, SEEK_END);
        const long sz = std::ftell(f);
        if (sz <= 0) { std::fclose(f); return {}; }
        std::fseek(f, 0, SEEK_SET);
        std::vector<uint8_t> d((size_t)sz);
        const size_t got = std::fread(d.data(), 1, (size_t)sz, f);
        std::fclose(f);
        if (got != (size_t)sz) return {};
        return d;
    }

    std::pair<std::shared_ptr<XtEncoded>, XtWaveFile> loadWave(int slotNum, SharedState* shm) {
        auto it = memCache_.find(slotNum);
        if (it != memCache_.end()) {
            shm->cacheHits.fetch_add(1, std::memory_order_relaxed);
            return it->second;
        }
        if (!hasDisk_) return {};
        auto eIt = waveEntries_.find(slotNum);
        if (eIt == waveEntries_.end()) return {};

        const auto entryBytes = disk_.read(eIt->second);
        const uint8_t* ptr = entryBytes.data();
        size_t sz = entryBytes.size();
        if (hasSuffixCI(eIt->second.name, ".w00")) {
            std::string why;
            auto link = xtWaveLinkRead(entryBytes.data(), entryBytes.size(), &why);
            if (!link) return {};
            const XtPresetWave* pw = preset_.wave(link->number);
            if (!pw) return {};
            const auto& d = disk_.bytes();
            if (pw->at + pw->bytes > d.size()) return {};
            ptr = d.data() + pw->at;
            sz = pw->bytes;
        }

        XtWaveFile wf;
        std::string why;
        if (!xtWaveRead(ptr, sz, wf, &why) || wf.frames <= 0 || wf.channels <= 0) return {};

        std::shared_ptr<XtEncoded> enc;
        const bool isBand = (wf.encodeType == 3 || wf.encodeType == 5);
        std::string cpath;
        if (isBand && !cacheDir_.empty()) {
            cpath = vxtcache::cachePath(cacheDir_, slotNum, wf.encodeType, wf.channels, wf.frames);
            enc = vxtcache::loadBands(cpath);
            if (enc) shm->cacheHits.fetch_add(1, std::memory_order_relaxed);
        }

        if (!enc) {
            std::vector<std::vector<float>> chans((size_t)wf.channels);
            for (int c = 0; c < wf.channels; ++c) chans[(size_t)c].reserve((size_t)wf.frames);
            for (long i = 0; i < wf.frames; ++i)
                for (int c = 0; c < wf.channels; ++c)
                    chans[(size_t)c].push_back(wf.pcm[(size_t)i * (size_t)wf.channels + (size_t)c] / 32768.0f);

            enc = xtSynthEncode(chans, kSampleRate, wf.encodeType, 64, &why, 16, nullptr,
                                 wf.vpdt.empty() ? nullptr : &wf.vpdt);
            if (!enc) return {};
            if (isBand && !cpath.empty()) vxtcache::saveBands(cpath, *enc);
        }

        xtWaveOntoEncoded(wf, *enc);
        if (memCache_.size() >= 48) memCache_.erase(memCache_.begin());
        memCache_[slotNum] = { enc, wf };
        return memCache_[slotNum];
    }

    XtDiskImage disk_;
    XtPresetWaves preset_;
    bool hasDisk_ = false;
    std::string cacheDir_;
    std::vector<PatchRef> patches_;
    std::map<int, XtDiskImage::Entry> waveEntries_;
    std::unordered_map<int, std::pair<std::shared_ptr<XtEncoded>, XtWaveFile>> memCache_;
};

XtControls builtinPreset(int idx, std::string& name) {
    XtControls c;
    c.on = true; c.tvaOn = true; c.attack = 4; c.decay = 40; c.sustain = 127; c.release = 48;
    c.tvaLevel = 115; c.mfxSend = 127; c.chorusSend = 48; c.reverbSend = 64; c.oscType = 0;
    const int p = ((idx % 4) + 4) % 4;
    if (p == 0) { name = "SuperSaw"; c.ana.wave = 11; c.ana.fat = 85; c.cosm[0].on = true; c.cosm[0].cutoff = 96; c.cosm[0].reso = 40; }
    else if (p == 1) { name = "Analog Sub"; c.ana.wave = 0; c.ana.subOctave = 1; c.ana.subLevel = 90; c.cosm[0].on = true; c.cosm[0].cutoff = 78; c.cosm[0].reso = 55; }
    else if (p == 2) { name = "Dual COSM"; c.ana.wave = 11; c.ana.fat = 70; c.osc2.on = true; c.osc2.oscType = 0; c.osc2.ana.wave = 1; c.mod.on = true; c.mod.type = 1; c.cosm[0].on = true; c.cosm[0].cutoff = 85; c.cosm[0].reso = 60; c.cosm[1].on = true; c.cosm[1].type = 13; c.cosm[1].odDrive = 60; }
    else { name = "JP Pad"; c.ana.wave = 11; c.ana.fat = 100; c.attack = 55; c.release = 80; c.cosm[0].on = true; c.cosm[0].cutoff = 68; c.cosm[0].reso = 25; c.chorusSend = 96; c.reverbSend = 96; }
    return c;
}

void pushControlsToShm(SharedState* shm, const XtControls& c) {
    int32_t vals[P_COUNT];
    for (int i = 0; i < P_COUNT; ++i) vals[i] = shm->params[i].load(std::memory_order_relaxed);
    vxtExtractParams(c, vals);
    for (int i = 0; i < P_COUNT; ++i) shm->params[i].store(vals[i], std::memory_order_relaxed);
}

void applyShmToControls(const SharedState* shm, XtControls& c) {
    int32_t vals[P_COUNT];
    for (int i = 0; i < P_COUNT; ++i) vals[i] = shm->params[i].load(std::memory_order_relaxed);
    vxtApplyParams(vals, c);
}

struct CoreWorker {
    std::thread th;
    std::mutex mtx;
    std::condition_variable cv;
    uint32_t req = 0;
    std::atomic<uint32_t> ack { 0 };
    bool stop = false;
    std::function<void()> task;

    explicit CoreWorker(int core) {
        th = std::thread([this, core] {
            struct sched_param sp{};
            sched_setscheduler(0, SCHED_OTHER, &sp);
            pinCore(core);
            uint32_t seen = 0;
            for (;;) {
                uint32_t r = 0;
                {
                    std::unique_lock<std::mutex> lk(mtx);
                    cv.wait(lk, [&] { return stop || req != seen; });
                    if (stop) break;
                    r = req;
                }
                if (task) task();
                seen = r;
                ack.store(seen, std::memory_order_release);
            }
        });
    }
    ~CoreWorker() {
        {
            std::lock_guard<std::mutex> lk(mtx);
            stop = true;
        }
        cv.notify_all();
        if (th.joinable()) th.join();
    }
    void dispatch() {
        {
            std::lock_guard<std::mutex> lk(mtx);
            ++req;
        }
        cv.notify_one();
    }
    void wait() {
        uint32_t target = 0;
        {
            std::lock_guard<std::mutex> lk(mtx);
            target = req;
        }
        int spins = 0;
        while (ack.load(std::memory_order_acquire) != target) {
            if (++spins < 2000) {
#if defined(__aarch64__)
                __asm__ volatile("yield");
#endif
            } else {
                std::this_thread::yield();
            }
        }
    }
};

// =========================================================================
// User Sample Library (WAV / AIFF / VPW) + VariPhrase Async Encoder
// =========================================================================
struct LoadedUserSample {
    int osc = 0;
    std::string path;
    std::string base;
    std::shared_ptr<XtEncoded> enc;
    std::string peaks;
    std::string eventsJson;
    std::string info;
    int origKey = -1; // >= 0 if specified by .vpw or VXT .wav
    int loopStartPm = -1, loopEndPm = -1, loopMode = -1;
    bool ok = false;
    std::string err;
};

// Build compact JSON array of active event positions (0..1000 permille) for web_ui.html
std::string eventsJsonOf(const XtEncoded& enc) {
    if (enc.type == 0 || enc.frames <= 0 || enc.vpdt.empty()) return "[]";
    const auto all = xtVpdtEvents(enc.vpdt, enc.type, enc.channels);
    if (all.empty()) return "[]";
    std::vector<int32_t> active;
    if (!enc.vpno.empty() && enc.vpnoCount > 0) {
        for (int i = 0; i < enc.vpnoCount && (size_t)i < enc.vpno.size(); ++i) {
            const uint16_t idx = enc.vpno[(size_t)i];
            if (idx < all.size()) active.push_back(all[idx]);
        }
    } else {
        active = all;
    }
    if (active.empty()) return "[]";
    std::sort(active.begin(), active.end());
    active.erase(std::unique(active.begin(), active.end()), active.end());
    const double denom = (double)enc.frames * 16.0;
    std::string out = "[";
    for (size_t i = 0; i < active.size() && i < 180; ++i) {
        const int pm = std::clamp((int)std::lround((double)active[i] * 1000.0 / denom), 0, 1000);
        char num[12];
        const int n = std::snprintf(num, sizeof(num), "%s%d", i ? "," : "", pm);
        if (out.size() + (size_t)n + 2 >= 1020) break;
        out.append(num, (size_t)n);
    }
    out += "]";
    return out;
}

int encEnumToXtType(int e) {
    static constexpr int kMap[4] = { 0, 1, 3, 5 }; // LITE, SOLO, BACKING, ENSEMBLE
    return kMap[std::clamp(e, 0, 3)];
}

const char* encTypeLabel(int t) {
    if (t == 0) return "LITE";
    if (t == 1) return "SOLO";
    if (t == 3) return "BACK";
    if (t == 5) return "ENS";
    return "PCM";
}

std::string sampleInfoOf(const std::string& base, const XtEncoded& enc, const char* tag, float normDb) {
    const double secs = (double)enc.frames / (double)kSampleRate;
    char extra[32] = {};
    if (tag && tag[0]) std::snprintf(extra, sizeof(extra), " · %s", tag);
    char gainTxt[20] = {};
    if (std::abs(normDb) >= 0.2f) std::snprintf(gainTxt, sizeof(gainTxt), " · %+.1fdB", normDb);
    char evTxt[20] = {};
    if (enc.type != 0 && enc.vpnoCount > 0) std::snprintf(evTxt, sizeof(evTxt), " · %dev", enc.vpnoCount);
    char infoBuf[96];
    std::snprintf(infoBuf, sizeof(infoBuf), "%s · %s · %.2fs%s%s%s · %dch",
                  base.c_str(), encTypeLabel(enc.type), secs, evTxt, extra, gainTxt, enc.channels);
    return infoBuf;
}

bool isAudioFileName(const std::string& fn) {
    if (fn.empty() || fn[0] == '.') return false;
    return vxtaudio::hasSuffixCI(fn, ".wav") || vxtaudio::hasSuffixCI(fn, ".aif")
        || vxtaudio::hasSuffixCI(fn, ".aiff") || vxtaudio::hasSuffixCI(fn, ".vpw");
}

void collectSamplesRecursive(const std::string& dir, int depth, std::vector<std::string>& out, size_t maxCount) {
    if (depth < 0 || out.size() >= maxCount) return;
    DIR* d = opendir(dir.c_str());
    if (!d) return;
    std::vector<std::string> subdirs;
    std::vector<std::string> files;
    while (dirent* ent = readdir(d)) {
        const char* n = ent->d_name;
        if (!n || n[0] == '.') continue;
        std::string full = dir + "/" + n;
        struct stat st{};
        if (stat(full.c_str(), &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) subdirs.push_back(std::move(full));
        else if (S_ISREG(st.st_mode) && isAudioFileName(n)) files.push_back(std::move(full));
    }
    closedir(d);
    std::sort(files.begin(), files.end());
    for (auto& f : files) {
        if (out.size() >= maxCount) break;
        out.push_back(std::move(f));
    }
    std::sort(subdirs.begin(), subdirs.end());
    for (const auto& sd : subdirs) {
        if (out.size() >= maxCount) break;
        collectSamplesRecursive(sd, depth - 1, out, maxCount);
    }
}

void jsonEscapeAppend(std::string& dst, const std::string& s) {
    for (char ch : s) {
        if (ch == '"' || ch == '\\') { dst += '\\'; dst += ch; }
        else if ((unsigned char)ch >= 32 && (unsigned char)ch < 127) dst += ch;
    }
}

void scanUserSamples(const char* samplesDir, SharedState* shm) {
    std::vector<std::string> found;
    constexpr size_t kMaxList = 72;
    collectSamplesRecursive("/data/UserData/UserLibrary/Samples/VXT", 2, found, kMaxList);
    if (samplesDir && samplesDir[0]) collectSamplesRecursive(samplesDir, 3, found, kMaxList);
    collectSamplesRecursive("/data/UserData/UserLibrary/Samples", 3, found, kMaxList);
    collectSamplesRecursive("/data/UserData/UserLibrary/Recordings", 2, found, kMaxList);
    // Deduplicate (VXT/ is also under Samples/)
    std::vector<std::string> uniq;
    for (auto& p : found) {
        if (std::find(uniq.begin(), uniq.end(), p) == uniq.end()) uniq.push_back(std::move(p));
    }
    found.swap(uniq);

    std::string json = "[";
    bool first = true;
    for (const auto& path : found) {
        std::string entry;
        if (!first) entry += ",";
        entry += "{\"p\":\"";
        jsonEscapeAppend(entry, path);
        entry += "\",\"n\":\"";
        jsonEscapeAppend(entry, vxtaudio::baseName(path));
        entry += "\"}";
        if (json.size() + entry.size() + 2 >= sizeof(shm->userSamplesJson)) break;
        json += entry;
        first = false;
    }
    json += "]";
    setText(shm->userSamplesJson, sizeof(shm->userSamplesJson), json.c_str());
}

std::string resolveSamplePath(const std::string& raw, const char* samplesDir) {
    if (raw.empty()) return "";
    if (access(raw.c_str(), R_OK) == 0) return raw;
    if (raw[0] != '/') {
        if (samplesDir && samplesDir[0]) {
            std::string p1 = std::string(samplesDir) + "/" + raw;
            if (access(p1.c_str(), R_OK) == 0) return p1;
        }
        std::string p2 = std::string("/data/UserData/UserLibrary/Samples/") + raw;
        if (access(p2.c_str(), R_OK) == 0) return p2;
    }
    return raw;
}

LoadedUserSample loadUserSampleFile(int osc, const std::string& rawPath, int encEnum, int depth,
                                    bool autoTrim, bool autoNorm, int tStartPm, int tEndPm,
                                    const char* samplesDir, const char* cacheDir, SharedState* shm) {
    LoadedUserSample res;
    res.osc = osc;
    res.path = resolveSamplePath(rawPath, samplesDir);
    res.base = vxtaudio::baseName(res.path);

    uint64_t fsize = 0;
    int64_t fmtime = 0;
    if (!vxtaudio::fileStat(res.path, fsize, fmtime)) {
        res.err = "File not found";
        return res;
    }
    if (fsize == 0 || fsize > (64u << 20)) {
        res.err = "File too large (>64 MB)";
        return res;
    }

    FILE* f = std::fopen(res.path.c_str(), "rb");
    if (!f) { res.err = "Cannot open file"; return res; }
    std::vector<uint8_t> bytes((size_t)fsize);
    const size_t got = std::fread(bytes.data(), 1, (size_t)fsize, f);
    std::fclose(f);
    if (got != (size_t)fsize) { res.err = "Read error"; return res; }

    int xtType = encEnumToXtType(encEnum);
    std::string why;
    float normDb = 0.0f;
    bool didTrim = false;
    bool didRange = false;

    // 1. Native V-Synth .vpw OR V-Synth-tagged .wav (with vpsc chunk — restores events, loop, key!)
    const bool isVpw = vxtaudio::hasSuffixCI(res.path, ".vpw");
    const bool isVxtTaggedWav = !isVpw && xtWaveEncodeType(bytes.data(), bytes.size()).has_value();
    if (isVpw || isVxtTaggedWav) {
        XtWaveFile wf;
        if (!xtWaveRead(bytes.data(), bytes.size(), wf, &why) || wf.frames <= 0 || wf.channels <= 0) {
            res.err = why.empty() ? "Invalid VXT wave" : why;
            return res;
        }
        xtType = wf.encodeType;
        std::vector<std::vector<float>> chans((size_t)wf.channels);
        for (int c = 0; c < wf.channels; ++c) chans[(size_t)c].reserve((size_t)wf.frames);
        for (long i = 0; i < wf.frames; ++i)
            for (int c = 0; c < wf.channels; ++c)
                chans[(size_t)c].push_back(wf.pcm[(size_t)i * (size_t)wf.channels + (size_t)c] / 32768.0f);
        res.enc = xtSynthEncode(chans, kSampleRate, xtType, depth, &why, 16, nullptr,
                                wf.vpdt.empty() ? nullptr : &wf.vpdt);
        if (!res.enc) { res.err = why.empty() ? "VPW encode failed" : why; return res; }
        xtWaveOntoEncoded(wf, *res.enc);
        res.origKey = wf.originalKey;
        if (wf.frames > 1) {
            res.loopStartPm = std::clamp((int)std::lround((double)wf.loopStart * 1000.0 / (double)(wf.frames - 1)), 0, 1000);
            res.loopEndPm = std::clamp((int)std::lround((double)wf.loopEnd * 1000.0 / (double)(wf.frames - 1)), 0, 1000);
            res.loopMode = std::clamp(wf.fwdMode, 0, 2);
        }
    } else {
        // 2. User WAV / AIFF / AIFC (with optional Truncate, Auto-Trim, and Peak Normalize)
        const std::string keyStr = res.path + "|" + std::to_string(fsize) + "|" + std::to_string(fmtime)
                                 + "|t" + (autoTrim ? "1" : "0") + "|n" + (autoNorm ? "1" : "0")
                                 + "|r" + std::to_string(tStartPm) + "-" + std::to_string(tEndPm);
        const uint64_t hash = vxtaudio::fnv64(keyStr.data(), keyStr.size());
        const bool isBand = (xtType == 3 || xtType == 5);
        std::string cpath;
        if (isBand && cacheDir && cacheDir[0]) {
            vxtcache::ensureDir(cacheDir);
            cpath = vxtcache::userCachePath(cacheDir, hash, xtType, depth);
            res.enc = vxtcache::loadBands(cpath);
            if (res.enc) shm->cacheHits.fetch_add(1, std::memory_order_relaxed);
        }
        if (!res.enc) {
            vxtaudio::DecodedAudio dec;
            if (!vxtaudio::decodeAudioBytes(bytes.data(), bytes.size(), dec, &why)) {
                res.err = why;
                return res;
            }
            if (tStartPm > 0 || tEndPm < 1000) didRange = vxtaudio::trimRange(dec, tStartPm, tEndPm);
            if (autoTrim) didTrim = vxtaudio::trimSilence(dec, -48.0f, 8);
            if (autoNorm) normDb = vxtaudio::normalizeAudio(dec, -0.5f);
            res.enc = xtSynthEncode(dec.channels, dec.sampleRate, xtType, depth, &why, dec.bits);
            if (!res.enc) { res.err = why.empty() ? "VariPhrase encode failed" : why; return res; }
            if (isBand && !cpath.empty()) vxtcache::saveBands(cpath, *res.enc);
        }
    }

    res.peaks = vxtaudio::buildPeaksHex(res.enc->samples.data(), res.enc->frames, res.enc->channels);
    res.eventsJson = eventsJsonOf(*res.enc);
    const char* tag = didRange ? "TRUNC" : (didTrim ? "TRIM" : "");
    res.info = sampleInfoOf(res.base, *res.enc, tag, normDb);
    res.ok = true;
    return res;
}

// Edit VariPhrase events (vpdt in SOLO via full re-encode, vpno mask in BACK/ENS instantaneously!)
LoadedUserSample editUserSampleEvents(int osc, const std::string& path,
                                      const std::shared_ptr<XtEncoded>& curEnc,
                                      int op, int posPm, int depth) {
    LoadedUserSample res;
    res.osc = osc;
    res.path = path;
    res.base = vxtaudio::baseName(path);
    if (!curEnc || curEnc->type == 0 || curEnc->frames <= 0 || curEnc->vpdt.empty()) {
        res.err = "No VariPhrase events (use SOLO/BACK/ENS)";
        return res;
    }
    const auto all = xtVpdtEvents(curEnc->vpdt, curEnc->type, curEnc->channels);
    if (all.size() < 2) {
        res.err = "Event list empty";
        return res;
    }
    const int32_t target16 = (int32_t)std::clamp<int64_t>(
        (int64_t)std::lround((double)std::clamp(posPm, 0, 1000) * (double)curEnc->frames * 16.0 / 1000.0),
        0, (int64_t)curEnc->frames * 16);

    if (curEnc->type == 1) {
        // SOLO: edit exact vpdt event list and re-encode with xtSynthEncode(..., &events)
        std::vector<int32_t> evs = all;
        if (op == 1) { // ADD
            for (int32_t e : evs) {
                if (std::abs((int64_t)e - (int64_t)target16) < 32 * 16) {
                    res.err = "Event already exists here";
                    return res;
                }
            }
            evs.push_back(target16);
            std::sort(evs.begin(), evs.end());
        } else if (op == 2) { // DELETE (never remove start 0 or end frames*16)
            if (evs.size() <= 2) {
                res.err = "Cannot delete start/end events";
                return res;
            }
            size_t best = 1;
            int64_t bestD = std::abs((int64_t)evs[1] - (int64_t)target16);
            for (size_t i = 2; i + 1 < evs.size(); ++i) {
                const int64_t d = std::abs((int64_t)evs[i] - (int64_t)target16);
                if (d < bestD) { bestD = d; best = i; }
            }
            evs.erase(evs.begin() + (ptrdiff_t)best);
        }
        std::vector<std::vector<float>> chans((size_t)curEnc->channels);
        for (int c = 0; c < curEnc->channels; ++c) chans[(size_t)c].resize((size_t)curEnc->frames);
        for (long i = 0; i < curEnc->frames; ++i)
            for (int c = 0; c < curEnc->channels; ++c)
                chans[(size_t)c][(size_t)i] = curEnc->samples[(size_t)i * (size_t)curEnc->channels + (size_t)c] / 32768.0f;
        std::string why;
        res.enc = xtSynthEncode(chans, kSampleRate, 1, depth, &why, 16, &evs);
        if (!res.enc) { res.err = why.empty() ? "Event re-encode failed" : why; return res; }
    } else {
        // BACKING / ENSEMBLE: modify vpno mask in place (copy XtEncoded to avoid racing audio thread!)
        auto copy = std::make_shared<XtEncoded>(*curEnc);
        copy->wave.vpdt = copy->vpdt.data();
        copy->wave.vpdtBytes = copy->vpdt.size();
        xtMbAttach(copy->bands, copy->wave);
        std::vector<uint16_t> no;
        for (int i = 0; i < copy->vpnoCount && (size_t)i < copy->vpno.size(); ++i) no.push_back(copy->vpno[(size_t)i]);
        if (no.empty()) for (size_t i = 0; i < all.size(); ++i) no.push_back((uint16_t)i);

        if (op == 1) { // ADD: restore nearest hidden vpdt event into vpno
            size_t bestIdx = all.size();
            int64_t bestD = INT64_MAX;
            for (size_t i = 0; i < all.size(); ++i) {
                if (std::find(no.begin(), no.end(), (uint16_t)i) != no.end()) continue;
                const int64_t d = std::abs((int64_t)all[i] - (int64_t)target16);
                if (d < bestD) { bestD = d; bestIdx = i; }
            }
            if (bestIdx >= all.size()) {
                res.err = "All detected events active (Add custom needs SOLO)";
                return res;
            }
            no.push_back((uint16_t)bestIdx);
            std::sort(no.begin(), no.end());
        } else if (op == 2) { // DELETE nearest inner event from vpno
            if (no.size() <= 2) {
                res.err = "Cannot delete start/end events";
                return res;
            }
            size_t bestPos = 1;
            int64_t bestD = std::abs((int64_t)all[no[1]] - (int64_t)target16);
            for (size_t i = 2; i + 1 < no.size(); ++i) {
                const int64_t d = std::abs((int64_t)all[no[i]] - (int64_t)target16);
                if (d < bestD) { bestD = d; bestPos = i; }
            }
            no.erase(no.begin() + (ptrdiff_t)bestPos);
        }
        copy->vpno = std::move(no);
        copy->vpnoCount = (int)copy->vpno.size();
        res.enc = std::move(copy);
    }

    res.peaks = vxtaudio::buildPeaksHex(res.enc->samples.data(), res.enc->frames, res.enc->channels);
    res.eventsJson = eventsJsonOf(*res.enc);
    res.info = sampleInfoOf(res.base, *res.enc, op == 1 ? "+EV" : "-EV", 0.0f);
    res.ok = true;
    return res;
}

void applyVirtualSampleControls(int osc, XtControls& c, const SharedState* shm, long waveFrames) {
    XtOscControls& oc = (osc == 0) ? static_cast<XtOscControls&>(c) : c.osc2;
    const int strtP = (osc == 0) ? P_OSC1_STRT : P_OSC2_STRT;
    const int lstP  = (osc == 0) ? P_OSC1_LST  : P_OSC2_LST;
    const int lenP  = (osc == 0) ? P_OSC1_LEN  : P_OSC2_LEN;
    const int strt = std::clamp(shm->params[strtP].load(std::memory_order_relaxed), 0, 1000);
    const int lst  = std::clamp(shm->params[lstP].load(std::memory_order_relaxed), 0, 1000);
    const int len  = std::clamp(shm->params[lenP].load(std::memory_order_relaxed), 0, 1000);
    if (waveFrames > 0) oc.startOffset = (int)((int64_t)waveFrames * strt / 1000);
    oc.loopStart = lst / 1000.0f;
    oc.loopEnd   = len / 1000.0f;
}

// =========================================================================
// Forked Child Process Main (cores 0, 1, 2; core 3 untouched for Move SPI)
// =========================================================================
[[noreturn]] void childMain(SharedState* shm, const char* romPath, const char* diskPath,
                            const char* banksDir, const char* cacheDir, const char* samplesDir) {
    struct sched_param sp{};
    sched_setscheduler(0, SCHED_OTHER, &sp);
    pinCores0to2();

    if (access(romPath, R_OK) != 0) {
        shm->errorCode.store(1, std::memory_order_release);
        setText(shm->statusText, sizeof(shm->statusText), "Missing rom.2.bin");
        _exit(1);
    }
    setText(shm->statusText, sizeof(shm->statusText), "Loading ROM...");
    if (!loadVSynthRom(romPath)) {
        shm->errorCode.store(2, std::memory_order_release);
        setText(shm->statusText, sizeof(shm->statusText), "ROM load failed");
        _exit(2);
    }

    setText(shm->statusText, sizeof(shm->statusText), "Indexing patches...");
    PatchLibrary lib;
    const bool hasLib = lib.open(diskPath, banksDir, cacheDir, shm);
    const int totalPatches = hasLib ? lib.count() : 4;
    shm->patchCount.store(totalPatches, std::memory_order_release);

    vxtcache::ensureDir(samplesDir);
    scanUserSamples(samplesDir, shm);

    setText(shm->statusText, sizeof(shm->statusText), "Init ESP JIT...");
    auto fxUnit = std::make_unique<EspNativeFxUnit>(romPath);

    pinCore(0);
    XtSynth s0, s1;
    s0.prepare(kSampleRate); s1.prepare(kSampleRate);
    s0.useBusSink(false); s1.useBusSink(false);

    XtControls curCtl;
    uint8_t noteOwner[128] = {};
    uint8_t notePlayed[128] = {};
    uint8_t noteActive[128] = {};
    int rr = 0;
    bool prevFxOn = false;
    bool prevSingleSynth = false;

    float L0[kBlockFrames] = {}, R0[kBlockFrames] = {};
    float L1[kBlockFrames] = {}, R1[kBlockFrames] = {};
    float fxInL[kBlockFrames] = {}, fxInR[kBlockFrames] = {};
    float fxOutL[kBlockFrames] = {}, fxOutR[kBlockFrames] = {};
    std::atomic<float> mfxSend { 1.0f }, choSend { 0.35f }, revSend { 0.45f };

    // Async background loader state (patches + user VariPhrase samples)
    std::mutex loaderMtx;
    std::condition_variable loaderCv;
    std::atomic<bool> loaderStop { false };
    std::atomic<uint32_t> wantedGen { 0 };
    std::atomic<int> wantedIdx { 0 };
    std::unique_ptr<LoadedPatch> completedPatch;
    int lastRequestedPatch = -1;

    uint32_t seenSampleReq[2] = { 0, 0 };
    uint32_t queuedSampleGen[2] = { 0, 0 };
    std::string queuedSamplePath[2];
    int queuedSampleEnc[2] = { 1, 1 };
    int queuedSampleDep[2] = { 64, 64 };
    bool queuedSampleTrim[2] = { true, true };
    bool queuedSampleNorm[2] = { true, true };
    int queuedSampleT0[2] = { 0, 0 };
    int queuedSampleT1[2] = { 1000, 1000 };
    std::unique_ptr<LoadedUserSample> completedSample[2];
    std::shared_ptr<XtEncoded> activeUserEnc[2];
    long userWaveFrames[2] = { 0, 0 };
    uint32_t seenEventEdit[2] = { 0, 0 };
    int nextUserWaveId = 10000;
    struct PendingWorkerJob {
        int kind = 0; // 0=none, 1=eventEdit, 2=saveWave
        int osc = 0;
        int op = 0;
        int posPm = 0;
        int depth = 64;
        std::string path;
        std::shared_ptr<XtEncoded> enc;
        int origKey = 60, tempo = 1200000, fwdMode = 1, bwdMode = 1;
        int64_t loopStart = 0, loopEnd = 0;
    };
    PendingWorkerJob queuedJob;
    bool hasQueuedJob = false;
    std::string savedNotice;
    int lastEnc[2] = { shm->params[P_OSC1_ENC].load(std::memory_order_relaxed),
                       shm->params[P_OSC2_ENC].load(std::memory_order_relaxed) };
    int lastDep[2] = { shm->params[P_OSC1_EDEP].load(std::memory_order_relaxed),
                       shm->params[P_OSC2_EDEP].load(std::memory_order_relaxed) };
    int lastTrim[2] = { shm->params[P_OSC1_TRIM].load(std::memory_order_relaxed),
                        shm->params[P_OSC2_TRIM].load(std::memory_order_relaxed) };
    int lastNorm[2] = { shm->params[P_OSC1_NORM].load(std::memory_order_relaxed),
                        shm->params[P_OSC2_NORM].load(std::memory_order_relaxed) };
    bool pendingReenc[2] = { false, false };
    std::chrono::steady_clock::time_point reencAt[2];

    auto applyLoadedPatch = [&](LoadedPatch& lp) {
        s0.allNotesOff(); s1.allNotesOff();
        std::memset(fxInL, 0, sizeof(fxInL)); std::memset(fxInR, 0, sizeof(fxInR));
        std::memset(fxOutL, 0, sizeof(fxOutL)); std::memset(fxOutR, 0, sizeof(fxOutR));
        curCtl = lp.ctl;
        s0.setSample(lp.waves[0], 0, lp.index * 2 + 1);
        s0.setSample(lp.waves[1], 1, lp.index * 2 + 2);
        s1.setSample(lp.waves[0], 0, lp.index * 2 + 1);
        s1.setSample(lp.waves[1], 1, lp.index * 2 + 2);
        userWaveFrames[0] = userWaveFrames[1] = 0;
        activeUserEnc[0].reset(); activeUserEnc[1].reset();
        pendingReenc[0] = pendingReenc[1] = false;
        shm->samplePath[0][0] = shm->samplePath[1][0] = '\0';
        shm->sampleInfo[0][0] = shm->sampleInfo[1][0] = '\0';
        shm->samplePeaks[0][0] = shm->samplePeaks[1][0] = '\0';
        setText(shm->sampleEvents[0], sizeof(shm->sampleEvents[0]), "[]");
        setText(shm->sampleEvents[1], sizeof(shm->sampleEvents[1]), "[]");
        s0.setControls(curCtl);
        s1.setControls(curCtl);
        if (fxUnit && fxUnit->ok() && !lp.fxList.empty()) {
            fxUnit->applyPatchEffects(lp.fxList);
        }
        mfxSend.store(curCtl.mfxSend / 127.0f, std::memory_order_relaxed);
        choSend.store(curCtl.chorusSend / 127.0f, std::memory_order_relaxed);
        revSend.store(curCtl.reverbSend / 127.0f, std::memory_order_relaxed);
        pushControlsToShm(shm, curCtl);
        {
            const uint32_t nextIdx = (shm->patchNameIdx.load(std::memory_order_relaxed) ^ 1u) & 1u;
            setText(shm->patchName[nextIdx], sizeof(shm->patchName[nextIdx]), lp.name.empty() ? "Init" : lp.name.c_str());
            shm->patchNameIdx.store(nextIdx, std::memory_order_release);
        }
        std::memset(noteActive, 0, sizeof(noteActive));
        shm->patchCurrent.store(lp.index, std::memory_order_release);
        shm->paramDirty.store(0, std::memory_order_relaxed);
        shm->loading.store(0, std::memory_order_release);
        setText(shm->statusText, sizeof(shm->statusText), "Ready");
    };

    // Load initial patch synchronously before signalling ready
    {
        const int initIdx = ((shm->patchWanted.load(std::memory_order_relaxed) % totalPatches) + totalPatches) % totalPatches;
        lastRequestedPatch = initIdx;
        LoadedPatch lp;
        if (hasLib) lp = lib.loadPatch(initIdx, shm, wantedGen, 0);
        if (!lp.ok) {
            lp.index = initIdx;
            lp.ctl = builtinPreset(initIdx, lp.name);
            lp.ok = true;
        }
        applyLoadedPatch(lp);
    }

    // Spawn async patch loader thread at lowest scheduling priority (SCHED_IDLE)
    // across cores 0-2 so cold Sh4Interp rebuilds never starve w2 (ESP JIT FX) or audio.
    std::thread loaderThread([&] {
        struct sched_param lsp{};
        if (sched_setscheduler(0, SCHED_IDLE, &lsp) != 0)
            sched_setscheduler(0, SCHED_BATCH, &lsp);
        pinCores0to2();
        uint32_t seenGen = 0;
        uint32_t handledSampleGen[2] = { 0, 0 };
        while (!loaderStop.load(std::memory_order_acquire)) {
            uint32_t myGen = 0;
            int myIdx = -1;
            int sampOsc = -1;
            uint32_t sampGen = 0;
            std::string sampPath;
            int sampEnc = 1, sampDep = 64, sampT0 = 0, sampT1 = 1000;
            bool sampTrim = true, sampNorm = true;
            PendingWorkerJob job;
            {
                std::unique_lock<std::mutex> lk(loaderMtx);
                loaderCv.wait(lk, [&] {
                    return loaderStop.load(std::memory_order_acquire)
                        || wantedGen.load(std::memory_order_acquire) != seenGen
                        || hasQueuedJob
                        || queuedSampleGen[0] != handledSampleGen[0]
                        || queuedSampleGen[1] != handledSampleGen[1];
                });
                if (loaderStop.load(std::memory_order_acquire)) break;
                if (wantedGen.load(std::memory_order_acquire) != seenGen) {
                    myGen = wantedGen.load(std::memory_order_acquire);
                    myIdx = wantedIdx.load(std::memory_order_acquire);
                    seenGen = myGen;
                } else if (hasQueuedJob) {
                    job = std::move(queuedJob);
                    hasQueuedJob = false;
                } else {
                    for (int o = 0; o < 2; ++o) {
                        if (queuedSampleGen[o] != handledSampleGen[o]) {
                            sampOsc = o;
                            sampGen = queuedSampleGen[o];
                            sampPath = queuedSamplePath[o];
                            sampEnc = queuedSampleEnc[o];
                            sampDep = queuedSampleDep[o];
                            sampTrim = queuedSampleTrim[o];
                            sampNorm = queuedSampleNorm[o];
                            sampT0 = queuedSampleT0[o];
                            sampT1 = queuedSampleT1[o];
                            handledSampleGen[o] = sampGen;
                            break;
                        }
                    }
                }
            }
            if (myIdx >= 0) {
                LoadedPatch lp;
                if (hasLib) lp = lib.loadPatch(myIdx, shm, wantedGen, myGen);
                if (wantedGen.load(std::memory_order_acquire) != myGen) continue; // superseded!
                if (!lp.ok) {
                    lp.index = myIdx;
                    lp.ctl = builtinPreset(myIdx, lp.name);
                    lp.ok = true;
                }
                std::lock_guard<std::mutex> lk(loaderMtx);
                completedPatch = std::make_unique<LoadedPatch>(std::move(lp));
            } else if (job.kind == 1) {
                auto us = editUserSampleEvents(job.osc, job.path, job.enc, job.op, job.posPm, job.depth);
                std::lock_guard<std::mutex> lk(loaderMtx);
                completedSample[job.osc] = std::make_unique<LoadedUserSample>(std::move(us));
            } else if (job.kind == 2) {
                vxtcache::ensureDir("/data/UserData/UserLibrary/Samples/VXT");
                const std::string outName = vxtaudio::stemName(job.path) + "_vxt.wav";
                const std::string outPath = "/data/UserData/UserLibrary/Samples/VXT/" + outName;
                std::string why;
                bool ok = false;
                if (job.enc) {
                    ok = vxtaudio::saveVxtWav(outPath, job.enc->samples.data(), job.enc->frames, job.enc->channels,
                                              job.enc->type, job.origKey, job.tempo, job.loopStart, job.loopEnd,
                                              job.fwdMode, job.bwdMode, job.enc->vpno, job.enc->vpnoCount,
                                              job.enc->vpdt, &why);
                } else {
                    why = "No wave loaded";
                }
                if (ok) scanUserSamples(samplesDir, shm);
                std::lock_guard<std::mutex> lk(loaderMtx);
                savedNotice = ok ? ("Saved " + outName) : ("Save err: " + why);
            } else if (sampOsc >= 0) {
                auto us = loadUserSampleFile(sampOsc, sampPath, sampEnc, sampDep,
                                             sampTrim, sampNorm, sampT0, sampT1,
                                             samplesDir, cacheDir, shm);
                std::lock_guard<std::mutex> lk(loaderMtx);
                if (queuedSampleGen[sampOsc] == sampGen) {
                    completedSample[sampOsc] = std::make_unique<LoadedUserSample>(std::move(us));
                }
            }
        }
    });

    CoreWorker w1(1); // Core 1: synth half B
    CoreWorker w2(2); // Core 2: ARM64 JIT ESP4 FX
    w1.task = [&] { s1.render(L1, R1, kBlockFrames); };
    w2.task = [&] {
        fxUnit->processStereo(fxInL, fxInR, fxOutL, fxOutR, kBlockFrames,
                              mfxSend.load(std::memory_order_relaxed),
                              choSend.load(std::memory_order_relaxed),
                              revSend.load(std::memory_order_relaxed));
    };

    shm->ready.store(1, std::memory_order_release);

    while (!shm->shutdown.load(std::memory_order_acquire)) {
        // 1. Check for new patch request -> dispatch asynchronously (keep playing current patch!)
        const int wantPatch = ((shm->patchWanted.load(std::memory_order_relaxed) % totalPatches) + totalPatches) % totalPatches;
        if (wantPatch != lastRequestedPatch) {
            lastRequestedPatch = wantPatch;
            shm->loading.store(1, std::memory_order_release);
            setText(shm->statusText, sizeof(shm->statusText), "Loading...");
            {
                std::lock_guard<std::mutex> lk(loaderMtx);
                wantedIdx.store(wantPatch, std::memory_order_relaxed);
                wantedGen.fetch_add(1, std::memory_order_release);
            }
            loaderCv.notify_one();
        }

        // 2. Swap in completed async patch, user sample, or save confirmation
        {
            std::unique_ptr<LoadedPatch> readyPatch;
            std::unique_ptr<LoadedUserSample> readySample[2];
            std::string notice;
            {
                std::lock_guard<std::mutex> lk(loaderMtx);
                if (completedPatch) readyPatch = std::move(completedPatch);
                for (int o = 0; o < 2; ++o)
                    if (completedSample[o]) readySample[o] = std::move(completedSample[o]);
                if (!savedNotice.empty()) notice = std::move(savedNotice);
            }
            if (!notice.empty()) {
                setText(shm->statusText, sizeof(shm->statusText), notice.c_str());
                shm->loading.store(0, std::memory_order_release);
            }
            if (readyPatch) applyLoadedPatch(*readyPatch);
            for (int o = 0; o < 2; ++o) {
                if (!readySample[o]) continue;
                auto& us = *readySample[o];
                if (us.ok && us.enc) {
                    const int wid = nextUserWaveId++;
                    activeUserEnc[o] = us.enc;
                    s0.setSample(us.enc, o, wid);
                    s1.setSample(us.enc, o, wid);
                    userWaveFrames[o] = us.enc->frames;
                    XtOscControls& oc = (o == 0) ? static_cast<XtOscControls&>(curCtl) : curCtl.osc2;
                    oc.on = true;
                    oc.oscType = 1;
                    if (us.origKey >= 0) oc.rootKey = us.origKey;
                    if (us.loopMode >= 0) {
                        oc.loopMode = us.loopMode;
                        shm->params[o == 0 ? P_OSC1_LMOD : P_OSC2_LMOD].store(us.loopMode, std::memory_order_relaxed);
                    }
                    if (us.loopStartPm >= 0 && us.loopEndPm >= 0) {
                        shm->params[o == 0 ? P_OSC1_LST : P_OSC2_LST].store(us.loopStartPm, std::memory_order_relaxed);
                        shm->params[o == 0 ? P_OSC1_LEN : P_OSC2_LEN].store(us.loopEndPm, std::memory_order_relaxed);
                    }
                    applyVirtualSampleControls(o, curCtl, shm, userWaveFrames[o]);
                    s0.setControls(curCtl);
                    s1.setControls(curCtl);
                    shm->params[o == 0 ? P_OSC1_ON : P_OSC2_ON].store(1, std::memory_order_relaxed);
                    shm->params[o == 0 ? P_OSC1_TYPE : P_OSC2_TYPE].store(1, std::memory_order_relaxed);
                    if (us.origKey >= 0)
                        shm->params[o == 0 ? P_OSC1_ROOT : P_OSC2_ROOT].store(us.origKey, std::memory_order_relaxed);
                    setText(shm->sampleInfo[o], sizeof(shm->sampleInfo[o]), us.info.c_str());
                    setText(shm->samplePeaks[o], sizeof(shm->samplePeaks[o]), us.peaks.c_str());
                    setText(shm->sampleEvents[o], sizeof(shm->sampleEvents[o]),
                            us.eventsJson.empty() ? "[]" : us.eventsJson.c_str());
                    setText(shm->statusText, sizeof(shm->statusText), "Ready");
                } else {
                    char eb[48];
                    std::snprintf(eb, sizeof(eb), "O%d: %.40s", o + 1, us.err.c_str());
                    setText(shm->sampleInfo[o], sizeof(shm->sampleInfo[o]), eb);
                    setText(shm->statusText, sizeof(shm->statusText), eb);
                }
                shm->loading.store(0, std::memory_order_release);
            }
        }

        // 2b. Handle user sample requests, clears, event edits, save wave, revert, rescans, and debounced re-encodes
        if (shm->rescanReq.exchange(0, std::memory_order_acquire)) {
            scanUserSamples(samplesDir, shm);
        }
        const auto nowTp = std::chrono::steady_clock::now();
        for (int o = 0; o < 2; ++o) {
            if (shm->sampleClearReq[o].exchange(0, std::memory_order_acquire)) {
                s0.setSample(nullptr, o, -1);
                s1.setSample(nullptr, o, -1);
                activeUserEnc[o].reset();
                userWaveFrames[o] = 0;
                pendingReenc[o] = false;
                shm->samplePath[o][0] = '\0';
                shm->sampleInfo[o][0] = '\0';
                shm->samplePeaks[o][0] = '\0';
                setText(shm->sampleEvents[o], sizeof(shm->sampleEvents[o]), "[]");
                XtOscControls& oc = (o == 0) ? static_cast<XtOscControls&>(curCtl) : curCtl.osc2;
                oc.oscType = 0;
                shm->params[o == 0 ? P_OSC1_TYPE : P_OSC2_TYPE].store(0, std::memory_order_relaxed);
                s0.setControls(curCtl);
                s1.setControls(curCtl);
            }
            // Save edited VariPhrase wave (.wav with vpsc/vplp/vpno/vpdt chunks)
            if (shm->sampleSaveReq[o].exchange(0, std::memory_order_acquire)) {
                if (activeUserEnc[o] && shm->samplePath[o][0]) {
                    const XtOscControls& oc = (o == 0) ? static_cast<const XtOscControls&>(curCtl) : curCtl.osc2;
                    PendingWorkerJob j;
                    j.kind = 2; j.osc = o; j.path = shm->samplePath[o]; j.enc = activeUserEnc[o];
                    j.origKey = oc.rootKey; j.tempo = oc.origTempo;
                    j.fwdMode = oc.loopMode; j.bwdMode = oc.loopMode;
                    j.loopStart = (int64_t)std::lround((double)oc.loopStart * std::max(0L, activeUserEnc[o]->frames - 1));
                    j.loopEnd   = (int64_t)std::lround((double)oc.loopEnd   * std::max(0L, activeUserEnc[o]->frames - 1));
                    shm->loading.store(1, std::memory_order_release);
                    setText(shm->statusText, sizeof(shm->statusText), "Saving WAV...");
                    {
                        std::lock_guard<std::mutex> lk(loaderMtx);
                        queuedJob = std::move(j);
                        hasQueuedJob = true;
                    }
                    loaderCv.notify_one();
                }
            }
            // Event edit (Add / Delete)
            const uint32_t eg = shm->eventEditGen[o].load(std::memory_order_acquire);
            if (eg != seenEventEdit[o]) {
                seenEventEdit[o] = eg;
                if (activeUserEnc[o] && shm->samplePath[o][0]) {
                    PendingWorkerJob j;
                    j.kind = 1; j.osc = o;
                    j.op = shm->eventEditOp[o].load(std::memory_order_relaxed);
                    j.posPm = shm->eventEditPos[o].load(std::memory_order_relaxed);
                    j.depth = shm->params[o == 0 ? P_OSC1_EDEP : P_OSC2_EDEP].load(std::memory_order_relaxed);
                    j.path = shm->samplePath[o];
                    j.enc = activeUserEnc[o];
                    shm->loading.store(1, std::memory_order_release);
                    setText(shm->statusText, sizeof(shm->statusText), j.op == 1 ? "Adding event..." : "Deleting event...");
                    {
                        std::lock_guard<std::mutex> lk(loaderMtx);
                        queuedJob = std::move(j);
                        hasQueuedJob = true;
                    }
                    loaderCv.notify_one();
                }
            }
            const bool doRevert = shm->sampleRevertReq[o].exchange(0, std::memory_order_acquire) != 0;
            if (doRevert) {
                shm->truncStart[o].store(0, std::memory_order_relaxed);
                shm->truncEnd[o].store(1000, std::memory_order_relaxed);
                shm->params[o == 0 ? P_OSC1_STRT : P_OSC2_STRT].store(0, std::memory_order_relaxed);
                shm->params[o == 0 ? P_OSC1_LST  : P_OSC2_LST ].store(0, std::memory_order_relaxed);
                shm->params[o == 0 ? P_OSC1_LEN  : P_OSC2_LEN ].store(1000, std::memory_order_relaxed);
                shm->sampleReqGen[o].fetch_add(1, std::memory_order_release);
            }
            const int curEnc  = shm->params[o == 0 ? P_OSC1_ENC  : P_OSC2_ENC ].load(std::memory_order_relaxed);
            const int curDep  = shm->params[o == 0 ? P_OSC1_EDEP : P_OSC2_EDEP].load(std::memory_order_relaxed);
            const int curTrim = shm->params[o == 0 ? P_OSC1_TRIM : P_OSC2_TRIM].load(std::memory_order_relaxed);
            const int curNorm = shm->params[o == 0 ? P_OSC1_NORM : P_OSC2_NORM].load(std::memory_order_relaxed);
            if (curEnc != lastEnc[o] || curDep != lastDep[o] || curTrim != lastTrim[o] || curNorm != lastNorm[o]) {
                lastEnc[o] = curEnc;
                lastDep[o] = curDep;
                lastTrim[o] = curTrim;
                lastNorm[o] = curNorm;
                if (userWaveFrames[o] > 0 && shm->samplePath[o][0]) {
                    pendingReenc[o] = true;
                    reencAt[o] = nowTp + std::chrono::milliseconds(250);
                }
            }
            const bool doTrunc = shm->sampleTruncReq[o].exchange(0, std::memory_order_acquire) != 0;
            const uint32_t rg = shm->sampleReqGen[o].load(std::memory_order_acquire);
            const bool fireDebounced = pendingReenc[o] && nowTp >= reencAt[o];
            if (rg != seenSampleReq[o] || fireDebounced || doTrunc) {
                seenSampleReq[o] = rg;
                pendingReenc[o] = false;
                std::string p = shm->samplePath[o];
                if (!p.empty()) {
                    int t0 = 0, t1 = 1000;
                    if (doTrunc) {
                        t0 = shm->truncStart[o].load(std::memory_order_relaxed);
                        t1 = shm->truncEnd[o].load(std::memory_order_relaxed);
                        shm->params[o == 0 ? P_OSC1_STRT : P_OSC2_STRT].store(0, std::memory_order_relaxed);
                        shm->params[o == 0 ? P_OSC1_LST  : P_OSC2_LST ].store(0, std::memory_order_relaxed);
                        shm->params[o == 0 ? P_OSC1_LEN  : P_OSC2_LEN ].store(1000, std::memory_order_relaxed);
                    } else {
                        shm->truncStart[o].store(0, std::memory_order_relaxed);
                        shm->truncEnd[o].store(1000, std::memory_order_relaxed);
                    }
                    shm->loading.store(1, std::memory_order_release);
                    setText(shm->statusText, sizeof(shm->statusText),
                            doTrunc ? (o == 0 ? "Truncating O1..." : "Truncating O2...")
                                    : (o == 0 ? "Encoding O1..."   : "Encoding O2..."));
                    {
                        std::lock_guard<std::mutex> lk(loaderMtx);
                        queuedSamplePath[o] = std::move(p);
                        queuedSampleEnc[o] = curEnc;
                        queuedSampleDep[o] = curDep;
                        queuedSampleTrim[o] = (curTrim != 0);
                        queuedSampleNorm[o] = (curNorm != 0);
                        queuedSampleT0[o] = t0;
                        queuedSampleT1[o] = t1;
                        queuedSampleGen[o]++;
                    }
                    loaderCv.notify_one();
                }
            }
        }

        // 3. All notes off
        if (shm->allNotesOffReq.exchange(0, std::memory_order_acquire)) {
            s0.allNotesOff(); s1.allNotesOff();
            std::memset(noteActive, 0, sizeof(noteActive));
        }

        // 4. Live Time Trip Pad updates
        if (shm->tripDirty.exchange(0, std::memory_order_acquire)) {
            const int tx = shm->params[P_TRIP_X].load(std::memory_order_relaxed);
            const int ty = shm->params[P_TRIP_Y].load(std::memory_order_relaxed);
            s0.timeTrip(tx, ty); s1.timeTrip(tx, ty);
        }
        if (shm->tripKnobDirty.exchange(0, std::memory_order_acquire)) {
            const int tk = shm->params[P_TRIP_K].load(std::memory_order_relaxed);
            s0.timeTripKnob(tk); s1.timeTripKnob(tk);
        }

        // 5. Live parameter updates (all params + scaled Start/Loop sample offsets)
        if (shm->paramDirty.exchange(0, std::memory_order_acquire)) {
            applyShmToControls(shm, curCtl);
            applyVirtualSampleControls(0, curCtl, shm, userWaveFrames[0]);
            applyVirtualSampleControls(1, curCtl, shm, userWaveFrames[1]);
            mfxSend.store(curCtl.mfxSend / 127.0f, std::memory_order_relaxed);
            choSend.store(curCtl.chorusSend / 127.0f, std::memory_order_relaxed);
            revSend.store(curCtl.reverbSend / 127.0f, std::memory_order_relaxed);
            s0.setControls(curCtl);
            s1.setControls(curCtl);
        }

        // 6. Drain MIDI FIFO
        // In MONO or Playback Mode LEGATO (osc1 or osc2), route ALL notes to s0 (Core 0)
        // so XtSynth shares key history (prevMonoHeld) and active voices (legatoTake) properly!
        const bool singleSynth = curCtl.mono || curCtl.playbackMode == 1
                              || (curCtl.osc2.on && curCtl.osc2.playbackMode == 1);
        if (singleSynth && !prevSingleSynth) {
            s1.allNotesOff();
            for (int k = 0; k < 128; ++k) if (noteOwner[k] == 1) noteOwner[k] = 0;
        }
        prevSingleSynth = singleSynth;

        uint32_t mr = shm->midiRead.load(std::memory_order_relaxed);
        const uint32_t mw = shm->midiWrite.load(std::memory_order_acquire);
        while (mr != mw) {
            const MidiEvent& ev = shm->midi[mr % kMidiRingCap];
            const uint8_t st = ev.data[0] & 0xF0;
            if (ev.len >= 3) {
                const int octShift = shm->octaveTranspose.load(std::memory_order_relaxed) * 12;
                if (st == 0x90 && ev.data[2] > 0) {
                    const uint8_t raw = ev.data[1] & 0x7F;
                    const uint8_t note = (uint8_t)std::clamp((int)raw + octShift, 0, 127);
                    const float vel = ev.data[2] / 127.0f;
                    const uint8_t owner = singleSynth ? 0 : (uint8_t)(rr++ & 1);
                    noteOwner[raw] = owner;
                    notePlayed[raw] = note;
                    noteActive[raw] = 1;
                    if (owner == 0) s0.noteOn(note, vel); else s1.noteOn(note, vel);
                } else if (st == 0x80 || (st == 0x90 && ev.data[2] == 0)) {
                    const uint8_t raw = ev.data[1] & 0x7F;
                    const uint8_t note = noteActive[raw]
                        ? notePlayed[raw]
                        : (uint8_t)std::clamp((int)raw + octShift, 0, 127);
                    noteActive[raw] = 0;
                    const float vel = ev.data[2] / 127.0f;
                    if (singleSynth || noteOwner[raw] == 0) s0.noteOff(note, vel); else s1.noteOff(note, vel);
                } else if (st == 0xB0) {
                    s0.controller(ev.data[1], ev.data[2]); s1.controller(ev.data[1], ev.data[2]);
                } else if (st == 0xE0) {
                    const int bend = ev.data[1] | (ev.data[2] << 7);
                    s0.pitchBend(bend); s1.pitchBend(bend);
                } else if (st == 0xA0) {
                    s0.polyPressure(ev.data[1], ev.data[2]); s1.polyPressure(ev.data[1], ev.data[2]);
                }
            } else if (ev.len >= 2) {
                if (st == 0xD0) { s0.channelPressure(ev.data[1]); s1.channelPressure(ev.data[1]); }
                else if (st == 0xC0) { shm->patchWanted.store(ev.data[1], std::memory_order_relaxed); }
            }
            ++mr;
        }
        shm->midiRead.store(mr, std::memory_order_release);

        // 7. Produce 128-frame block if ring has room
        const uint32_t wp = shm->audioWrite.load(std::memory_order_relaxed);
        const uint32_t rp = shm->audioRead.load(std::memory_order_acquire);
        if (wp - rp + kBlockFrames <= kAudioRingCap) {
            const bool fxOn = shm->params[P_FX_EN].load(std::memory_order_relaxed) != 0 && fxUnit && fxUnit->ok();
            if (fxOn != prevFxOn) {
                std::memset(fxInL, 0, sizeof(fxInL)); std::memset(fxInR, 0, sizeof(fxInR));
                std::memset(fxOutL, 0, sizeof(fxOutL)); std::memset(fxOutR, 0, sizeof(fxOutR));
                prevFxOn = fxOn;
            }
            const auto t0 = std::chrono::steady_clock::now();

            w1.dispatch();
            if (fxOn) w2.dispatch();
            s0.render(L0, R0, kBlockFrames);
            w1.wait();
            if (fxOn) w2.wait();

            const auto t1 = std::chrono::steady_clock::now();
            const double us = std::chrono::duration<double, std::micro>(t1 - t0).count();
            shm->cpuPctX10.store((uint32_t)(1000.0 * us / kPeriodUs), std::memory_order_relaxed);

            for (int i = 0; i < kBlockFrames; ++i) {
                const float dryL = L0[i] + L1[i];
                const float dryR = R0[i] + R1[i];
                float oL, oR;
                if (fxOn) { oL = fxOutL[i]; oR = fxOutR[i]; fxInL[i] = dryL; fxInR[i] = dryR; }
                else { oL = dryL; oR = dryR; }
                const uint32_t idx = ((wp + (uint32_t)i) % kAudioRingCap) * 2;
                shm->audio[idx]     = (int16_t)std::clamp(oL * 32767.0f, -32768.0f, 32767.0f);
                shm->audio[idx + 1] = (int16_t)std::clamp(oR * 32767.0f, -32768.0f, 32767.0f);
            }
            shm->audioWrite.store(wp + kBlockFrames, std::memory_order_release);
        } else {
            usleep(250);
        }
    }

    loaderStop.store(true, std::memory_order_release);
    loaderCv.notify_all();
    if (loaderThread.joinable()) loaderThread.join();
    _exit(0);
}

// =========================================================================
// Schwung v2 plugin API — STRICT ZERO-ALLOC / ZERO-IO / ZERO-LOCK callbacks
// =========================================================================
void* vxt_create_instance(const char* module_dir, const char* /*json_defaults*/) {
    auto* inst = (Instance*)std::calloc(1, sizeof(Instance));
    if (!inst) return nullptr;

    void* mem = mmap(nullptr, sizeof(SharedState), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED) { std::free(inst); return nullptr; }
    inst->shm = new (mem) SharedState();
    for (int i = 0; i < P_COUNT; ++i)
        inst->shm->params[i].store(kVxtParams[i].defVal, std::memory_order_relaxed);

    const char* baseDir = (module_dir && module_dir[0])
        ? module_dir : "/data/UserData/schwung/modules/sound_generators/vxt";
    std::snprintf(inst->romPath, sizeof(inst->romPath), "%s/roms/V-SynthXT.rom.2.bin", baseDir);
    std::snprintf(inst->diskPath, sizeof(inst->diskPath), "%s/roms/V-SynthXTDiskImage.bin.0.bin", baseDir);
    std::snprintf(inst->banksDir, sizeof(inst->banksDir), "%s/banks", baseDir);
    std::snprintf(inst->cacheDir, sizeof(inst->cacheDir), "%s/cache", baseDir);
    std::snprintf(inst->samplesDir, sizeof(inst->samplesDir), "%s/samples", baseDir);

    const pid_t pid = fork();
    if (pid == 0) {
        childMain(inst->shm, inst->romPath, inst->diskPath, inst->banksDir, inst->cacheDir, inst->samplesDir);
    } else if (pid > 0) {
        inst->childPid = pid;
    } else {
        inst->shm->~SharedState();
        munmap(inst->shm, sizeof(SharedState));
        std::free(inst);
        return nullptr;
    }
    return inst;
}

void vxt_destroy_instance(void* raw) {
    auto* inst = (Instance*)raw;
    if (!inst) return;
    if (inst->shm) inst->shm->shutdown.store(1, std::memory_order_release);
    if (inst->childPid > 0) waitpid(inst->childPid, nullptr, 0);
    if (inst->shm) {
        inst->shm->~SharedState();
        munmap(inst->shm, sizeof(SharedState));
    }
    std::free(inst);
}

void vxt_on_midi(void* raw, const uint8_t* msg, int len, int /*source*/) {
    auto* inst = (Instance*)raw;
    if (!inst || !inst->shm || !msg || len < 2) return;
    pushMidi(inst->shm, msg, len);
}

void vxt_set_param(void* raw, const char* key, const char* val) {
    auto* inst = (Instance*)raw;
    if (!inst || !inst->shm || !key || !val) return;
    if (std::strcmp(key, "preset") == 0 || std::strcmp(key, "patch") == 0) {
        const int cnt = std::max(1, inst->shm->patchCount.load(std::memory_order_relaxed));
        int idx = std::atoi(val);
        // Handle Schwung sound_generator_ui.mjs setBank() immediately followed by setPreset(0 or cnt-1):
        // keep the newly selected bank instead of snapping back to Bank A (0) or Bank D (511)!
        const uint64_t bms = inst->shm->lastBankSelectMs.load(std::memory_order_acquire);
        if (bms > 0 && monotonicMs() - bms < 250) {
            const int b = inst->shm->lastBankSelectIdx.load(std::memory_order_relaxed);
            if (idx == 0) idx = b * kBankSize;
            else if (idx >= cnt - 1) idx = std::min(cnt - 1, b * kBankSize + (kBankSize - 1));
            inst->shm->lastBankSelectMs.store(0, std::memory_order_release);
        }
        idx = ((idx % cnt) + cnt) % cnt;
        inst->shm->patchWanted.store(idx, std::memory_order_release);
        return;
    }
    if (std::strcmp(key, "bank_index") == 0) {
        const int cnt = std::max(1, inst->shm->patchCount.load(std::memory_order_relaxed));
        const int maxBanks = std::max(1, (cnt + kBankSize - 1) / kBankSize);
        const int bank = std::clamp(std::atoi(val), 0, maxBanks - 1);
        const int cur = inst->shm->patchWanted.load(std::memory_order_relaxed);
        const int inBank = cur & (kBankSize - 1);
        const int target = std::min(cnt - 1, bank * kBankSize + inBank);
        inst->shm->lastBankSelectIdx.store(bank, std::memory_order_relaxed);
        inst->shm->lastBankSelectMs.store(monotonicMs(), std::memory_order_release);
        inst->shm->patchWanted.store(target, std::memory_order_release);
        return;
    }
    if (std::strcmp(key, "all_notes_off") == 0) {
        inst->shm->allNotesOffReq.store(1, std::memory_order_release);
        return;
    }
    if (std::strcmp(key, "octave_transpose") == 0) {
        inst->shm->octaveTranspose.store(std::clamp(std::atoi(val), -3, 3), std::memory_order_relaxed);
        return;
    }
    // Web UI playable keyboard bridge ("60,100")
    if (std::strcmp(key, "note_on") == 0) {
        const int note = std::clamp(std::atoi(val), 0, 127);
        const char* comma = std::strchr(val, ',');
        const int vel = comma ? std::clamp(std::atoi(comma + 1), 1, 127) : 100;
        const uint8_t msg[3] = { 0x90, (uint8_t)note, (uint8_t)vel };
        pushMidi(inst->shm, msg, 3);
        return;
    }
    if (std::strcmp(key, "note_off") == 0) {
        const int note = std::clamp(std::atoi(val), 0, 127);
        const uint8_t msg[3] = { 0x80, (uint8_t)note, 0 };
        pushMidi(inst->shm, msg, 3);
        return;
    }
    // User VariPhrase sample loading / clearing / re-encoding (strictly lock-free & zero-alloc!)
    if (std::strcmp(key, "osc1_sample") == 0 || std::strcmp(key, "osc2_sample") == 0) {
        const int o = (key[3] == '2') ? 1 : 0;
        if (!val[0]) {
            inst->shm->sampleClearReq[o].store(1, std::memory_order_release);
        } else {
            setText(inst->shm->samplePath[o], sizeof(inst->shm->samplePath[o]), val);
            inst->shm->sampleReqGen[o].fetch_add(1, std::memory_order_release);
        }
        return;
    }
    if (std::strcmp(key, "osc1_reencode") == 0 || std::strcmp(key, "osc2_reencode") == 0) {
        const int o = (key[3] == '2') ? 1 : 0;
        if (inst->shm->samplePath[o][0])
            inst->shm->sampleReqGen[o].fetch_add(1, std::memory_order_release);
        return;
    }
    if (std::strcmp(key, "osc1_clear_sample") == 0 || std::strcmp(key, "osc2_clear_sample") == 0) {
        const int o = (key[3] == '2') ? 1 : 0;
        inst->shm->sampleClearReq[o].store(1, std::memory_order_release);
        return;
    }
    if (std::strcmp(key, "osc1_truncate") == 0 || std::strcmp(key, "osc2_truncate") == 0) {
        const int o = (key[3] == '2') ? 1 : 0;
        if (inst->shm->samplePath[o][0]) {
            const int s0 = inst->shm->params[o == 0 ? P_OSC1_STRT : P_OSC2_STRT].load(std::memory_order_relaxed);
            const int e0 = inst->shm->params[o == 0 ? P_OSC1_LEN  : P_OSC2_LEN ].load(std::memory_order_relaxed);
            inst->shm->truncStart[o].store(std::clamp(s0, 0, 998), std::memory_order_relaxed);
            inst->shm->truncEnd[o].store(std::clamp(e0, std::clamp(s0, 0, 998) + 2, 1000), std::memory_order_relaxed);
            inst->shm->sampleTruncReq[o].store(1, std::memory_order_release);
        }
        return;
    }
    if (std::strcmp(key, "osc1_add_event") == 0 || std::strcmp(key, "osc2_add_event") == 0) {
        const int o = (key[3] == '2') ? 1 : 0;
        inst->shm->eventEditOp[o].store(1, std::memory_order_relaxed);
        inst->shm->eventEditPos[o].store(std::clamp(std::atoi(val), 0, 1000), std::memory_order_relaxed);
        inst->shm->eventEditGen[o].fetch_add(1, std::memory_order_release);
        return;
    }
    if (std::strcmp(key, "osc1_del_event") == 0 || std::strcmp(key, "osc2_del_event") == 0) {
        const int o = (key[3] == '2') ? 1 : 0;
        inst->shm->eventEditOp[o].store(2, std::memory_order_relaxed);
        inst->shm->eventEditPos[o].store(std::clamp(std::atoi(val), 0, 1000), std::memory_order_relaxed);
        inst->shm->eventEditGen[o].fetch_add(1, std::memory_order_release);
        return;
    }
    if (std::strcmp(key, "osc1_save_wave") == 0 || std::strcmp(key, "osc2_save_wave") == 0) {
        const int o = (key[3] == '2') ? 1 : 0;
        inst->shm->sampleSaveReq[o].store(1, std::memory_order_release);
        return;
    }
    if (std::strcmp(key, "osc1_revert") == 0 || std::strcmp(key, "osc2_revert") == 0) {
        const int o = (key[3] == '2') ? 1 : 0;
        inst->shm->sampleRevertReq[o].store(1, std::memory_order_release);
        return;
    }
    if (std::strcmp(key, "rescan_samples") == 0) {
        inst->shm->rescanReq.store(1, std::memory_order_release);
        return;
    }
    const int idx = vxtParamIndex(key);
    if (idx >= 0) {
        const int32_t v = std::clamp(std::atoi(val), (int)kVxtParams[idx].minVal, (int)kVxtParams[idx].maxVal);
        inst->shm->params[idx].store(v, std::memory_order_relaxed);
        if (idx == P_TRIP_X || idx == P_TRIP_Y) inst->shm->tripDirty.store(1, std::memory_order_release);
        else if (idx == P_TRIP_K) inst->shm->tripKnobDirty.store(1, std::memory_order_release);
        else if (idx != P_FX_EN) inst->shm->paramDirty.store(1, std::memory_order_release);
    }
}

int vxt_get_param(void* raw, const char* key, char* buf, int buf_len) {
    auto* inst = (Instance*)raw;
    if (!inst || !inst->shm || !key || !buf || buf_len <= 0) return -1;
    if (std::strcmp(key, "preset") == 0 || std::strcmp(key, "patch") == 0) {
        const int cnt = std::max(1, inst->shm->patchCount.load(std::memory_order_relaxed));
        const int idx = ((inst->shm->patchWanted.load(std::memory_order_acquire) % cnt) + cnt) % cnt;
        return std::snprintf(buf, (size_t)buf_len, "%d", idx);
    }
    if (std::strcmp(key, "preset_count") == 0 || std::strcmp(key, "patch_count") == 0)
        return std::snprintf(buf, (size_t)buf_len, "%d", inst->shm->patchCount.load(std::memory_order_relaxed));
    if (std::strcmp(key, "preset_name") == 0 || std::strcmp(key, "patch_name") == 0) {
        const int cnt = std::max(1, inst->shm->patchCount.load(std::memory_order_relaxed));
        const int want = ((inst->shm->patchWanted.load(std::memory_order_acquire) % cnt) + cnt) % cnt;
        const int cur = inst->shm->patchCurrent.load(std::memory_order_acquire);
        if (want != cur && want < kMaxBanks * kBankSize && inst->shm->patchNames[want][0]) {
            return std::snprintf(buf, (size_t)buf_len, "%s", inst->shm->patchNames[want]);
        }
        const uint32_t pi = inst->shm->patchNameIdx.load(std::memory_order_acquire) & 1u;
        return std::snprintf(buf, (size_t)buf_len, "%s", inst->shm->patchName[pi]);
    }
    if (std::strcmp(key, "bank_count") == 0) {
        const int cnt = inst->shm->patchCount.load(std::memory_order_relaxed);
        return std::snprintf(buf, (size_t)buf_len, "%d", std::max(1, (cnt + kBankSize - 1) / kBankSize));
    }
    if (std::strcmp(key, "bank_index") == 0) {
        const int cnt = std::max(1, inst->shm->patchCount.load(std::memory_order_relaxed));
        const int want = ((inst->shm->patchWanted.load(std::memory_order_acquire) % cnt) + cnt) % cnt;
        return std::snprintf(buf, (size_t)buf_len, "%d", want / kBankSize);
    }
    if (std::strcmp(key, "bank_name") == 0) {
        static const char* const kBanks[kMaxBanks] = { "Bank A", "Bank B", "Bank C", "Bank D", "User 1", "User 2", "User 3", "User 4" };
        const int cnt = std::max(1, inst->shm->patchCount.load(std::memory_order_relaxed));
        const int want = ((inst->shm->patchWanted.load(std::memory_order_acquire) % cnt) + cnt) % cnt;
        const int b = std::clamp(want / kBankSize, 0, kMaxBanks - 1);
        return std::snprintf(buf, (size_t)buf_len, "%s", kBanks[b]);
    }
    if (std::strcmp(key, "patch_in_bank") == 0) {
        const int cnt = std::max(1, inst->shm->patchCount.load(std::memory_order_relaxed));
        const int want = ((inst->shm->patchWanted.load(std::memory_order_acquire) % cnt) + cnt) % cnt;
        return std::snprintf(buf, (size_t)buf_len, "%d", (want & (kBankSize - 1)) + 1);
    }
    if (std::strncmp(key, "preset_names_", 13) == 0) {
        const int b = std::clamp(std::atoi(key + 13), 0, kMaxBanks - 1);
        return std::snprintf(buf, (size_t)buf_len, "%s", inst->shm->bankNamesJson[b]);
    }
    if (std::strcmp(key, "loading") == 0)
        return std::snprintf(buf, (size_t)buf_len, "%d", inst->shm->loading.load(std::memory_order_relaxed));
    if (std::strcmp(key, "cache_hits") == 0)
        return std::snprintf(buf, (size_t)buf_len, "%u", inst->shm->cacheHits.load(std::memory_order_relaxed));
    if (std::strcmp(key, "octave_transpose") == 0)
        return std::snprintf(buf, (size_t)buf_len, "%d", inst->shm->octaveTranspose.load(std::memory_order_relaxed));
    if (std::strcmp(key, "load_error") == 0) {
        const uint32_t ec = inst->shm->errorCode.load(std::memory_order_acquire);
        if (ec == 1) return std::snprintf(buf, (size_t)buf_len, "Missing rom.2.bin");
        if (ec == 2) return std::snprintf(buf, (size_t)buf_len, "ROM load failed");
        return 0;
    }
    if (std::strcmp(key, "ui_hierarchy") == 0)
        return std::snprintf(buf, (size_t)buf_len, "%s", kVxtUiHierarchyJson);
    if (std::strcmp(key, "status") == 0)
        return std::snprintf(buf, (size_t)buf_len, "%s", inst->shm->statusText);
    if (std::strcmp(key, "cpu_pct") == 0) {
        const uint32_t v = inst->shm->cpuPctX10.load(std::memory_order_relaxed);
        return std::snprintf(buf, (size_t)buf_len, "%u.%u", v / 10, v % 10);
    }
    if (std::strcmp(key, "underruns") == 0)
        return std::snprintf(buf, (size_t)buf_len, "%u", inst->shm->underruns.load(std::memory_order_relaxed));
    if (std::strcmp(key, "osc1_sample") == 0)
        return std::snprintf(buf, (size_t)buf_len, "%s", inst->shm->samplePath[0]);
    if (std::strcmp(key, "osc2_sample") == 0)
        return std::snprintf(buf, (size_t)buf_len, "%s", inst->shm->samplePath[1]);
    if (std::strcmp(key, "osc1_info") == 0)
        return std::snprintf(buf, (size_t)buf_len, "%s", inst->shm->sampleInfo[0]);
    if (std::strcmp(key, "osc2_info") == 0)
        return std::snprintf(buf, (size_t)buf_len, "%s", inst->shm->sampleInfo[1]);
    if (std::strcmp(key, "osc1_peaks") == 0)
        return std::snprintf(buf, (size_t)buf_len, "%s", inst->shm->samplePeaks[0]);
    if (std::strcmp(key, "osc2_peaks") == 0)
        return std::snprintf(buf, (size_t)buf_len, "%s", inst->shm->samplePeaks[1]);
    if (std::strcmp(key, "osc1_events") == 0)
        return std::snprintf(buf, (size_t)buf_len, "%s", inst->shm->sampleEvents[0]);
    if (std::strcmp(key, "osc2_events") == 0)
        return std::snprintf(buf, (size_t)buf_len, "%s", inst->shm->sampleEvents[1]);
    if (std::strcmp(key, "user_samples") == 0)
        return std::snprintf(buf, (size_t)buf_len, "%s", inst->shm->userSamplesJson);
    const int idx = vxtParamIndex(key);
    if (idx >= 0)
        return std::snprintf(buf, (size_t)buf_len, "%d", inst->shm->params[idx].load(std::memory_order_relaxed));
    return -1;
}

int vxt_get_error(void* raw, char* buf, int buf_len) {
    auto* inst = (Instance*)raw;
    if (!inst || !inst->shm || !buf || buf_len <= 0) return 0;
    const uint32_t ec = inst->shm->errorCode.load(std::memory_order_acquire);
    if (ec == 1) return std::snprintf(buf, (size_t)buf_len, "Missing roms/V-SynthXT.rom.2.bin");
    if (ec == 2) return std::snprintf(buf, (size_t)buf_len, "Failed loading V-SynthXT.rom.2.bin");
    return 0;
}

void vxt_render_block(void* raw, int16_t* out_interleaved_lr, int frames) {
    auto* inst = (Instance*)raw;
    if (!out_interleaved_lr || frames <= 0) return;
    if (!inst || !inst->shm || !inst->shm->ready.load(std::memory_order_acquire)) {
        std::memset(out_interleaved_lr, 0, (size_t)frames * 2 * sizeof(int16_t));
        return;
    }
    const uint32_t rp = inst->shm->audioRead.load(std::memory_order_relaxed);
    const uint32_t wp = inst->shm->audioWrite.load(std::memory_order_acquire);
    const uint32_t avail = wp - rp;
    if (!inst->prefilled) {
        if (avail < kTargetPrefill) {
            std::memset(out_interleaved_lr, 0, (size_t)frames * 2 * sizeof(int16_t));
            return;
        }
        inst->prefilled = 1;
    }
    if (avail < (uint32_t)frames) {
        inst->shm->underruns.fetch_add(1, std::memory_order_relaxed);
        std::memset(out_interleaved_lr, 0, (size_t)frames * 2 * sizeof(int16_t));
        return;
    }
    for (int i = 0; i < frames; ++i) {
        const uint32_t idx = ((rp + (uint32_t)i) % kAudioRingCap) * 2;
        out_interleaved_lr[2 * i]     = inst->shm->audio[idx];
        out_interleaved_lr[2 * i + 1] = inst->shm->audio[idx + 1];
    }
    inst->shm->audioRead.store(rp + (uint32_t)frames, std::memory_order_release);
}

plugin_api_v2_t g_api = {
    MOVE_PLUGIN_API_VERSION_2,
    vxt_create_instance,
    vxt_destroy_instance,
    vxt_on_midi,
    vxt_set_param,
    vxt_get_param,
    vxt_get_error,
    vxt_render_block
};

} // namespace

bool xtSynthRomReady() { return g_romReady.load(std::memory_order_acquire); }

extern "C" __attribute__((visibility("default")))
plugin_api_v2_t* move_plugin_init_v2(const host_api_v1_t* host) {
    g_host = host;
    return &g_api;
}
