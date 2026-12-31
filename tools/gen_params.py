#!/usr/bin/env python3
"""
Single source of truth for all Roland V-Synth XT (vsynth-emu) parameters in Schwung.
Generates:
  - vxt_params.h      (C++ enum, metadata table, apply/extract helpers, compact ui_hierarchy JSON)
  - module.json       (Schwung api_version: 2 descriptor with chain_params < 64 KB)
  - web_params.json   (Parameter metadata embedded/loaded by web_ui.html)
"""
import json
from pathlib import Path

OUT_DIR = Path(__file__).resolve().parent

# Tuple: (key, name, short, ptype, min, max, default, options_or_None, cpp_field_or_None)
# cpp_field uses `c.` (XtControls). Special virtual keys use None.
ANALOG_WAVES = ["SAW", "SQR", "TRI", "SIN", "RMP", "JNO", "HQS", "HQQ", "NS", "LAS", "LAQ", "SSW", "FB", "XMD"]
OSC_TYPES = ["ANALOG", "PCM", "EXT IN"]
MOD_TYPES = ["MIX", "RING", "FM", "ENVR", "SYNC"]
STRUCT_TYPES = ["Type1", "Type2", "Type3"]
TIME_OFFSETS = ["BWD", "ZERO", "FWD"]
SUB_OCTS = ["OFF", "-2", "-1", "0"]
COSM_TYPES = [
    "TVF", "DynTVF", "DualF", "TBF", "Comb", "SBF1", "SBF2", "Res",
    "FreqS", "LoFi", "Comp", "Lim", "WShp", "OD/DS", "Amp", "Spk"
]
FILTER_TYPES = ["LP24", "BP24", "HP24", "NT24", "PK24", "LP12", "BP12", "HP12", "NT12", "PK12", "LP6", "HP6"]
LFO_WAVES = ["SIN", "TRI", "SAW", "SQR", "RND", "TRP", "S&H", "CHS"]
FADE_MODES = ["ON<", "ON>", "OFF<", "OFF>"]
ARP_MOTIFS = ["UP", "DOWN", "U&D", "RND", "ORD", "RHY", "PHR", "AUTO"]
ARP_GRIDS = ["1/4", "1/8", "1/8T", "1/16", "1/16T", "1/32"]
MSM_SYNCS = ["OFF", "PART", "VOICE"]
OFF_ON = ["Off", "On"]
ENC_TYPES = ["LITE", "SOLO", "BACK", "ENS"]
PLAY_MODES = ["RETRG", "LEGAT", "STEP", "EVENT"]
LOOP_MODES = ["SHOT", "FWD", "ALT"]

PARAMS = []

def P_int(key, name, short, lo, hi, default, field):
    PARAMS.append((key, name, short, "int", lo, hi, default, None, field))

def P_enum(key, name, short, options, default, field):
    PARAMS.append((key, name, short, "enum", 0, len(options) - 1, default, options, field))

