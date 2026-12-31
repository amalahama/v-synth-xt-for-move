// test_vxt_fixes.c — Verifies all 3 fixes on Ableton Move hardware:
//   1. Instant preset switching (no rewind during async load) + bank_index + preset=0 compatibility
//   2. ui_hierarchy includes list_param/count_param/name_param
//   3. Real MONO+LEGATO (no retrigger attack spike when overlapping notes)
//   4. Startup audio continuity (underruns & cpu_pct in first second)

#include "plugin_api_v1.h"
#include <dlfcn.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void dummy_log(const char* m) { (void)m; }

static void render_blocks(plugin_api_v2_t* api, void* inst, int n, int* out_peak) {
    int16_t pcm[128 * 2];
    int peak = 0;
    for (int b = 0; b < n; ++b) {
        api->render_block(inst, pcm, 128);
        for (int i = 0; i < 256; ++i) {
            int v = abs((int)pcm[i]);
            if (v > peak) peak = v;
        }
        usleep(2902);
    }
    if (out_peak) *out_peak = peak;
}

int main(int argc, char** argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    const char* dir = argc > 1 ? argv[1] : "/data/UserData/schwung/modules/sound_generators/vxt";
    char soPath[512];
    snprintf(soPath, sizeof(soPath), "%s/dsp.so", dir);

    void* h = dlopen(soPath, RTLD_NOW | RTLD_LOCAL);
    if (!h) { fprintf(stderr, "dlopen failed: %s\n", dlerror()); return 1; }
    move_plugin_init_v2_fn init = (move_plugin_init_v2_fn)dlsym(h, MOVE_PLUGIN_INIT_V2_SYMBOL);
    host_api_v1_t host = {0};
    host.api_version = MOVE_PLUGIN_API_VERSION;
    host.sample_rate = MOVE_SAMPLE_RATE;
    host.frames_per_block = MOVE_FRAMES_PER_BLOCK;
    host.log = dummy_log;

    plugin_api_v2_t* api = init(&host);
    void* inst = api->create_instance(dir, NULL);

    for (int i = 0; i < 300; ++i) {
        char ld[16] = {0};
        api->get_param(inst, "loading", ld, sizeof(ld));
        if (strcmp(ld, "0") == 0) break;
        usleep(50000);
    }

    // Check 1: ui_hierarchy preset browser triple
    char big[16384] = {0};
    int ulen = api->get_param(inst, "ui_hierarchy", big, sizeof(big));
    int hasTriple = strstr(big, "\"list_param\":\"preset\"")
                 && strstr(big, "\"count_param\":\"preset_count\"")
                 && strstr(big, "\"name_param\":\"preset_name\"");
    printf("[1] ui_hierarchy=%d B | preset_browser_triple=%s\n", ulen, hasTriple ? "YES" : "NO");

    // Check 2: Immediate preset readout (no rewind during async load!)
    api->set_param(inst, "preset", "1");
    usleep(5000); // 5 ms — long before disk/cache load finishes!
    char p[16] = {0}, nm[64] = {0}, bi[16] = {0}, bn[32] = {0}, pib[16] = {0};
    api->get_param(inst, "preset", p, sizeof(p));
    api->get_param(inst, "preset_name", nm, sizeof(nm));
    printf("[2a] set preset=1 -> after 5ms: preset=%s name=\"%s\" (expect 1, Solar Circle)\n", p, nm);

    api->set_param(inst, "preset", "2");
    usleep(5000);
    p[0] = nm[0] = '\0';
    api->get_param(inst, "preset", p, sizeof(p));
    api->get_param(inst, "preset_name", nm, sizeof(nm));
    printf("[2b] set preset=2 -> after 5ms: preset=%s name=\"%s\" (expect 2, Mystic Rap)\n", p, nm);

    // Check 2c: Simulate Schwung sound_generator_ui.mjs setBank(1) + setPreset(0)
    api->set_param(inst, "bank_index", "1");
    usleep(10000);
    api->set_param(inst, "preset", "0");
    usleep(5000);
    p[0] = bi[0] = bn[0] = pib[0] = nm[0] = '\0';
    api->get_param(inst, "preset", p, sizeof(p));
    api->get_param(inst, "bank_index", bi, sizeof(bi));
    api->get_param(inst, "bank_name", bn, sizeof(bn));
    api->get_param(inst, "patch_in_bank", pib, sizeof(pib));
    api->get_param(inst, "preset_name", nm, sizeof(nm));
    printf("[2c] setBank(1)+setPreset(0) -> preset=%s bank=%s (%s) in_bank=%s name=\"%s\" (expect 128, Bank B)\n",
           p, bi, bn, pib, nm);

    // Check 3: MONO + LEGATO test with slow attack (if it retriggered, amplitude would collapse!)
    api->set_param(inst, "preset", "0");
    for (int i = 0; i < 120; ++i) {
        char ld[16] = {0};
        api->get_param(inst, "loading", ld, sizeof(ld));
        if (strcmp(ld, "0") == 0) break;
        usleep(25000);
    }
    api->set_param(inst, "osc1_on", "1");
    api->set_param(inst, "osc1_type", "0"); // ANALOG saw
    api->set_param(inst, "osc1_wave", "0");
    api->set_param(inst, "osc2_on", "0");
    api->set_param(inst, "c1_on", "0");
    api->set_param(inst, "c2_on", "0");
    api->set_param(inst, "fx_en", "0");
    api->set_param(inst, "tva_on", "1");
    api->set_param(inst, "vol", "127");
    api->set_param(inst, "mfx", "127");
    api->set_param(inst, "atk", "110"); // ~3s attack
    api->set_param(inst, "dcy", "0");
    api->set_param(inst, "sus", "127");
    api->set_param(inst, "rel", "0");
    api->set_param(inst, "osc1_oa", "0");
    api->set_param(inst, "osc1_lvl", "127");
    api->set_param(inst, "mono", "1");
    api->set_param(inst, "osc1_play", "0");

    char ovr0[16] = {0}, ovr1[16] = {0}, cpu[16] = {0};
    api->get_param(inst, "underruns", ovr0, sizeof(ovr0));
    render_blocks(api, inst, 60, NULL);

    uint8_t n1on[3] = { 0x90, 48, 120 };
    uint8_t n2on[3] = { 0x90, 60, 120 };
    uint8_t n2off[3] = { 0x80, 60, 0 };
    uint8_t n1off[3] = { 0x80, 48, 0 };
    int16_t pcm[128 * 2];

    for (int mode = 0; mode < 2; ++mode) {
        api->set_param(inst, "leg", mode == 0 ? "1" : "0");
        api->set_param(inst, "all_notes_off", "1");
        int silentPeak = 0;
        render_blocks(api, inst, 40, &silentPeak);
        api->on_midi(inst, n1on, 3, MOVE_MIDI_SOURCE_INTERNAL);
        int holdPeak = 0;
        render_blocks(api, inst, 320, NULL);
        render_blocks(api, inst, 20, &holdPeak);
        api->on_midi(inst, n2on, 3, MOVE_MIDI_SOURCE_INTERNAL);
        int minAfter = 32768, endPeak = 0;
        for (int b = 0; b < 80; ++b) {
            api->render_block(inst, pcm, 128);
            int bp = 0;
            for (int i = 0; i < 256; ++i) { int v = abs((int)pcm[i]); if (v > bp) bp = v; }
            if (b >= 15 && b <= 65 && bp < minAfter) minAfter = bp; // 43..188ms after overlap
            if (b >= 70) { if (bp > endPeak) endPeak = bp; }
            usleep(2902);
        }
        api->on_midi(inst, n2off, 3, MOVE_MIDI_SOURCE_INTERNAL);
        api->on_midi(inst, n1off, 3, MOVE_MIDI_SOURCE_INTERNAL);
        double hDb = holdPeak > 0 ? 20.0 * log10(holdPeak / 32768.0) : -120.0;
        double mDb = minAfter > 0 ? 20.0 * log10(minAfter / 32768.0) : -120.0;
        double eDb = endPeak > 0 ? 20.0 * log10(endPeak / 32768.0) : -120.0;
        printf("[3%c] MONO leg=%s: hold=%.1f | min(43..188ms)=%.1f (dip=%+.1f dB) | @220ms=%.1f dBFS\n",
               mode == 0 ? 'a' : 'b', mode == 0 ? "ON " : "OFF", hDb, mDb, mDb - hDb, eDb);
    }

    api->get_param(inst, "underruns", ovr1, sizeof(ovr1));
    api->get_param(inst, "cpu_pct", cpu, sizeof(cpu));
    printf("[4] Performance: cpu=%s%% | play_underruns=%d\n", cpu, atoi(ovr1) - atoi(ovr0));

    api->destroy_instance(inst);
    dlclose(h);
    printf("ALL FIX TESTS DONE!\n");
    return 0;
}
