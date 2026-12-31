# V-Synth XT for Move

[![Donate with PayPal](https://img.shields.io/badge/Donate-PayPal-00457C.svg?style=for-the-badge&logo=paypal&logoColor=white)](https://paypal.me/amalahama)

<p align="center">
  <img src="docs/v-synth-xt.jpg" alt="Roland V-Synth XT" width="760">
</p>

A **Schwung** sound generator module (`vxt`) that emulates the **Roland V-Synth XT** natively on **Ableton Move** (`aarch64` Linux, `4× Cortex-A72 @ 1.5 GHz`).

Built on the native C++20 synthesis core from [`biggator6/vsynth-emu`](https://github.com/biggator6/vsynth-emu) paired with the **Gearmulator / asmjit ARM64 JIT** ESP4 effects DSP engine (`esp-native` from [`zerosize-audio/vxt`](https://github.com/zerosize-audio/vxt)), replacing the slow interpreted effects chip with a **13.1× faster** JIT-compiled engine.

> **Important — Firmware / ROM Required:** This repository and its releases **do not include any Roland firmware, ROMs, preset disks, or copyrighted audio**. You **must** supply your own legally obtained Roland V-Synth XT ROM files for the module to run.
>
> **Tested Firmware Version:** All development and Ableton Move hardware tests were performed using **Roland V-Synth XT System Update v2.02** (`VSYNTHXTv202.zip`):
> - `V-SynthXT.rom.2.bin` (`8,750,477` bytes) — **required** (OS/synthesis tables & ESP4 FX code)
> - `V-SynthXTDiskImage.bin.0.bin` (`65,536,000` bytes) — *optional* (unlocks all 512 factory patches & preset waves)

---

## Features

- **3-Core Forked Engine (`forks_processes: true`)**
  - Core 0: `XtSynth` instance A (synthesis + full mono/legato engine)
  - Core 1: `XtSynth` instance B (polyphonic voice offload, `condition_variable` idle)
  - Core 2: ARM64 JIT **ESP4 Effects Unit** (`gearmulator` + `asmjit`) + `SCHED_IDLE` async loader/encoder
  - Core 3: 100% untouched for Ableton Move SPI audio/UI callbacks (FIFO 70–91)
- **512 Factory Patches + User `.p00` Banks**
  - Pre-indexed at boot for instant browsing across Banks A–D (and optional `User 1–4` `.p00` patches in `banks/`)
  - Non-blocking background loading with instant preset name readout (`list_param` / `count_param` / `name_param`)
  - Persistent binary **`VXTW` wave cache** on `/data/UserData/` — reduces multi-band `BACKING`/`ENSEMBLE` patch loads from **4.7–8.4 s** down to **~50 ms–0.7 s**
- **Real MONO & LEGATO Routing**
  - Automatically routes all notes to `XtSynth` instance A when `Mono = ON` or `Playback Mode = LEGAT`, preserving true overlapping legato envelopes, portamento, and sample phase continuity
- **VariPhrase User Sample Import & Acoustic Design**
  - Load **WAV** (8/16/24/32-bit PCM, IEEE Float 32-bit, `WAVE_FORMAT_EXTENSIBLE`), **AIFF/AIFC**, and native **V-Synth `.vpw`** files from `/data/UserData/UserLibrary/{Samples,Recordings}` or `vxt/samples/`
  - All 4 Roland encode modes: **`LITE`**, **`SOLO`**, **`BACK` (BACKING)**, **`ENS` (ENSEMBLE)** + **`Encode Depth`**
  - **Auto-Trim** (`-48 dBFS` + `8 ms` pad), **Peak Normalize** (`-0.5 dBFS`), and destructive **`TRUNC`** by range
  - **VariPhrase Event Editor** (`vpdt` / `vpno`): waveform zoom (`1×–16×`), `PREV`/`NEXT`, `+EV`/`-EV`
  - **Save & Reload V-Synth-tagged `.wav`**: writes standard 44.1 kHz PCM-16 WAV enriched with `vpsc`, `vplp`, `vpno`, and `vpdt` chunks to `/data/UserData/UserLibrary/Samples/VXT/` (playable in Ableton Live/Move/Koala and reloads events, root key, and loop points in ~60 ms)
- **Complete Move OLED UI (`188` `chain_params`, `21` levels, `9` native `viz` groups)**
  - Covers `VariPhrase`, `Samples / Wave`, `OSC 1 & 2`, `MOD & Struct`, `COSM 1 & 2`, `Envelopes` (TVA, OSC 1, OSC 2), `LFOs 1–5`, `Voice & Tune`, `FX & Trip`, and `Arp & MSM`
- **Remote Web UI (`web_ui.html` — Design D)**
  - Faithful browser recreation of `vsynth-emu` Design D with `Dark` / `Light` / `Contrast` skins, dynamic Structure 1/2/3 SVG diagram, circular Time Trip X/Y pad, live OSC waveforms & COSM filter curves, ADSR visualizations, searchable 512-patch browser, playable C2–C5 keyboard, and dedicated **`SAMPLES`** wave/event editor

| Design D Remote UI — `SYNTH` | Design D Remote UI — `SAMPLES` |
|---|---|
| ![Web UI Synth](docs/web_ui_synth.png) | ![Web UI Samples](docs/web_ui_samples.png) |

<p align="center">
  <img src="docs/oled_overview.png" alt="Ableton Move OLED Screens Overview" width="820">
</p>

---

## Measured Performance on Ableton Move Hardware

Measured on real `Cortex-A72` cores 0–2 at **44,100 Hz / 128 frames** (`2,902.5 µs` block period):

| Test | Result | Notes |
|---|---:|---|
| `XtFxChip` (interpreted baseline) | `4,067.8 µs` (`140.2%`) | 1,034 overruns |
| `esp-native` ARM64 JIT (`asmjit`) | **`310.6 µs` (`10.7%`)** | **0 overruns (13.1× faster)** |
| 8-voice Dual-COSM + ESP JIT FX (3 cores) | **`1,491.7 µs` (`51.4%`)** | **0 overruns** |
| `"Solar Circle"` warm cache load | **`656.6 ms`** (RAM: `402.6 ms`) | Down from `4,711.5 ms` cold |
| `"Mystic Rap"` warm cache load | **`731.5 ms`** (RAM: `279.0 ms`) | Down from `8,439.3 ms` cold |
| User WAV `BACK`/`ENS` cached (`VXTW`) | **`50.1 ms`** | 0 underruns |
| Saved V-Synth `.wav` reload (`Paula_vxt.wav`) | **`60.2 ms`** | Restores 6 events, root & loop |
| `MONO + LEGATO` A/B test (`leg=ON` vs `OFF`) | `-7.2 dB` dip vs `-74.3 dB` drop | Continuous envelope, no retrigger |

---

## Installation (Schwung Modules Manager)

1. Download **`vxt-module.tar.gz`** from the [Releases](https://github.com/amalahama/v-synth-xt-for-move/releases) page (or install directly via **Schwung Modules Manager** using `https://github.com/amalahama/v-synth-xt-for-move`).
2. Extract or let Schwung install into:
   ```text
   /data/UserData/schwung/modules/sound_generators/vxt/
   ```
3. **Add your own Roland V-Synth XT v2.02 firmware files** into `roms/`:
   ```text
   /data/UserData/schwung/modules/sound_generators/vxt/roms/
   ├── V-SynthXT.rom.2.bin             # Required (8,750,477 bytes)
   └── V-SynthXTDiskImage.bin.0.bin    # Optional (65,536,000 bytes — unlocks 512 factory patches & preset waves)
   ```
   *(Optional: place custom `.p00` patches in `banks/` and WAV/AIFF/VPW samples in `samples/` or `/data/UserData/UserLibrary/Samples/`.)*
4. Load **V-Synth XT** on any Track in Schwung, and optionally open **`http://move.local:7700/remote-ui`** for the full Design D Web UI.

---

## Controls Quick Reference

- **Main Jog / Left / Right:** Browse all 512 patches (instant name readout via pre-indexed table)
- **Shift + Left / Right:** Switch Banks (`Bank A–D`, optional `User 1–4`)
- **Up / Down:** Octave transpose (`-3` to `+3`)
- **Legato Pads:** `Voice & Tune → Mono = MONO, Leg = On` (or `Samples / Wave → Play = LEGAT`)
- **User Samples:** `Samples / Wave → OSC 1/2 Sample` (OLED browser rooted at `/data/UserData/UserLibrary`) or **`SAMPLES`** tab in Remote UI

---

## Repository Structure

```text
v-synth-xt-for-move/
├── release.json                 # Schwung Modules Manager release pointer
├── LICENSE                      # GPL-3.0-only
├── docs/                        # Hero image & verified UI previews
├── src/
│   ├── dsp/                     # C++20 Schwung DSP plugin, audio loader, wave cache & generated params
│   │   ├── dsp_plugin.cpp
│   │   ├── plugin_api_v1.h
│   │   ├── sources_vxt.txt
│   │   ├── vxt_audio_load.h
│   │   ├── vxt_params.h
│   │   └── vxt_wave_cache.h
│   └── module/                  # Schwung runtime bundle files
│       ├── module.json
│       ├── ui.js
│       ├── web_ui.html
│       └── help.json
├── tools/                       # Param generator, Zig ARM64 cross-build script & on-device test suites
└── scripts/
    └── package_release.ps1      # Builds clean vxt-module.tar.gz (excludes roms/ & firmware)
```

---

## Building from Source

Cross-compilation uses **Zig** (`aarch64-linux-gnu.2.28`, `-mcpu=cortex_a72`, `-O3`, `-ffp-contract=off`):

1. Clone upstream engines locally (not redistributed here):
   - [`biggator6/vsynth-emu`](https://github.com/biggator6/vsynth-emu) → `../vsynth-emu/`
   - [`zerosize-audio/vxt`](https://github.com/zerosize-audio/vxt) (`crates/esp-native`) → `../vxt-esp-src/`
2. Regenerate parameter header and `module.json` if modified:
   ```powershell
   python tools\gen_params.py
   ```
3. Build `dsp.so` for Ableton Move (`aarch64`) and package the release tarball:
   ```powershell
   powershell -ExecutionPolicy Bypass -File tools\build_vxt_arm64.ps1
   powershell -ExecutionPolicy Bypass -File scripts\package_release.ps1
   ```
   Output: `dist/vxt-module.tar.gz` (extracts to `vxt/` without any Roland ROMs).

---

## Roadmap

- VC-2 Vocal Designer companion module (using `rom.4`)
- Per-zone editing & detailed `XtFxCatalog` FX parameter controls in the Web UI
- Live audio-input sampling companion

---

## Support & Donations

If you enjoy **V-Synth XT for Move** and would like to support ongoing development, bug fixes, and future releases, donations are greatly appreciated:

[![Donate with PayPal](https://img.shields.io/badge/Donate-PayPal-00457C.svg?style=for-the-badge&logo=paypal&logoColor=white)](https://paypal.me/amalahama)

---

## Credits & License

- **V-Synth XT synthesis engine:** [`biggator6/vsynth-emu`](https://github.com/biggator6/vsynth-emu) (GPL-3.0)
- **ESP4 ARM64 JIT engine:** [`dsp56300/gearmulator`](https://github.com/dsp56300/gearmulator) / [`zerosize-audio/vxt`](https://github.com/zerosize-audio/vxt) (GPL-3.0)
- **Host platform:** [`charlesvestal/schwung`](https://github.com/charlesvestal/schwung)

Licensed under **GPL-3.0-only**. See [LICENSE](LICENSE).