# ── OSC 1 & OSC 2 ────────────────────────────────────────────────────────────
for idx, pfx, expr in [(1, "osc1_", "c"), (2, "osc2_", "c.osc2")]:
    P_enum(f"{pfx}on", f"OSC{idx} Sw", f"O{idx}Sw", OFF_ON, 1 if idx == 1 else 0, f"{expr}.on")
    P_enum(f"{pfx}type", f"OSC{idx} Type", f"O{idx}Tp", OSC_TYPES, 1 if idx == 1 else 0, f"{expr}.oscType")
    P_enum(f"{pfx}wave", f"OSC{idx} Wave", f"O{idx}Wv", ANALOG_WAVES, 0, f"{expr}.ana.wave")
    P_int(f"{pfx}pitch", f"OSC{idx} Pitch", "Pitch", -63, 63, 0, f"{expr}.oscPitch")
    P_int(f"{pfx}coarse", f"OSC{idx} Coarse", "Crs", -48, 48, 0, f"{expr}.oscCoarse")
    P_int(f"{pfx}fine", f"OSC{idx} Fine", "Fine", -50, 50, 0, f"{expr}.oscFine")
    P_int(f"{pfx}time", f"OSC{idx} Time", "Time", -63, 63, 0, f"{expr}.oscTime")
    P_enum(f"{pfx}toff", f"OSC{idx} T.Off", "TOff", TIME_OFFSETS, 2, f"{expr}.oscTimeOffset")
    P_int(f"{pfx}form", f"OSC{idx} Formant", "Form", -63, 63, 0, f"{expr}.oscFormant")
    P_int(f"{pfx}energy", f"OSC{idx} Energy", "Enrg", 0, 127, 0, f"{expr}.energy")
    P_int(f"{pfx}lvl", f"OSC{idx} Level", "Lvl", 0, 127, 127, f"{expr}.oscLevel")
    P_int(f"{pfx}gain", f"OSC{idx} W.Gain", "Gain", -12, 12, 0, f"{expr}.waveGain")
    P_enum(f"{pfx}vari", f"OSC{idx} Vari", "Vari", OFF_ON, 1, f"{expr}.vari")
    P_enum(f"{pfx}robot", f"OSC{idx} Robot", "Rob", OFF_ON, 0, f"{expr}.robot")
    P_enum(f"{pfx}loop", f"OSC{idx} Loop", "Loop", OFF_ON, 0, f"{expr}.loop")
    P_enum(f"{pfx}sync", f"OSC{idx} T.Sync", "TSyn", OFF_ON, 0, f"{expr}.tempoSync")
    P_int(f"{pfx}imp", f"OSC{idx} Impact", "Imp", 0, 40, 10, f"{expr}.ana.impact")
    P_int(f"{pfx}pw", f"OSC{idx} PW", "PW", -63, 63, 0, f"{expr}.ana.pw")
    P_int(f"{pfx}fat", f"OSC{idx} Fat", "Fat", 0, 127, 0, f"{expr}.ana.fat")
    P_int(f"{pfx}det", f"OSC{idx} Detune", "Det", -63, 63, 0, f"{expr}.ana.detune")
    P_enum(f"{pfx}subo", f"OSC{idx} SubOct", "SubO", SUB_OCTS, 0, f"{expr}.ana.subOctave")
    P_int(f"{pfx}subl", f"OSC{idx} SubLvl", "SubL", 0, 127, 127, f"{expr}.ana.subLevel")
    # OSC envelopes depths + Amp env (unambiguous O1/O2 short labels!)
    P_int(f"{pfx}pd", f"O{idx} PEnv D", f"{idx}PED", -63, 63, 0, f"{expr}.pDepth")
    P_int(f"{pfx}td", f"O{idx} TEnv D", f"{idx}TED", -63, 63, 0, f"{expr}.tDepth")
    P_int(f"{pfx}fd", f"O{idx} FEnv D", f"{idx}FED", -63, 63, 0, f"{expr}.fDepth")
    P_int(f"{pfx}oa", f"O{idx} Amp A", f"{idx}AA", 0, 127, 0, f"{expr}.oAttack")
    P_int(f"{pfx}od", f"O{idx} Amp D", f"{idx}AD", 0, 127, 0, f"{expr}.oDecay")
    P_int(f"{pfx}os", f"O{idx} Amp S", f"{idx}AS", 0, 127, 127, f"{expr}.oSustain")
    P_int(f"{pfx}or", f"O{idx} Amp R", f"{idx}AR", 0, 127, 127, f"{expr}.oRelease")
    # OSC Pitch / Time / Formant envelope ADSR (deep editing)
    P_int(f"{pfx}pa", f"O{idx} P.Atk", f"{idx}PA", 0, 127, 0, f"{expr}.pAttack")
    P_int(f"{pfx}pdc", f"O{idx} P.Dcy", f"{idx}PD", 0, 127, 64, f"{expr}.pDecay")
    P_int(f"{pfx}ps", f"O{idx} P.Sus", f"{idx}PS", 0, 127, 0, f"{expr}.pSustain")
    P_int(f"{pfx}pr", f"O{idx} P.Rel", f"{idx}PR", 0, 127, 64, f"{expr}.pRelease")
    # VariPhrase acoustic sample design params (virtual where float/scaled)
    P_enum(f"{pfx}enc", f"O{idx} Encode", f"{idx}Enc", ENC_TYPES, 1, None)
    P_int(f"{pfx}edep", f"O{idx} EncDpt", f"{idx}Dep", 0, 127, 64, None)
    P_int(f"{pfx}root", f"O{idx} Root", f"{idx}Key", 0, 127, 60, f"{expr}.rootKey")
    P_enum(f"{pfx}play", f"O{idx} Play", f"{idx}Ply", PLAY_MODES, 0, f"{expr}.playbackMode")
    P_int(f"{pfx}strt", f"O{idx} Start%", f"{idx}Str", 0, 1000, 0, None)
    P_enum(f"{pfx}lmod", f"O{idx} LpMode", f"{idx}LMd", LOOP_MODES, 1, f"{expr}.loopMode")
    P_int(f"{pfx}lst", f"O{idx} LpSt%", f"{idx}LSt", 0, 1000, 0, None)
    P_int(f"{pfx}len", f"O{idx} LpEn%", f"{idx}LEn", 0, 1000, 1000, None)
    P_enum(f"{pfx}bkeep", f"O{idx} BtKeep", f"{idx}BKP", OFF_ON, 1, f"{expr}.beatKeep")
    P_enum(f"{pfx}trim", f"O{idx} AutoTrim", f"{idx}Trm", OFF_ON, 1, None)
    P_enum(f"{pfx}norm", f"O{idx} Normaliz", f"{idx}Nrm", OFF_ON, 1, None)
    # OSC LFO (unambiguous O1/O2 short labels!)
    P_enum(f"{pfx}lw", f"O{idx} LFO W", f"{idx}LW", LFO_WAVES, 0, f"{expr}.lfoWave")
    P_int(f"{pfx}lr", f"O{idx} LFO R", f"{idx}LR", 0, 127, 64, f"{expr}.lfoRate")
    P_int(f"{pfx}ld", f"O{idx} LFO Dly", f"{idx}LD", 0, 127, 0, f"{expr}.lfoDelay")
    P_int(f"{pfx}lp", f"O{idx} L->Pt", f"{idx}LP", -63, 63, 0, f"{expr}.lfoPitchDepth")
    P_int(f"{pfx}lt", f"O{idx} L->Tm", f"{idx}LT", -63, 63, 0, f"{expr}.lfoTimeDepth")
    P_int(f"{pfx}lf", f"O{idx} L->Fm", f"{idx}LF", -63, 63, 0, f"{expr}.lfoFormantDepth")
    P_int(f"{pfx}ll", f"O{idx} L->Lv", f"{idx}LL", -63, 63, 0, f"{expr}.oscLevelLfoDepth")

