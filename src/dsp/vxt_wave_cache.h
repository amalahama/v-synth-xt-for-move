#pragma once
// vxt_wave_cache.h — Persistent binary cache for rebuilt BACKING / ENSEMBLE XtMbBands on /data/UserData/
// Turns 4-8 s Sh4Interp multi-band rebuilds on Cortex-A72 into ~5 ms disk reads on every subsequent load.
#include "XtEncoded.h"
#include "XtMultiBandPlayer.h"
#include <cstdint>
#include <cstdio>
#include <string>
#include <sys/stat.h>

namespace vxtcache {

inline constexpr uint32_t kMagic = 0x57545856u; // "VXTW"
inline constexpr uint32_t kVersion = 1u;

inline void ensureDir(const std::string& dir) {
    mkdir(dir.c_str(), 0755);
}

inline std::string cachePath(const std::string& dir, int slotNum, int encodeType, int channels, long frames) {
    char name[128];
    std::snprintf(name, sizeof(name), "%s/w%03d_t%d_c%d_f%ld.vxtw", dir.c_str(), slotNum, encodeType, channels, frames);
    return name;
}

inline std::string userCachePath(const std::string& dir, uint64_t hash64, int encodeType, int depth) {
    char name[128];
    std::snprintf(name, sizeof(name), "%s/u_%016llx_t%d_d%d.vxtw",
                  dir.c_str(), (unsigned long long)hash64, encodeType, depth);
    return name;
}

template <typename T>
inline bool writePod(FILE* f, const T& v) { return std::fwrite(&v, sizeof(T), 1, f) == 1; }

template <typename T>
inline bool readPod(FILE* f, T& v) { return std::fread(&v, sizeof(T), 1, f) == 1; }

inline bool saveBands(const std::string& path, const XtEncoded& enc) {
    if (enc.type != 3 && enc.type != 5) return false;
    std::string tmp = path + ".tmp";
    FILE* f = std::fopen(tmp.c_str(), "wb");
    if (!f) return false;
    bool ok = writePod(f, kMagic) && writePod(f, kVersion)
           && writePod(f, (int32_t)enc.type) && writePod(f, (int32_t)enc.channels)
           && writePod(f, (int64_t)enc.frames) && writePod(f, (int32_t)enc.bands.channels);
    const uint32_t vpdtLen = (uint32_t)enc.vpdt.size();
    ok = ok && writePod(f, vpdtLen);
    if (ok && vpdtLen > 0) ok = std::fwrite(enc.vpdt.data(), 1, vpdtLen, f) == vpdtLen;
    const uint32_t vpnoLen = (uint32_t)enc.vpno.size();
    ok = ok && writePod(f, vpnoLen) && writePod(f, (int32_t)enc.vpnoCount);
    if (ok && vpnoLen > 0) ok = std::fwrite(enc.vpno.data(), sizeof(uint16_t), vpnoLen, f) == vpnoLen;
    for (int k = 0; ok && k < 6; ++k) {
        const int64_t l = (int64_t)enc.bands.len[k];
        const uint32_t sz = (uint32_t)enc.bands.buf[k].size();
        ok = writePod(f, l) && writePod(f, sz);
        if (ok && sz > 0) ok = std::fwrite(enc.bands.buf[k].data(), sizeof(int16_t), sz, f) == sz;
    }
    const uint32_t sampLen = (uint32_t)enc.samples.size();
    ok = ok && writePod(f, sampLen);
    if (ok && sampLen > 0) ok = std::fwrite(enc.samples.data(), sizeof(int16_t), sampLen, f) == sampLen;
    std::fclose(f);
    if (ok) {
        std::rename(tmp.c_str(), path.c_str());
        return true;
    }
    std::remove(tmp.c_str());
    return false;
}

inline std::shared_ptr<XtEncoded> loadBands(const std::string& path) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return nullptr;
    uint32_t magic = 0, ver = 0, vpdtLen = 0, vpnoLen = 0, sampLen = 0;
    int32_t type = 0, ch = 0, bch = 0, vpnoCount = 0;
    int64_t frames = 0;
    bool ok = readPod(f, magic) && readPod(f, ver) && magic == kMagic && ver == kVersion
           && readPod(f, type) && readPod(f, ch) && readPod(f, frames) && readPod(f, bch)
           && (type == 3 || type == 5) && (ch == 1 || ch == 2) && frames > 0;
    auto enc = std::make_shared<XtEncoded>();
    if (ok) {
        enc->type = type; enc->channels = ch; enc->frames = (long)frames; enc->stored = true;
        enc->bands.channels = bch;
        ok = readPod(f, vpdtLen) && vpdtLen < (64u << 20);
        if (ok && vpdtLen > 0) {
            enc->vpdt.resize(vpdtLen);
            ok = std::fread(enc->vpdt.data(), 1, vpdtLen, f) == vpdtLen;
        }
        ok = ok && readPod(f, vpnoLen) && readPod(f, vpnoCount) && vpnoLen < (1u << 20);
        if (ok) {
            enc->vpnoCount = vpnoCount;
            if (vpnoLen > 0) {
                enc->vpno.resize(vpnoLen);
                ok = std::fread(enc->vpno.data(), sizeof(uint16_t), vpnoLen, f) == vpnoLen;
            }
        }
        for (int k = 0; ok && k < 6; ++k) {
            int64_t l = 0; uint32_t sz = 0;
            ok = readPod(f, l) && readPod(f, sz) && sz < (32u << 20);
            if (ok) {
                enc->bands.len[k] = (long)l;
                if (sz > 0) {
                    enc->bands.buf[k].resize(sz);
                    ok = std::fread(enc->bands.buf[k].data(), sizeof(int16_t), sz, f) == sz;
                }
            }
        }
        ok = ok && readPod(f, sampLen) && sampLen < (32u << 20);
        if (ok && sampLen > 0) {
            enc->samples.resize(sampLen);
            ok = std::fread(enc->samples.data(), sizeof(int16_t), sampLen, f) == sampLen;
        }
    }
    std::fclose(f);
    if (!ok) return nullptr;
    enc->wave.channels = bch;
    enc->wave.vpdt = enc->vpdt.data();
    enc->wave.vpdtBytes = enc->vpdt.size();
    xtMbAttach(enc->bands, enc->wave);
    return enc;
}

} // namespace vxtcache
