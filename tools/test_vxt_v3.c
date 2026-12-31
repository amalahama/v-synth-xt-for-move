// test_vxt_v3.c — Hardware verification for V-Synth XT v0.3.0 VariPhrase User Sampler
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

static double wait_idle(plugin_api_v2_t* api, void* inst, int max_ms) {
    double t0 = now_ms();
    int steps = max_ms / 25;
    usleep(50000);
    for (int i = 0; i < steps; ++i) {
        char ld[16] = {0};
        api->get_param(inst, "loading", ld, sizeof(ld));
        if (strcmp(ld, "0") == 0) return now_ms() - t0;
        usleep(25000);
    }
    return -1.0;
}

static double play_note(plugin_api_v2_t* api, void* inst, int note, int blocks, int* out_ovr) {
    int16_t pcm[128 * 2];
    uint8_t on[3] = { 0x90, (uint8_t)note, 115 };
    api->on_midi(inst, on, 3, MOVE_MIDI_SOURCE_INTERNAL);
    for (int b = 0; b < 32; ++b) { api->render_block(inst, pcm, 128); usleep(2902); }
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
    uint8_t off[3] = { 0x80, (uint8_t)note, 0 };
    api->on_midi(inst, off, 3, MOVE_MIDI_SOURCE_INTERNAL);
    return peak > 0 ? 20.0 * log10((double)peak / 32768.0) : -120.0;
}

int main(int argc, char** argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    const char* dir = argc > 1 ? argv[1] : "/data/UserData/schwung/modules/sound_generators/vxt";
    const char* wav = argc > 2 ? argv[2] : "/data/UserData/UserLibrary/Samples/amalahama/KOALA SAMPLER/Paula.wav";
    char soPath[512];
    snprintf(soPath, sizeof(soPath), "%s/dsp.so", dir);

    void* h = dlopen(soPath, RTLD_NOW | RTLD_LOCAL);
    if (!h) { fprintf(stderr, "dlopen failed: %s\n", dlerror()); return 1; }
    move_plugin_init_v2_fn init = (move_plugin_init_v2_fn)dlsym(h, MOVE_PLUGIN_INIT_V2_SYMBOL);
    host_api_v1_t host;
    memset(&host, 0, sizeof(host));
    host.api_version = MOVE_PLUGIN_API_VERSION;
    host.sample_rate = MOVE_SAMPLE_RATE;
    host.frames_per_block = MOVE_FRAMES_PER_BLOCK;
    host.log = dummy_log;

    plugin_api_v2_t* api = init(&host);
    void* inst = api->create_instance(dir, NULL);
    if (!inst) { fprintf(stderr, "create_instance failed\n"); return 1; }
    wait_idle(api, inst, 15000);

    char big[8192] = {0};
    int ulen = api->get_param(inst, "ui_hierarchy", big, sizeof(big));
    printf("[1] ui_hierarchy: %d B\n", ulen);
    big[0] = '\0';
    int slen = api->get_param(inst, "user_samples", big, sizeof(big));
    printf("[2] user_samples: %d B | sample_preview=%.160s\n", slen, big);

    // Silence OSC 2, enable OSC 1 clean amp for clear sample verification
    api->set_param(inst, "osc2_on", "0");
    api->set_param(inst, "c1_on", "0");
    api->set_param(inst, "c2_on", "0");
    api->set_param(inst, "tva_on", "0");

    // Compare RAW (trim=0, norm=0) vs AUTO-TRIM + NORMALIZE (trim=1, norm=1) across LITE, SOLO, BACK, ENS
    const char* encs[]  = { "0",       "0",        "1",        "2",         "3" };
    const char* trims[] = { "0",       "1",        "1",        "1",         "1" };
    const char* norms[] = { "0",       "1",        "1",        "1",         "1" };
    const char* names[] = { "RAW_LITE","TN_LITE",  "TN_SOLO",  "TN_BACK",   "TN_ENS" };
    for (int i = 0; i < 5; ++i) {
        api->set_param(inst, "osc1_trim", trims[i]);
        api->set_param(inst, "osc1_norm", norms[i]);
        api->set_param(inst, "osc1_enc", encs[i]);
        api->set_param(inst, "osc1_edep", "64");
        api->set_param(inst, "osc1_sample", wav);
        double ms = wait_idle(api, inst, 25000);
        char info[128] = {0}, peaks[80] = {0}, chits[32] = {0};
        api->get_param(inst, "osc1_info", info, sizeof(info));
        api->get_param(inst, "osc1_peaks", peaks, sizeof(peaks));
        api->get_param(inst, "cache_hits", chits, sizeof(chits));
        int ovr = 0;
        double db = play_note(api, inst, 60, 120, &ovr);
        printf("[3.%d] %-8s | load=%7.1f ms | hits=%s | peak=%6.1f dBFS | ovr=%d | info=\"%s\"\n",
               i + 1, names[i], ms, chits, db, ovr, info);
        if (i == 0 || i == 2) printf("      peaks=%s\n", peaks);
    }

    // Manual destructive TRUNC on loaded sample (200..800 permille)
    api->set_param(inst, "osc1_enc", "1");
    api->set_param(inst, "osc1_strt", "200");
    api->set_param(inst, "osc1_len", "800");
    api->set_param(inst, "osc1_truncate", "1");
    double tms = wait_idle(api, inst, 20000);
    char tinfo[128] = {0};
    api->get_param(inst, "osc1_info", tinfo, sizeof(tinfo));
    printf("[3.6] TRUNC 200..800 | load=%7.1f ms | info=\"%s\"\n", tms, tinfo);

    // Time/Formant/Loop/Start live acoustic design tweak
    api->set_param(inst, "osc1_time", "-24");
    api->set_param(inst, "osc1_form", "18");
    api->set_param(inst, "osc1_loop", "1");
    api->set_param(inst, "osc1_lmod", "2"); // ALT
    int ovr = 0;
    double db = play_note(api, inst, 64, 120, &ovr);
    printf("[4] VariPhrase Time=-24 Form=+18 ALT loop: peak=%6.1f dBFS ovr=%d\n", db, ovr);

    api->set_param(inst, "osc1_clear_sample", "1");
    usleep(50000);
    char clr[64] = {0};
    api->get_param(inst, "osc1_sample", clr, sizeof(clr));
    printf("[5] Clear sample -> osc1_sample=\"%s\"\n", clr);

    api->destroy_instance(inst);
    dlclose(h);
    printf("ALL V0.3.0 SAMPLER TESTS DONE!\n");
    return 0;
}