# ── MOD & Structure ──────────────────────────────────────────────────────────
P_enum("struct", "Structure", "Strct", STRUCT_TYPES, 0, "c.structure")
P_enum("mod_on", "MOD Sw", "MSw", OFF_ON, 0, "c.mod.on")
P_enum("mod_type", "MOD Type", "MTp", MOD_TYPES, 0, "c.mod.type")
P_int("mod_lvl", "MOD Level", "MLvl", 0, 127, 127, "c.mod.origLevel")
P_int("mod_atk", "MOD Atk", "MAtk", 0, 127, 0, "c.mod.attack")
P_int("mod_rel", "MOD Rel", "MRel", 0, 127, 0, "c.mod.release")

# ── COSM 1 & COSM 2 ──────────────────────────────────────────────────────────
for idx in (0, 1):
    n = idx + 1
    pfx = f"c{n}_"
    expr = f"c.cosm[{idx}]"
    P_enum(f"{pfx}on", f"COSM{n} Sw", f"C{n}Sw", OFF_ON, 0, f"{expr}.on")
    P_enum(f"{pfx}type", f"COSM{n} Type", f"C{n}Tp", COSM_TYPES, 0, f"{expr}.type")
    P_enum(f"{pfx}flt", f"C{n} Filter", "Flt", FILTER_TYPES, 5, f"{expr}.filter")
    P_int(f"{pfx}cut", f"C{n} Cutoff", "Cut", 0, 127, 127, f"{expr}.cutoff")
    P_int(f"{pfx}res", f"C{n} Reso", "Res", 0, 127, 0, f"{expr}.reso")
    P_int(f"{pfx}kf", f"C{n} KF", "KF", -200, 200, 0, f"{expr}.kf")
    P_int(f"{pfx}ce", f"C{n} CutEnv", f"C{n}CE", -63, 63, 0, f"{expr}.cutoffEnv")
    P_int(f"{pfx}cl", f"C{n} CutLFO", f"C{n}CL", -63, 63, 0, f"{expr}.cutoffLfo")
    P_int(f"{pfx}re", f"C{n} ResEnv", f"C{n}RE", -63, 63, 0, f"{expr}.resoEnv")
    P_int(f"{pfx}rl", f"C{n} ResLFO", f"C{n}RL", -63, 63, 0, f"{expr}.resoLfo")
    P_int(f"{pfx}drv", f"C{n} Drive", "Drv", 0, 127, 127, f"{expr}.odDrive")
    P_int(f"{pfx}tone", f"C{n} Tone", "Tone", 0, 127, 127, f"{expr}.odTone")
    P_int(f"{pfx}lbit", f"C{n} BitDn", "Bit", 0, 15, 10, f"{expr}.lofiBit")
    P_int(f"{pfx}lrat", f"C{n} RateDn", "Rate", 0, 5, 4, f"{expr}.lofiRate")
    P_int(f"{pfx}ea", f"C{n} EnvA", f"C{n}A", 0, 127, 0, f"{expr}.envA.attack")
    P_int(f"{pfx}ed", f"C{n} EnvD", f"C{n}D", 0, 127, 0, f"{expr}.envA.decay")
    P_int(f"{pfx}es", f"C{n} EnvS", f"C{n}S", 0, 127, 127, f"{expr}.envA.sustain")
    P_int(f"{pfx}er", f"C{n} EnvR", f"C{n}R", 0, 127, 127, f"{expr}.envA.release")
    P_enum(f"{pfx}lw", f"C{n} LFO W", f"C{n}LW", LFO_WAVES, 1, f"{expr}.lfoWave")
    P_int(f"{pfx}lr", f"C{n} LFO R", f"C{n}LR", 0, 127, 98, f"{expr}.lfoRate")

# ── TVA, Envelope, LFO 5, Voice & Tuning ─────────────────────────────────────
P_enum("tva_on", "TVA Sw", "TSw", OFF_ON, 0, "c.tvaOn")
P_int("atk", "Amp Attack", "Atk", 0, 127, 0, "c.attack")
P_int("dcy", "Amp Decay", "Dcy", 0, 127, 0, "c.decay")
P_int("sus", "Amp Sustain", "Sus", 0, 127, 127, "c.sustain")
P_int("rel", "Amp Release", "Rel", 0, 127, 16, "c.release")
P_int("vol", "TVA Level", "Vol", 0, 127, 127, "c.tvaLevel")
P_int("pan", "TVA Pan", "Pan", 0, 127, 64, "c.tvaPan")
P_int("tlfo", "TVA LFO D", "TLfo", -63, 63, 0, "c.tvaLevelLfo")
P_enum("l5_w", "LFO5 Wave", "L5W", LFO_WAVES, 1, "c.tvaLfoWave")
P_int("l5_r", "LFO5 Rate", "L5R", 0, 127, 98, "c.tvaLfoRate")
P_enum("mono", "Mono/Poly", "Mono", ["POLY", "MONO"], 0, "c.mono")
P_enum("leg", "Legato", "Leg", OFF_ON, 1, "c.legato")
P_int("oct", "Octave", "Oct", -3, 3, 0, "c.octave")
P_enum("prta_on", "Porta Sw", "Prta", OFF_ON, 0, "c.portamento")
P_int("prta_t", "Porta Time", "PTm", 0, 127, 20, "c.portaTime")
P_int("bend_u", "Bend Up", "BndU", 0, 48, 2, "c.bendUp")
P_int("bend_d", "Bend Down", "BndD", 0, 48, 2, "c.bendDown")
P_int("p_crs", "Patch Crs", "PCrs", -48, 48, 0, "c.patchCoarse")
P_int("p_fin", "Patch Fine", "PFin", -50, 50, 0, "c.patchFine")
P_int("tempo", "Tempo x10", "BPM", 200, 2500, 1200, "c.patchTempo")

