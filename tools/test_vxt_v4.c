// test_vxt_v4.c — Hardware verification for v0.4.0 VariPhrase Events Editor + Save/Reload VXT WAV + Revert
#include "plugin_api_v1.h"
#include <dlfcn.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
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
    usleep(60000);
    for (int i = 0; i < max_ms / 25; ++i) {
        char ld[16] = {0};
        api->get_param(inst, "loading", ld, sizeof(ld));
        if (strcmp(ld, "0") == 0) return now_ms() - t0;
        usleep(25000);
    }
    return -1.0;
}
static int count_ints(const char* json) {
    if (!json || json[0] != '[' || json[1] == ']') return 0;
    int c = 1;
    for (size_t i = 0; json[i]; ++i) if (json[i] == ',') ++c;
    return c;
}

int main(int argc, char** argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    const char* dir = argc > 1 ? argv[1] : "/data/UserData/schwung/modules/sound_generators/vxt";
    const char* wav = "/data/UserData/UserLibrary/Samples/amalahama/KOALA SAMPLER/Paula.wav";
    const char* saved = "/data/UserData/UserLibrary/Samples/VXT/Paula_vxt.wav";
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
    wait_idle(api, inst, 15000);

    // 1. Load Paula.wav in SOLO mode
    api->set_param(inst, "osc1_enc", "1"); // SOLO
    api->set_param(inst, "osc1_edep", "64");
    api->set_param(inst, "osc1_root", "62");
    api->set_param(inst, "osc1_loop", "1");
    api->set_param(inst, "osc1_lst", "120");
    api->set_param(inst, "osc1_len", "880");
    api->set_param(inst, "osc1_sample", wav);
    double ms1 = wait_idle(api, inst, 25000);
    char ev[1024] = {0}, info[128] = {0};
    api->get_param(inst, "osc1_events", ev, sizeof(ev));
    api->get_param(inst, "osc1_info", info, sizeof(info));
    int n0 = count_ints(ev);
    printf("[1] SOLO loaded in %.1f ms | ev=%d | info=\"%s\"\n    events=%s\n", ms1, n0, info, ev);

    // 2. Add custom VariPhrase event at 450 permille
    api->set_param(inst, "osc1_add_event", "450");
    double ms2 = wait_idle(api, inst, 25000);
    ev[0] = '\0'; info[0] = '\0';
    api->get_param(inst, "osc1_events", ev, sizeof(ev));
    api->get_param(inst, "osc1_info", info, sizeof(info));
    int n1 = count_ints(ev);
    printf("[2] +EV(450) in %.1f ms | ev=%d (delta=%+d) | info=\"%s\"\n", ms2, n1, n1 - n0, info);

    // 3. Save V-Synth tagged WAV to /data/UserData/UserLibrary/Samples/VXT/Paula_vxt.wav
    api->set_param(inst, "osc1_save_wave", "1");
    double ms3 = wait_idle(api, inst, 15000);
    char st[64] = {0};
    api->get_param(inst, "status", st, sizeof(st));
    struct stat sb;
    long fsz = (stat(saved, &sb) == 0) ? (long)sb.st_size : -1;
    printf("[3] SAVE WAV in %.1f ms | status=\"%s\" | size=%ld B\n", ms3, st, fsz);

    // 4. Reload saved Paula_vxt.wav -> must preserve exact event count, root key 62, and loop 120..880!
    api->set_param(inst, "osc1_root", "60");
    api->set_param(inst, "osc1_lst", "0");
    api->set_param(inst, "osc1_len", "1000");
    api->set_param(inst, "osc1_sample", saved);
    double ms4 = wait_idle(api, inst, 20000);
    char root[16] = {0}, lst[16] = {0}, len[16] = {0};
    ev[0] = '\0'; info[0] = '\0';
    api->get_param(inst, "osc1_events", ev, sizeof(ev));
    api->get_param(inst, "osc1_info", info, sizeof(info));
    api->get_param(inst, "osc1_root", root, sizeof(root));
    api->get_param(inst, "osc1_lst", lst, sizeof(lst));
    api->get_param(inst, "osc1_len", len, sizeof(len));
    int n2 = count_ints(ev);
    printf("[4] RELOAD VXT WAV in %.1f ms | ev=%d (expected %d) | root=%s | loop=%s..%s | info=\"%s\"\n",
           ms4, n2, n1, root, lst, len, info);

    // 5. Delete that event at 450 permille
    api->set_param(inst, "osc1_del_event", "450");
    double ms5 = wait_idle(api, inst, 25000);
    ev[0] = '\0';
    api->get_param(inst, "osc1_events", ev, sizeof(ev));
    int n3 = count_ints(ev);
    printf("[5] -EV(450) in %.1f ms | ev=%d (delta=%+d)\n", ms5, n3, n3 - n2);

    // 6. Revert to saved file's unmodified state
    api->set_param(inst, "osc1_revert", "1");
    double ms6 = wait_idle(api, inst, 25000);
    ev[0] = '\0';
    api->get_param(inst, "osc1_events", ev, sizeof(ev));
    printf("[6] REVERT in %.1f ms | ev=%d\n", ms6, count_ints(ev));

    api->destroy_instance(inst);
    dlclose(h);
    printf("ALL V0.4.0 TESTS DONE!\n");
    return 0;
}
