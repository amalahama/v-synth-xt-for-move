// test_vxt_v2.c — Hardware verification suite for V-Synth XT Schwung module v0.2.0
// Tests:
//   1. dlopen + move_plugin_init_v2 + create_instance
//   2. Pre-indexed factory patch names (preset_names_0..7)
//   3. ui_hierarchy size & basic JSON check (< 65536 B)
//   4. Async patch loading + persistent wave cache creation & cache-hit speedup
//   5. Web UI keyboard bridge (note_on / note_off) + Time Trip Pad (trip_x/y/k)
//   6. Representative parameter read/write across OSC/COSM/TVA/LFO/Arp/FX
//   7. Clean destroy_instance + dlclose (exit 0)

#include "plugin_api_v1.h"
#include <dlfcn.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static void dummy_log(const char* m) { printf("[LOG] %s\n", m); }

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec * 1e-6;
}

static int count_json_strings(const char* s) {
    int count = 0;
    int in_str = 0;
    for (size_t i = 0; s[i]; ++i) {
        if (s[i] == '\\' && in_str && s[i + 1]) { ++i; continue; }
        if (s[i] == '"') {
            if (!in_str) in_str = 1;
            else { in_str = 0; ++count; }
        }
    }
    return count;
}

static double wait_patch(plugin_api_v2_t* api, void* inst, int target) {
    double t0 = now_ms();
    char pval[16];
    snprintf(pval, sizeof(pval), "%d", target);
    api->set_param(inst, "preset", pval);
    for (int w = 0; w < 300; ++w) {
        char cur[16] = {0}, ld[16] = {0};
        api->get_param(inst, "preset", cur, sizeof(cur));
        api->get_param(inst, "loading", ld, sizeof(ld));
        if (atoi(cur) == target && atoi(ld) == 0) return now_ms() - t0;
        usleep(25000);
    }
    return -1.0;
}

static double play_chord_ms(plugin_api_v2_t* api, void* inst, int use_web_kbd, int blocks, int* out_ovr) {
    int16_t pcm[128 * 2];
    const uint8_t notes[3] = { 48, 55, 64 };
    if (use_web_kbd) {
        api->set_param(inst, "note_on", "60,110");
    } else {
        for (int k = 0; k < 3; ++k) {
            uint8_t msg[3] = { 0x90, notes[k], 105 };
            api->on_midi(inst, msg, 3, MOVE_MIDI_SOURCE_INTERNAL);
        }
    }
    for (int b = 0; b < 48; ++b) { api->render_block(inst, pcm, 128); usleep(2902); }
    char ovr0[32] = {0};
    api->get_param(inst, "underruns", ovr0, sizeof(ovr0));
    int baseOvr = atoi(ovr0);

    int peak = 0;
    for (int b = 0; b < blocks; ++b) {
        api->render_block(inst, pcm, 128);
        for (int i = 0; i < 256; ++i) {
            int v = abs((int)pcm[i]);
            if (v > peak) peak = v;
        }
        usleep(2902);
    }
    char ovr1[32] = {0};
    api->get_param(inst, "underruns", ovr1, sizeof(ovr1));
    if (out_ovr) *out_ovr = atoi(ovr1) - baseOvr;

    if (use_web_kbd) {
        api->set_param(inst, "note_off", "60");
    } else {
        for (int k = 0; k < 3; ++k) {
            uint8_t msg[3] = { 0x80, notes[k], 0 };
            api->on_midi(inst, msg, 3, MOVE_MIDI_SOURCE_INTERNAL);
        }
    }
    return peak > 0 ? 20.0 * log10((double)peak / 32768.0) : -120.0;
}