# ── FX, Time Trip, Arp, MSM ──────────────────────────────────────────────────
P_enum("fx_en", "ESP4 FX", "FX", OFF_ON, 1, None)
P_int("mfx", "MFX Send", "MFX", 0, 127, 127, "c.mfxSend")
P_int("cho", "Chorus Send", "Cho", 0, 127, 0, "c.chorusSend")
P_int("rev", "Reverb Send", "Rev", 0, 127, 0, "c.reverbSend")
P_int("trip_x", "TimeTrip X", "TTX", 0, 127, 0, None)
P_int("trip_y", "TimeTrip Y", "TTY", 0, 127, 0, None)
P_int("trip_k", "Trip Knob", "TTK", 0, 127, 0, None)
P_enum("arp_on", "Arp Sw", "Arp", OFF_ON, 0, "c.arp.on")
P_enum("arp_hold", "Arp Hold", "Hold", OFF_ON, 0, "c.arp.hold")
P_enum("arp_mt", "Arp Motif", "Motf", ARP_MOTIFS, 0, "c.arp.motif")
P_enum("arp_g", "Arp Grid", "Grid", ARP_GRIDS, 3, "c.arp.grid")
P_int("arp_o", "Arp Oct", "AOct", -3, 3, 0, "c.arp.octave")
P_int("arp_dur", "Arp Dur", "Dur", 0, 100, 100, "c.arp.duration")
P_int("arp_shf", "Arp Shuf", "Shuf", 0, 100, 50, "c.arp.shuffleRate")
P_int("arp_end", "Arp End", "End", 0, 31, 31, "c.arp.endPoint")
P_enum("msm_on", "MSM Sw", "MSM", OFF_ON, 0, "c.msm.master")
P_enum("msm_syn", "MSM Sync", "MSyn", MSM_SYNCS, 1, "c.msm.keySync")

# ── Field overrides (matches actual XtModParams / XtArpSettings / XtMsmSettings) ─
FIELD_OVERRIDES = {
    "c.mod.origLevel": "c.mod.level",
}

def cpp_field(f):
    return FIELD_OVERRIDES.get(f, f)

