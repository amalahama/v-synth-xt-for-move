#pragma once
// vxt_audio_load.h — Lightweight zero-dependency audio file loader for V-Synth XT VariPhrase import.
// Supports:
//   - WAV (RIFF/WAVE): PCM 8/16/24/32-bit, IEEE Float 32-bit, WAVE_FORMAT_EXTENSIBLE (mono/stereo/multi)
//   - AIFF / AIFC (FORM): PCM 8/16/24/32-bit big-endian, IEEE Float 32-bit (fl32)
//   - V-Synth .vpw native files (delegated to xtWaveRead in dsp_plugin.cpp)
// Also builds a compact 64-nibble hex waveform preview for web_ui.html.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <sys/stat.h>
#include <vector>

namespace vxtaudio {

struct DecodedAudio {
    std::vector<std::vector<float>> channels; // 1 or 2 planar float channels in [-1, 1]
    double sampleRate = 44100.0;
    int bits = 16;
    bool truncated = false;
};

inline uint16_t rdLe16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
inline uint32_t rdLe32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
inline uint16_t rdBe16(const uint8_t* p) { return (uint16_t)((p[0] << 8) | p[1]); }
inline uint32_t rdBe32(const uint8_t* p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

// Parse 80-bit IEEE 754 extended float used in AIFF COMM chunks.
inline double rdExt80(const uint8_t* p) {
    const int sign = (p[0] & 0x80) ? -1 : 1;
    const int exp = ((p[0] & 0x7F) << 8) | p[1];
    uint64_t mant = 0;
    for (int i = 0; i < 8; ++i) mant = (mant << 8) | p[2 + i];
    if (exp == 0 && mant == 0) return 0.0;
    if (exp == 0x7FFF) return 0.0;
    return sign * std::ldexp((double)mant, exp - 16383 - 63);
}

inline bool hasSuffixCI(const std::string& s, const char* suf) {
    const size_t n = std::strlen(suf);
    if (s.size() < n) return false;
    for (size_t i = 0; i < n; ++i) {
        char a = s[s.size() - n + i], b = suf[i];
        if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
        if (b >= 'A' && b <= 'Z') b = (char)(b + 32);
        if (a != b) return false;
    }
    return true;
}

inline uint64_t fnv64(const void* data, size_t n, uint64_t h = 0xcbf29ce484222325ull) {
    const auto* b = (const uint8_t*)data;
    for (size_t i = 0; i < n; ++i) { h ^= b[i]; h *= 0x100000001b3ull; }
    return h;
}

inline std::string baseName(const std::string& path) {
    const size_t p = path.find_last_of("/\\");
    return p == std::string::npos ? path : path.substr(p + 1);
}

inline bool fileStat(const std::string& path, uint64_t& sizeOut, int64_t& mtimeOut) {
    struct stat st{};
    if (stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) return false;
    sizeOut = (uint64_t)st.st_size;
    mtimeOut = (int64_t)st.st_mtime;
    return true;
}

inline bool decodeWav(const uint8_t* data, size_t size, DecodedAudio& out, std::string* err, int maxSeconds = 60) {
    if (size < 44 || std::memcmp(data, "RIFF", 4) != 0 || std::memcmp(data + 8, "WAVE", 4) != 0) {
        if (err) *err = "Not a valid WAV file";
        return false;
    }
    uint16_t audioFmt = 0, ch = 0, bits = 0;
    uint32_t sr = 0;
    const uint8_t* pcm = nullptr;
    size_t pcmBytes = 0;

    size_t pos = 12;
    while (pos + 8 <= size) {
        const char* id = (const char*)(data + pos);
        const uint32_t sz = rdLe32(data + pos + 4);
        pos += 8;
        if (pos + sz > size) break;
        if (std::memcmp(id, "fmt ", 4) == 0 && sz >= 16) {
            audioFmt = rdLe16(data + pos);
            ch = rdLe16(data + pos + 2);
            sr = rdLe32(data + pos + 4);
            bits = rdLe16(data + pos + 14);
            if (audioFmt == 0xFFFE && sz >= 40) {
                audioFmt = rdLe16(data + pos + 24); // SubFormat first 2 bytes: 1=PCM, 3=IEEE float
            }
        } else if (std::memcmp(id, "data", 4) == 0) {
            pcm = data + pos;
            pcmBytes = sz;
        }
        pos += sz + (sz & 1u);
    }

    if (!pcm || pcmBytes == 0 || ch == 0 || sr < 4000 || sr > 192000) {
        if (err) *err = "Unsupported or empty WAV";
        return false;
    }
    const bool isPcm = (audioFmt == 1 && (bits == 8 || bits == 16 || bits == 24 || bits == 32));
    const bool isFlt = (audioFmt == 3 && bits == 32);
    if (!isPcm && !isFlt) {
        if (err) *err = "WAV format must be PCM 8/16/24/32 or Float32";
        return false;
    }

    const size_t bps = bits / 8;
    const size_t frameBytes = (size_t)ch * bps;
    size_t frames = pcmBytes / frameBytes;
    const size_t maxFrames = (size_t)sr * (size_t)maxSeconds;
    if (frames > maxFrames) { frames = maxFrames; out.truncated = true; }
    if (frames < 64) { if (err) *err = "Sample too short (<64 frames)"; return false; }

    const int outCh = ch >= 2 ? 2 : 1;
    out.channels.assign((size_t)outCh, std::vector<float>(frames, 0.0f));
    out.sampleRate = (double)sr;
    out.bits = bits;

    auto readSample = [&](const uint8_t* p) -> float {
        if (isFlt) {
            float f = 0.0f;
            std::memcpy(&f, p, 4);
            return std::isfinite(f) ? std::clamp(f, -1.0f, 1.0f) : 0.0f;
        }
        if (bits == 8) return ((int)p[0] - 128) / 128.0f;
        if (bits == 16) { int16_t v = (int16_t)rdLe16(p); return v / 32768.0f; }
        if (bits == 24) {
            int32_t v = (int32_t)(p[0] | (p[1] << 8) | (p[2] << 16));
            if (v & 0x800000) v |= 0xFF000000;
            return (float)(v / 8388608.0);
        }
        int32_t v = (int32_t)rdLe32(p);
        return (float)(v / 2147483648.0);
    };

    for (size_t i = 0; i < frames; ++i) {
        const uint8_t* fp = pcm + i * frameBytes;
        if (outCh == 1) {
            out.channels[0][i] = readSample(fp);
        } else if (ch == 2) {
            out.channels[0][i] = readSample(fp);
            out.channels[1][i] = readSample(fp + bps);
        } else {
            float sumL = 0.0f, sumR = 0.0f;
            for (int c = 0; c < ch; ++c) {
                const float s = readSample(fp + (size_t)c * bps);
                if (c % 2 == 0) sumL += s; else sumR += s;
            }
            const float nL = (float)((ch + 1) / 2), nR = (float)(ch / 2);
            out.channels[0][i] = sumL / std::max(1.0f, nL);
            out.channels[1][i] = sumR / std::max(1.0f, nR);
        }
    }
    return true;
}

inline bool decodeAiff(const uint8_t* data, size_t size, DecodedAudio& out, std::string* err, int maxSeconds = 60) {
    if (size < 12 || std::memcmp(data, "FORM", 4) != 0) return false;
    const bool isAifc = (std::memcmp(data + 8, "AIFC", 4) == 0);
    if (!isAifc && std::memcmp(data + 8, "AIFF", 4) != 0) return false;

    uint16_t ch = 0, bits = 0;
    uint32_t nFrames = 0;
    double sr = 0.0;
    bool isFloat = false;
    const uint8_t* snd = nullptr;
    size_t sndBytes = 0;

    size_t pos = 12;
    while (pos + 8 <= size) {
        const char* id = (const char*)(data + pos);
        const uint32_t sz = rdBe32(data + pos + 4);
        pos += 8;
        if (pos + sz > size) break;
        if (std::memcmp(id, "COMM", 4) == 0 && sz >= 18) {
            ch = rdBe16(data + pos);
            nFrames = rdBe32(data + pos + 2);
            bits = rdBe16(data + pos + 6);
            sr = rdExt80(data + pos + 8);
            if (isAifc && sz >= 22) {
                if (std::memcmp(data + pos + 18, "fl32", 4) == 0 || std::memcmp(data + pos + 18, "FL32", 4) == 0) {
                    isFloat = true;
                } else if (std::memcmp(data + pos + 18, "NONE", 4) != 0) {
                    if (err) *err = "Compressed AIFC unsupported";
                    return false;
                }
            }
        } else if (std::memcmp(id, "SSND", 4) == 0 && sz >= 8) {
            const uint32_t offset = rdBe32(data + pos);
            if (8u + offset < sz) {
                snd = data + pos + 8 + offset;
                sndBytes = sz - 8 - offset;
            }
        }
        pos += sz + (sz & 1u);
    }

    if (!snd || ch == 0 || sr < 4000.0 || sr > 192000.0 ||
        (!isFloat && bits != 8 && bits != 16 && bits != 24 && bits != 32) || (isFloat && bits != 32)) {
        if (err) *err = "Unsupported AIFF format";
        return false;
    }
    const size_t bps = bits / 8;
    const size_t frameBytes = (size_t)ch * bps;
    size_t frames = std::min((size_t)nFrames, sndBytes / frameBytes);
    const size_t maxFrames = (size_t)sr * (size_t)maxSeconds;
    if (frames > maxFrames) { frames = maxFrames; out.truncated = true; }
    if (frames < 64) { if (err) *err = "Sample too short (<64 frames)"; return false; }

    const int outCh = ch >= 2 ? 2 : 1;
    out.channels.assign((size_t)outCh, std::vector<float>(frames, 0.0f));
    out.sampleRate = sr;
    out.bits = bits;

    auto readBe = [&](const uint8_t* p) -> float {
        if (isFloat) {
            uint32_t u = rdBe32(p);
            float f = 0.0f;
            std::memcpy(&f, &u, 4);
            return std::isfinite(f) ? std::clamp(f, -1.0f, 1.0f) : 0.0f;
        }
        if (bits == 8) return (int8_t)p[0] / 128.0f;
        if (bits == 16) return (int16_t)rdBe16(p) / 32768.0f;
        if (bits == 24) {
            int32_t v = (int32_t)((p[0] << 16) | (p[1] << 8) | p[2]);
            if (v & 0x800000) v |= 0xFF000000;
            return (float)(v / 8388608.0);
        }
        return (float)((int32_t)rdBe32(p) / 2147483648.0);
    };

    for (size_t i = 0; i < frames; ++i) {
        const uint8_t* fp = snd + i * frameBytes;
        out.channels[0][i] = readBe(fp);
        if (outCh == 2) out.channels[1][i] = readBe(fp + bps);
    }
    return true;
}

inline bool decodeAudioBytes(const uint8_t* data, size_t size, DecodedAudio& out, std::string* err) {
    if (size >= 12 && std::memcmp(data, "RIFF", 4) == 0 && std::memcmp(data + 8, "WAVE", 4) == 0)
        return decodeWav(data, size, out, err);
    if (size >= 12 && std::memcmp(data, "FORM", 4) == 0)
        return decodeAiff(data, size, out, err);
    if (err) *err = "Unsupported audio container (use WAV, AIFF, or VPW)";
    return false;
}

// Trim leading/trailing silence below threshDb (preserving padMs for transients/tails).
// Returns true if trimmed.
inline bool trimSilence(DecodedAudio& audio, float threshDb = -48.0f, int padMs = 8) {
    if (audio.channels.empty() || audio.channels[0].size() <= 64) return false;
    const size_t frames = audio.channels[0].size();
    const int ch = (int)audio.channels.size();
    const float thresh = std::pow(10.0f, threshDb / 20.0f);

    size_t first = frames, last = 0;
    for (size_t i = 0; i < frames; ++i) {
        float m = 0.0f;
        for (int c = 0; c < ch; ++c) m = std::max(m, std::abs(audio.channels[(size_t)c][i]));
        if (m >= thresh) {
            if (first == frames) first = i;
            last = i;
        }
    }
    if (first == frames || last <= first) return false; // all silence; leave untouched
    const size_t pad = (size_t)std::max(0.0, audio.sampleRate * (padMs * 0.001));
    const size_t a = first > pad ? first - pad : 0;
    const size_t b = std::min(frames, last + 1 + pad);
    if (b - a < 64 || (a == 0 && b == frames)) return false;

    for (int c = 0; c < ch; ++c) {
        auto& v = audio.channels[(size_t)c];
        std::move(v.begin() + (ptrdiff_t)a, v.begin() + (ptrdiff_t)b, v.begin());
        v.resize(b - a);
    }
    return true;
}

// Non-destructive range slice in permille [startPm, endPm] (0..1000).
inline bool trimRange(DecodedAudio& audio, int startPm, int endPm) {
    if (audio.channels.empty() || audio.channels[0].size() <= 64) return false;
    const int sp = std::clamp(startPm, 0, 999);
    const int ep = std::clamp(endPm, sp + 1, 1000);
    if (sp == 0 && ep == 1000) return false;
    const size_t frames = audio.channels[0].size();
    const size_t a = (size_t)((uint64_t)frames * (uint64_t)sp / 1000u);
    const size_t b = std::max(a + 64, std::min(frames, (size_t)((uint64_t)frames * (uint64_t)ep / 1000u)));
    if (b > frames || b - a < 64) return false;
    for (auto& v : audio.channels) {
        std::move(v.begin() + (ptrdiff_t)a, v.begin() + (ptrdiff_t)b, v.begin());
        v.resize(b - a);
    }
    return true;
}

// Peak-normalize to targetDb (default -0.5 dBFS). Returns applied gain in dB (0 if untouched).
inline float normalizeAudio(DecodedAudio& audio, float targetDb = -0.5f) {
    if (audio.channels.empty()) return 0.0f;
    float peak = 0.0f;
    for (const auto& v : audio.channels)
        for (float s : v) peak = std::max(peak, std::abs(s));
    if (peak < 1e-4f) return 0.0f;
    const float target = std::pow(10.0f, targetDb / 20.0f);
    const float gain = std::min(31.6f, target / peak); // cap at +30 dB to avoid boosting pure noise floor
    if (std::abs(gain - 1.0f) < 0.01f) return 0.0f;
    for (auto& v : audio.channels)
        for (float& s : v) s = std::clamp(s * gain, -1.0f, 1.0f);
    return 20.0f * std::log10(gain);
}

inline void wrLe16(std::vector<uint8_t>& b, uint16_t v) {
    b.push_back((uint8_t)(v & 0xFF));
    b.push_back((uint8_t)((v >> 8) & 0xFF));
}
inline void wrLe32(std::vector<uint8_t>& b, uint32_t v) {
    b.push_back((uint8_t)(v & 0xFF));
    b.push_back((uint8_t)((v >> 8) & 0xFF));
    b.push_back((uint8_t)((v >> 16) & 0xFF));
    b.push_back((uint8_t)((v >> 24) & 0xFF));
}
inline void wrChunk(std::vector<uint8_t>& out, const char tag[4], const uint8_t* data, size_t n) {
    out.insert(out.end(), tag, tag + 4);
    wrLe32(out, (uint32_t)n);
    if (n > 0 && data) out.insert(out.end(), data, data + n);
    if (n & 1u) out.push_back(0);
}

inline std::string stemName(const std::string& path) {
    std::string b = baseName(path);
    const size_t dot = b.find_last_of('.');
    return dot == std::string::npos ? b : b.substr(0, dot);
}

// Write a standard 44.1 kHz PCM-16 RIFF/WAVE file enriched with Roland V-Synth XT
// VariPhrase chunks (vpsc, vplp, vpno, vpdt) in the exact layout XtWaveFile.cpp reads.
// Playable in any DAW/Move/Koala AND reloads with exact events/loop/key in V-Synth XT.
inline bool saveVxtWav(const std::string& path,
                       const int16_t* pcm, long frames, int channels,
                       int encodeType, int originalKey, int tempo,
                       int64_t loopStart, int64_t loopEnd, int fwdMode, int bwdMode,
                       const std::vector<uint16_t>& vpno, int vpnoCount,
                       const std::vector<uint8_t>& vpdt,
                       std::string* err = nullptr) {
    if (!pcm || frames <= 0 || (channels != 1 && channels != 2)) {
        if (err) *err = "No sample audio to save";
        return false;
    }
    const uint32_t dataBytes = (uint32_t)((size_t)frames * (size_t)channels * sizeof(int16_t));
    std::vector<uint8_t> body;
    body.reserve(dataBytes + vpdt.size() + 256);
    body.insert(body.end(), { 'W', 'A', 'V', 'E' });

    // 1. Standard fmt chunk (PCM 16-bit @ 44100 Hz)
    std::vector<uint8_t> fmt;
    wrLe16(fmt, 1);                              // PCM
    wrLe16(fmt, (uint16_t)channels);
    wrLe32(fmt, 44100u);
    wrLe32(fmt, 44100u * (uint32_t)channels * 2u);
    wrLe16(fmt, (uint16_t)(channels * 2));
    wrLe16(fmt, 16);
    wrChunk(body, "fmt ", fmt.data(), fmt.size());

    // 2. vpsc (sample header, 32 bytes matching XtWaveFile::readHeader)
    std::vector<uint8_t> vpsc(32, 0);
    vpsc[1] = (uint8_t)std::clamp(encodeType, 0, 5);
    vpsc[2] = (uint8_t)(channels == 2 ? 1 : 0);
    for (int k = 0; k < 4; ++k) vpsc[4 + k] = (uint8_t)(((uint32_t)frames >> (8 * k)) & 0xFF);
    vpsc[0x0a] = (uint8_t)std::clamp(originalKey, 0, 127);
    const uint32_t t = (uint32_t)(tempo > 0 ? tempo : 1200000);
    for (int k = 0; k < 4; ++k) vpsc[0x1c + k] = (uint8_t)((t >> (8 * k)) & 0xFF);
    wrChunk(body, "vpsc", vpsc.data(), vpsc.size());

    // 3. vplp (loop header, 28 bytes matching XtWaveFile::readLoops)
    std::vector<uint8_t> vplp(28, 0);
    auto put32 = [&](size_t off, uint32_t val) {
        for (int k = 0; k < 4; ++k) vplp[off + k] = (uint8_t)((val >> (8 * k)) & 0xFF);
    };
    const uint32_t ls = (uint32_t)std::clamp<int64_t>(loopStart, 0, std::max<int64_t>(0, frames - 1));
    const uint32_t le = (uint32_t)std::clamp<int64_t>(loopEnd, ls, std::max<int64_t>(0, frames - 1));
    put32(4, ls);  put32(8, le);
    put32(0x0c, le); put32(0x10, ls);
    vplp[0x18] = (uint8_t)std::clamp(fwdMode, 0, 2);
    vplp[0x19] = (uint8_t)std::clamp(bwdMode, 0, 2);
    vplp[0x1a] = 1; // loopSwitchDecides
    wrChunk(body, "vplp", vplp.data(), vplp.size());

    // 4. vpno + vpdt (VariPhrase event table)
    if (encodeType != 0 && !vpno.empty() && vpnoCount > 0) {
        std::vector<uint8_t> no;
        wrLe32(no, 0);
        wrLe32(no, (uint32_t)std::min<size_t>((size_t)vpnoCount, vpno.size()));
        wrLe32(no, 0);
        for (int i = 0; i < vpnoCount && (size_t)i < vpno.size(); ++i) wrLe16(no, vpno[(size_t)i]);
        wrChunk(body, "vpno", no.data(), no.size());
    }
    if (encodeType != 0 && !vpdt.empty()) {
        wrChunk(body, "vpdt", vpdt.data(), vpdt.size());
    }

    // 5. data chunk last (required by XtWaveFile::findChunks)
    wrChunk(body, "data", (const uint8_t*)pcm, dataBytes);

    std::vector<uint8_t> riff;
    riff.reserve(8 + body.size());
    riff.insert(riff.end(), { 'R', 'I', 'F', 'F' });
    wrLe32(riff, (uint32_t)body.size());
    riff.insert(riff.end(), body.begin(), body.end());

    const std::string tmp = path + ".tmp";
    FILE* f = std::fopen(tmp.c_str(), "wb");
    if (!f) { if (err) *err = "Cannot create output file"; return false; }
    const size_t wrote = std::fwrite(riff.data(), 1, riff.size(), f);
    std::fclose(f);
    if (wrote != riff.size()) {
        std::remove(tmp.c_str());
        if (err) *err = "Disk write failed";
        return false;
    }
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        std::remove(tmp.c_str());
        if (err) *err = "Rename failed";
        return false;
    }
    return true;
}

// Compute 64 single-hex-digit peak buckets ('0'..'f') from interleaved int16 PCM.
inline std::string buildPeaksHex(const int16_t* pcm, long frames, int channels) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string s(64, '0');
    if (!pcm || frames <= 0 || channels <= 0) return s;
    for (int b = 0; b < 64; ++b) {
        const long a = (long)((int64_t)b * frames / 64);
        const long e = std::max(a + 1, (long)((int64_t)(b + 1) * frames / 64));
        int peak = 0;
        const long step = std::max(1L, (e - a) / 256);
        for (long i = a; i < e && i < frames; i += step) {
            for (int c = 0; c < channels; ++c) {
                const int v = std::abs((int)pcm[(size_t)i * (size_t)channels + (size_t)c]);
                if (v > peak) peak = v;
            }
        }
        const int nib = std::clamp((peak * 15 + 16384) / 32768, 0, 15);
        s[(size_t)b] = kHex[nib];
    }
    return s;
}

} // namespace vxtaudio