int main(int argc, char** argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    const char* dir = argc > 1 ? argv[1] : "/data/UserData/schwung/modules/sound_generators/vxt";
    char soPath[512];
    snprintf(soPath, sizeof(soPath), "%s/dsp.so", dir);

    printf("[1] dlopen %s\n", soPath);
    void* h = dlopen(soPath, RTLD_NOW | RTLD_LOCAL);
    if (!h) { fprintf(stderr, "dlopen failed: %s\n", dlerror()); return 1; }
    move_plugin_init_v2_fn init = (move_plugin_init_v2_fn)dlsym(h, MOVE_PLUGIN_INIT_V2_SYMBOL);
    if (!init) { fprintf(stderr, "missing init symbol\n"); return 1; }

    host_api_v1_t host;
    memset(&host, 0, sizeof(host));
    host.api_version = MOVE_PLUGIN_API_VERSION;
    host.sample_rate = MOVE_SAMPLE_RATE;
    host.frames_per_block = MOVE_FRAMES_PER_BLOCK;
    host.log = dummy_log;

    plugin_api_v2_t* api = init(&host);
    void* inst = api->create_instance(dir, NULL);
    if (!inst) { fprintf(stderr, "create_instance failed\n"); return 1; }

    char buf[128] = {0};
    for (int i = 0; i < 300; ++i) {
        buf[0] = '\0';
        if (api->get_error(inst, buf, sizeof(buf)) > 0 && buf[0]) {
            fprintf(stderr, "plugin error: %s\n", buf);
            api->destroy_instance(inst);
            return 1;
        }
        buf[0] = '\0';
        api->get_param(inst, "loading", buf, sizeof(buf));
        if (strcmp(buf, "0") == 0) break;
        usleep(50000);
    }

    char cnt[32] = {0}, name[64] = {0}, bank[32] = {0}, bcnt[16] = {0};
    api->get_param(inst, "preset_count", cnt, sizeof(cnt));
    api->get_param(inst, "preset_name", name, sizeof(name));
    api->get_param(inst, "bank_name", bank, sizeof(bank));
    api->get_param(inst, "bank_count", bcnt, sizeof(bcnt));
    printf("[2] Ready! presets=%s banks=%s current=\"%s\" (%s)\n", cnt, bcnt, name, bank);

    char big[65536];
    int ulen = api->get_param(inst, "ui_hierarchy", big, sizeof(big));
    printf("[3] ui_hierarchy: %d bytes (limit 65536) valid_edges=%d\n",
           ulen, (ulen > 2 && big[0] == '{' && big[ulen - 1] == '}') ? 1 : 0);

    int totalNames = 0;
    for (int b = 0; b < 8; ++b) {
        char k[32];
        snprintf(k, sizeof(k), "preset_names_%d", b);
        big[0] = '\0';
        int nlen = api->get_param(inst, k, big, sizeof(big));
        int items = nlen > 0 ? count_json_strings(big) : 0;
        totalNames += items;
        if (b < 4 || items > 0)
            printf("    %s: %d bytes, %d names\n", k, nlen, items);
    }
    printf("    total pre-indexed names: %d\n", totalNames);

    // Cold/warm patch loads + wave cache verification
    printf("[4] Async patch switching + wave cache benchmark:\n");
    const int seq[] = { 0, 1, 2, 1, 2 };
    for (size_t i = 0; i < sizeof(seq) / sizeof(seq[0]); ++i) {
        int idx = seq[i];
        double ms = wait_patch(api, inst, idx);
        char pname[64] = {0}, chits[32] = {0}, cpu[32] = {0};
        api->get_param(inst, "preset_name", pname, sizeof(pname));
        api->get_param(inst, "cache_hits", chits, sizeof(chits));
        int ovr = 0;
        double db = play_chord_ms(api, inst, 0, 172, &ovr); // ~0.5 s
        api->get_param(inst, "cpu_pct", cpu, sizeof(cpu));
        printf("    pass %zu patch %03d \"%-12s\" | load=%7.1f ms | cache_hits=%s | peak=%6.1f dBFS | cpu=%5s%% | ovr=%d\n",
               i + 1, idx + 1, pname, ms, chits, db, cpu, ovr);
    }

    // Web UI keyboard + Time Trip Pad + param round-trip
    printf("[5] Web UI note_on/note_off + Time Trip Pad + params:\n");
    api->set_param(inst, "trip_x", "64");
    api->set_param(inst, "trip_y", "96");
    api->set_param(inst, "trip_k", "40");
    int ovr = 0;
    double wdb = play_chord_ms(api, inst, 1, 120, &ovr);
    api->set_param(inst, "trip_x", "0");
    api->set_param(inst, "trip_y", "0");
    printf("    web_kbd+trip peak=%6.1f dBFS ovr=%d\n", wdb, ovr);

    const char* checkKeys[] = { "osc1_time", "osc1_form", "c1_cut", "c1_res", "atk", "rel", "arp_on", "msm_on", "fx_en", "osc1_pa", "osc2_pr" };
    int okParams = 0;
    for (size_t i = 0; i < sizeof(checkKeys) / sizeof(checkKeys[0]); ++i) {
        api->set_param(inst, checkKeys[i], "1");
        char rb[32] = {0};
        api->get_param(inst, checkKeys[i], rb, sizeof(rb));
        if (strcmp(rb, "1") == 0) ++okParams;
        else fprintf(stderr, "    PARAM MISMATCH %s -> %s\n", checkKeys[i], rb);
    }
    printf("    param round-trip: %d/%zu OK\n", okParams, sizeof(checkKeys) / sizeof(checkKeys[0]));

    api->set_param(inst, "all_notes_off", "1");
    api->destroy_instance(inst);
    dlclose(h);
    printf("ALL V0.2.0 TESTS DONE!\n");
    return 0;
}