# ── Build OLED ui_hierarchy (follows Schwung docs/MODULES.md strictly!) ─────
# Every viz group is placed contiguously on a single 4-knob row (indices 0..3 or 4..7)!
UI_HIERARCHY = {
    "modes": ["main"],
    "levels": {
        "root": {
            "name": "V-Synth XT",
            "list_param": "preset",
            "count_param": "preset_count",
            "name_param": "preset_name",
            "params": [
                {"level": "vp", "label": "VariPhrase"},
                {"level": "samples", "label": "Samples / Wave"},
                {"level": "osc1", "label": "OSC 1"},
                {"level": "osc2", "label": "OSC 2"},
                {"level": "mod", "label": "MOD & Struct"},
                {"level": "cosm1", "label": "COSM 1"},
                {"level": "cosm2", "label": "COSM 2"},
                {"level": "env", "label": "Envelopes"},
                {"level": "lfo", "label": "LFOs 1-5"},
                {"level": "voice", "label": "Voice & Tune"},
                {"level": "fx", "label": "FX & Trip"},
                {"level": "arp", "label": "Arp & MSM"},
            ],
            "knobs": ["osc1_time", "osc1_form", "osc1_pitch", "osc1_energy", "c1_cut", "c1_res", "atk", "rel"],
        },
        "samples": {
            "name": "Samples / Wave",
            "params": [
                {"level": "samp1", "label": "OSC 1 Sample"},
                {"level": "samp2", "label": "OSC 2 Sample"},
            ],
            "knobs": ["osc1_sample", "osc1_enc", "osc1_edep", "osc1_root", "osc2_sample", "osc2_enc", "osc2_edep", "osc2_root"],
        },
        "samp1": {
            "name": "OSC 1 Sample",
            "knobs": ["osc1_sample", "osc1_enc", "osc1_edep", "osc1_root", "osc1_play", "osc1_strt", "osc1_lmod", "osc1_loop"],
            "params": [
                {"key": "osc1_sample"}, {"key": "osc1_enc"}, {"key": "osc1_edep"}, {"key": "osc1_root"},
                {"key": "osc1_play"}, {"key": "osc1_strt"}, {"key": "osc1_lmod"}, {"key": "osc1_loop"},
                {"key": "osc1_lst"}, {"key": "osc1_len"}, {"key": "osc1_trim"}, {"key": "osc1_norm"},
                {"key": "osc1_bkeep"}, {"key": "osc1_vari"},
            ],
        },
        "samp2": {
            "name": "OSC 2 Sample",
            "knobs": ["osc2_sample", "osc2_enc", "osc2_edep", "osc2_root", "osc2_play", "osc2_strt", "osc2_lmod", "osc2_loop"],
            "params": [
                {"key": "osc2_sample"}, {"key": "osc2_enc"}, {"key": "osc2_edep"}, {"key": "osc2_root"},
                {"key": "osc2_play"}, {"key": "osc2_strt"}, {"key": "osc2_lmod"}, {"key": "osc2_loop"},
                {"key": "osc2_lst"}, {"key": "osc2_len"}, {"key": "osc2_trim"}, {"key": "osc2_norm"},
                {"key": "osc2_bkeep"}, {"key": "osc2_vari"},
            ],
        },
        "vp": {
            "name": "VariPhrase",
            "knobs": ["osc1_time", "osc1_form", "osc1_pitch", "osc1_energy", "osc1_toff", "osc1_vari", "osc1_robot", "osc1_sync"],
            "params": [
                {"key": "osc1_time"}, {"key": "osc1_form"}, {"key": "osc1_pitch"}, {"key": "osc1_energy"},
                {"key": "osc1_toff"}, {"key": "osc1_vari"}, {"key": "osc1_robot"}, {"key": "osc1_sync"},
            ],
        },
        "osc1": {
            "name": "OSC 1",
            "knobs": ["osc1_on", "osc1_type", "osc1_wave", "osc1_lvl", "osc1_coarse", "osc1_fine", "osc1_gain", "osc1_loop"],
            "params": [
                {"key": "osc1_on"}, {"key": "osc1_type"}, {"key": "osc1_wave"}, {"key": "osc1_lvl"},
                {"key": "osc1_coarse"}, {"key": "osc1_fine"}, {"key": "osc1_gain"}, {"key": "osc1_loop"},
                {"key": "osc1_pitch"}, {"key": "osc1_time"}, {"key": "osc1_toff"}, {"key": "osc1_form"},
                {"key": "osc1_energy"}, {"key": "osc1_vari"}, {"key": "osc1_robot"}, {"key": "osc1_sync"},
                {"key": "osc1_imp"}, {"key": "osc1_pw"}, {"key": "osc1_fat"}, {"key": "osc1_det"},
                {"key": "osc1_subo"}, {"key": "osc1_subl"},
            ],
        },
        "osc2": {
            "name": "OSC 2",
            "knobs": ["osc2_on", "osc2_type", "osc2_wave", "osc2_lvl", "osc2_coarse", "osc2_fine", "osc2_gain", "osc2_loop"],
            "params": [
                {"key": "osc2_on"}, {"key": "osc2_type"}, {"key": "osc2_wave"}, {"key": "osc2_lvl"},
                {"key": "osc2_coarse"}, {"key": "osc2_fine"}, {"key": "osc2_gain"}, {"key": "osc2_loop"},
                {"key": "osc2_pitch"}, {"key": "osc2_time"}, {"key": "osc2_toff"}, {"key": "osc2_form"},
                {"key": "osc2_energy"}, {"key": "osc2_vari"}, {"key": "osc2_robot"}, {"key": "osc2_sync"},
                {"key": "osc2_imp"}, {"key": "osc2_pw"}, {"key": "osc2_fat"}, {"key": "osc2_det"},
                {"key": "osc2_subo"}, {"key": "osc2_subl"},
            ],
        },
        "mod": {
            "name": "MOD & Struct",
            "knobs": ["struct", "mod_on", "mod_type", "mod_lvl", "mod_atk", "mod_rel"],
            "params": [
                {"key": "struct"}, {"key": "mod_on"}, {"key": "mod_type"}, {"key": "mod_lvl"},
                {"key": "mod_atk"}, {"key": "mod_rel"},
            ],
        },
        "cosm1": {
            "name": "COSM 1",
            "knobs": ["c1_on", "c1_type", "c1_drv", "c1_tone", "c1_flt", "c1_cut", "c1_res", "c1_kf"],
            "params": [
                {"key": "c1_on"}, {"key": "c1_type"}, {"key": "c1_drv"}, {"key": "c1_tone"},
                {"key": "c1_flt"}, {"key": "c1_cut"}, {"key": "c1_res"}, {"key": "c1_kf"},
                {"key": "c1_ea"}, {"key": "c1_ed"}, {"key": "c1_es"}, {"key": "c1_er"},
                {"key": "c1_ce"}, {"key": "c1_cl"}, {"key": "c1_re"}, {"key": "c1_rl"},
                {"key": "c1_lbit"}, {"key": "c1_lrat"}, {"key": "c1_lw"}, {"key": "c1_lr"},
            ],
        },
        "cosm2": {
            "name": "COSM 2",
            "knobs": ["c2_on", "c2_type", "c2_drv", "c2_tone", "c2_flt", "c2_cut", "c2_res", "c2_kf"],
            "params": [
                {"key": "c2_on"}, {"key": "c2_type"}, {"key": "c2_drv"}, {"key": "c2_tone"},
                {"key": "c2_flt"}, {"key": "c2_cut"}, {"key": "c2_res"}, {"key": "c2_kf"},
                {"key": "c2_ea"}, {"key": "c2_ed"}, {"key": "c2_es"}, {"key": "c2_er"},
                {"key": "c2_ce"}, {"key": "c2_cl"}, {"key": "c2_re"}, {"key": "c2_rl"},
                {"key": "c2_lbit"}, {"key": "c2_lrat"}, {"key": "c2_lw"}, {"key": "c2_lr"},
            ],
        },
        "env": {
            "name": "Envelopes",
            "params": [
                {"level": "env_tva", "label": "TVA & Amp Env"},
                {"level": "env_o1", "label": "OSC 1 Envelopes"},
                {"level": "env_o2", "label": "OSC 2 Envelopes"},
            ],
            "knobs": ["atk", "dcy", "sus", "rel", "tva_on", "vol", "pan", "tlfo"],
        },
        "env_tva": {
            "name": "TVA & Amp",
            "knobs": ["atk", "dcy", "sus", "rel", "tva_on", "vol", "pan", "tlfo"],
            "params": [
                {"key": "atk"}, {"key": "dcy"}, {"key": "sus"}, {"key": "rel"},
                {"key": "tva_on"}, {"key": "vol"}, {"key": "pan"}, {"key": "tlfo"},
            ],
        },
        "env_o1": {
            "name": "OSC 1 Envs",
            "knobs": ["osc1_oa", "osc1_od", "osc1_os", "osc1_or", "osc1_pa", "osc1_pdc", "osc1_ps", "osc1_pr"],
            "params": [
                {"key": "osc1_oa"}, {"key": "osc1_od"}, {"key": "osc1_os"}, {"key": "osc1_or"},
                {"key": "osc1_pa"}, {"key": "osc1_pdc"}, {"key": "osc1_ps"}, {"key": "osc1_pr"},
                {"key": "osc1_pd"}, {"key": "osc1_td"}, {"key": "osc1_fd"},
            ],
        },
        "env_o2": {
            "name": "OSC 2 Envs",
            "knobs": ["osc2_oa", "osc2_od", "osc2_os", "osc2_or", "osc2_pa", "osc2_pdc", "osc2_ps", "osc2_pr"],
            "params": [
                {"key": "osc2_oa"}, {"key": "osc2_od"}, {"key": "osc2_os"}, {"key": "osc2_or"},
                {"key": "osc2_pa"}, {"key": "osc2_pdc"}, {"key": "osc2_ps"}, {"key": "osc2_pr"},
                {"key": "osc2_pd"}, {"key": "osc2_td"}, {"key": "osc2_fd"},
            ],
        },
        "lfo": {
            "name": "LFOs 1-5",
            "params": [
                {"level": "lfo_o1", "label": "LFO 1 (OSC 1)"},
                {"level": "lfo_o2", "label": "LFO 2 (OSC 2)"},
                {"level": "lfo_ct", "label": "LFO 3-5 COSM/TVA"},
            ],
            "knobs": ["osc1_lw", "osc1_lr", "osc1_lp", "osc1_lt", "osc1_lf", "osc1_ll", "l5_w", "l5_r"],
        },
        "lfo_o1": {
            "name": "LFO 1 · OSC 1",
            "knobs": ["osc1_lw", "osc1_lr", "osc1_ld", "osc1_lp", "osc1_lt", "osc1_lf", "osc1_ll"],
            "params": [
                {"key": "osc1_lw"}, {"key": "osc1_lr"}, {"key": "osc1_ld"}, {"key": "osc1_lp"},
                {"key": "osc1_lt"}, {"key": "osc1_lf"}, {"key": "osc1_ll"},
            ],
        },
        "lfo_o2": {
            "name": "LFO 2 · OSC 2",
            "knobs": ["osc2_lw", "osc2_lr", "osc2_ld", "osc2_lp", "osc2_lt", "osc2_lf", "osc2_ll"],
            "params": [
                {"key": "osc2_lw"}, {"key": "osc2_lr"}, {"key": "osc2_ld"}, {"key": "osc2_lp"},
                {"key": "osc2_lt"}, {"key": "osc2_lf"}, {"key": "osc2_ll"},
            ],
        },
        "lfo_ct": {
            "name": "LFO 3-5 C/T",
            "knobs": ["c1_lw", "c1_lr", "c2_lw", "c2_lr", "l5_w", "l5_r"],
            "params": [
                {"key": "c1_lw"}, {"key": "c1_lr"}, {"key": "c2_lw"}, {"key": "c2_lr"},
                {"key": "l5_w"}, {"key": "l5_r"},
            ],
        },
        "voice": {
            "name": "Voice & Tune",
            "knobs": ["mono", "leg", "oct", "prta_on", "prta_t", "bend_u", "bend_d", "tempo"],
            "params": [
                {"key": "mono"}, {"key": "leg"}, {"key": "oct"},
                {"key": "prta_on"}, {"key": "prta_t"},
                {"key": "bend_u"}, {"key": "bend_d"},
                {"key": "p_crs"}, {"key": "p_fin"}, {"key": "tempo"},
            ],
        },
        "fx": {
            "name": "FX & Trip",
            "knobs": ["fx_en", "mfx", "cho", "rev", "trip_x", "trip_y", "trip_k", "vol"],
            "params": [
                {"key": "fx_en"}, {"key": "mfx"}, {"key": "cho"}, {"key": "rev"},
                {"key": "trip_x"}, {"key": "trip_y"}, {"key": "trip_k"}, {"key": "vol"},
            ],
        },
        "arp": {
            "name": "Arp & MSM",
            "knobs": ["arp_on", "arp_hold", "arp_mt", "arp_g", "arp_o", "arp_dur", "msm_on", "msm_syn"],
            "params": [
                {"key": "arp_on"}, {"key": "arp_hold"}, {"key": "arp_mt"}, {"key": "arp_g"},
                {"key": "arp_o"}, {"key": "arp_dur"}, {"key": "arp_shf"}, {"key": "arp_end"},
                {"key": "msm_on"}, {"key": "msm_syn"}, {"key": "tempo"},
            ],
        },
    },
}

# ── Emit vxt_params.h ────────────────────────────────────────────────────────
def c_escape(s):
    return s.replace("\\", "\\\\").replace('"', '\\"')

enum_lines = [f"    P_{p[0].upper()}," for p in PARAMS]
meta_lines = []
apply_lines = []
extract_lines = []

for i, (key, name, short, ptype, lo, hi, default, opts, field) in enumerate(PARAMS):
    meta_lines.append(f'    {{ "{key}", {lo}, {hi}, {default} }},')
    if field is not None:
        cf = cpp_field(field)
        if ptype == "enum" and opts == OFF_ON or cf in ("c.mono", "c.legato"):
            apply_lines.append(f"    {cf} = (v[P_{key.upper()}] != 0);")
            extract_lines.append(f"    v[P_{key.upper()}] = {cf} ? 1 : 0;")
        else:
            apply_lines.append(f"    {cf} = v[P_{key.upper()}];")
            extract_lines.append(f"    v[P_{key.upper()}] = (int32_t){cf};")

hier_json = json.dumps(UI_HIERARCHY, separators=(",", ":"))
assert len(hier_json.encode("utf-8")) < 60000, f"ui_hierarchy too big: {len(hier_json)}"

header = f"""#pragma once
// AUTO-GENERATED by gen_params.py — do not edit by hand!
// Single source of truth for V-Synth XT DSP, OLED ui_hierarchy, module.json, and web_ui.html.
#include "XtSynth.h"
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>

enum VxtParam : int {{
{chr(10).join(enum_lines)}
    P_COUNT
}};

struct VxtParamMeta {{
    const char* key;
    int32_t minVal;
    int32_t maxVal;
    int32_t defVal;
}};

inline constexpr VxtParamMeta kVxtParams[P_COUNT] = {{
{chr(10).join(meta_lines)}
}};

inline int vxtParamIndex(const char* key) {{
    for (int i = 0; i < P_COUNT; ++i)
        if (std::strcmp(key, kVxtParams[i].key) == 0) return i;
    return -1;
}}

inline void vxtApplyParams(const int32_t v[P_COUNT], XtControls& c) {{
{chr(10).join(apply_lines)}
}}

inline void vxtExtractParams(const XtControls& c, int32_t v[P_COUNT]) {{
{chr(10).join(extract_lines)}
}}

inline constexpr const char* kVxtUiHierarchyJson =
    "{c_escape(hier_json)}";
"""
(OUT_DIR / "vxt_params.h").write_text(header, encoding="utf-8")

# ── Native Schwung OLED viz declarations + 16 browser extra_keys ─────────────
VIZ_MAP = {
    # Envelopes (contiguous 4-knob rows in `env`, `cosm1`, `cosm2`)
    "atk": {"group": "tva_env", "role": "attack"}, "dcy": {"group": "tva_env", "role": "decay"},
    "sus": {"group": "tva_env", "role": "sustain"}, "rel": {"group": "tva_env", "role": "release"},
    "osc1_oa": {"group": "osc1_aenv", "role": "attack"}, "osc1_od": {"group": "osc1_aenv", "role": "decay"},
    "osc1_os": {"group": "osc1_aenv", "role": "sustain"}, "osc1_or": {"group": "osc1_aenv", "role": "release"},
    "osc1_pa": {"group": "osc1_penv", "role": "attack"}, "osc1_pdc": {"group": "osc1_penv", "role": "decay"},
    "osc1_ps": {"group": "osc1_penv", "role": "sustain"}, "osc1_pr": {"group": "osc1_penv", "role": "release"},
    "osc2_oa": {"group": "osc2_aenv", "role": "attack"}, "osc2_od": {"group": "osc2_aenv", "role": "decay"},
    "osc2_os": {"group": "osc2_aenv", "role": "sustain"}, "osc2_or": {"group": "osc2_aenv", "role": "release"},
    "osc2_pa": {"group": "osc2_penv", "role": "attack"}, "osc2_pdc": {"group": "osc2_penv", "role": "decay"},
    "osc2_ps": {"group": "osc2_penv", "role": "sustain"}, "osc2_pr": {"group": "osc2_penv", "role": "release"},
    "c1_ea": {"group": "c1_env", "role": "attack"}, "c1_ed": {"group": "c1_env", "role": "decay"},
    "c1_es": {"group": "c1_env", "role": "sustain"}, "c1_er": {"group": "c1_env", "role": "release"},
    "c2_ea": {"group": "c2_env", "role": "attack"}, "c2_ed": {"group": "c2_env", "role": "decay"},
    "c2_es": {"group": "c2_env", "role": "sustain"}, "c2_er": {"group": "c2_env", "role": "release"},
    # Filters (contiguous 3-knob groups on row 2 of `cosm1`, `cosm2`)
    "c1_flt": {"group": "c1_flt", "role": "mode"}, "c1_cut": {"group": "c1_flt", "role": "cutoff"}, "c1_res": {"group": "c1_flt", "role": "resonance"},
    "c2_flt": {"group": "c2_flt", "role": "mode"}, "c2_cut": {"group": "c2_flt", "role": "cutoff"}, "c2_res": {"group": "c2_flt", "role": "resonance"},
    # Faders / switches + 16 extra_keys pumped to web_ui.html (4 per declaration, 16 max per component)
    "vol": {"kind": "fader"},
    "mfx": {"kind": "fader", "extra_keys": ["loading", "status", "cpu_pct", "underruns"]},
    "cho": {"kind": "fader", "extra_keys": ["cache_hits", "preset_count", "preset_name", "bank_name"]},
    "rev": {"kind": "fader", "extra_keys": ["preset_names_0", "preset_names_1", "preset_names_2", "preset_names_3"]},
    "fx_en": {"kind": "switch", "extra_keys": ["preset_names_4", "preset_names_5", "preset_names_6", "preset_names_7"]},
}

# ── Emit module.json (chain_params < 64 KB) ──────────────────────────────────
chain_params = [
    {"key": "preset", "name": "Preset", "short_name": "Patch", "type": "int", "min": 0, "max": 511, "default": 0},
    {
        "key": "osc1_sample", "name": "OSC1 Sample", "short_name": "O1File", "type": "filepath",
        "root": "/data/UserData/UserLibrary", "filter": ".wav", "default": "",
        "viz": {"kind": "sample"},
    },
    {
        "key": "osc2_sample", "name": "OSC2 Sample", "short_name": "O2File", "type": "filepath",
        "root": "/data/UserData/UserLibrary", "filter": ".wav", "default": "",
        "viz": {"kind": "sample"},
    },
]
for key, name, short, ptype, lo, hi, default, opts, _ in PARAMS:
    item = {"key": key, "name": name, "short_name": short, "type": ptype, "default": default}
    if ptype == "enum":
        item["options"] = opts
    else:
        item["min"] = lo
        item["max"] = hi
    if key in VIZ_MAP:
        item["viz"] = VIZ_MAP[key]
    chain_params.append(item)

module_json = {
    "id": "vxt",
    "name": "V-Synth XT",
    "abbrev": "VXT",
    "version": "0.4.1",
    "description": "Roland V-Synth XT emulator (vsynth-emu + Gearmulator ESP ARM64 JIT) — 3-core forked engine, 512 factory patches, VariPhrase user WAV/AIFF/VPW sampler, full OLED & Web UI",
    "author": "biggator6/vsynth-emu, dsp56300/gearmulator (Move port: VXT Move)",
    "license": "GPL-3.0",
    "ui": "ui.js",
    "dsp": "dsp.so",
    "api_version": 2,
    "assets": [
        {
            "path": "roms",
            "label": "V-Synth XT Firmware",
            "extensions": [".bin"],
            "description": "Unpacked files from Roland V-Synth XT System Update v2.02 (VSYNTHXTv202.zip).",
            "files": [
                {"filename": "V-SynthXT.rom.2.bin", "label": "V-Synth XT OS image (rom.2)", "size": 8750477, "required": True},
                {"filename": "V-SynthXTDiskImage.bin.0.bin", "label": "Factory Disk Image (512 patches + waves)", "size": 65536000, "required": False},
            ],
        },
        {
            "path": "banks",
            "label": "User Patches",
            "extensions": [".p00"],
            "description": "Optional user V-Synth XT .p00 patch files.",
            "optional": True,
        },
        {
            "path": "samples",
            "label": "User Samples (VariPhrase)",
            "extensions": [".wav", ".aif", ".aiff", ".vpw"],
            "description": "User WAV/AIFF/VPW samples (also scans /data/UserData/UserLibrary/Samples and Recordings).",
            "optional": True,
        },
    ],
    "capabilities": {
        "audio_out": True,
        "audio_in": False,
        "midi_in": True,
        "midi_out": False,
        "aftertouch": True,
        "default_forward_channel": 1,
        "chainable": True,
        "component_type": "sound_generator",
        "forks_processes": True,
    },
    "chain_params": chain_params,
}

mod_text = json.dumps(module_json, indent=2)
cp_bytes = len(json.dumps(chain_params, separators=(",", ":")).encode("utf-8"))
assert cp_bytes < 60000, f"chain_params too big: {cp_bytes}"
(OUT_DIR / "module.json").write_text(mod_text + "\n", encoding="utf-8")

print(f"Generated {len(PARAMS)} params (+ preset = {len(chain_params)} chain_params)")
print(f"  ui_hierarchy JSON: {len(hier_json)} bytes (limit 65536)")
print(f"  chain_params JSON: {cp_bytes} bytes (limit 65536)")
