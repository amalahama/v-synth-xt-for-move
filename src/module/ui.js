/*
 * V-Synth XT UI for Schwung (Ableton Move)
 * Uses Schwung's official shared sound_generator_ui.mjs (same as Osirus)
 * for native preset/bank browsing, octave transpose, and MIDI routing.
 */
import { createSoundGeneratorUI } from '/data/UserData/schwung/shared/sound_generator_ui.mjs';

const ui = createSoundGeneratorUI({
    moduleName: 'V-Synth XT',
    onPresetChange: () => {
        host_module_set_param('all_notes_off', '1');
    },
    showPolyphony: false,
    showOctave: true,
});

globalThis.init = ui.init;
globalThis.tick = ui.tick;
globalThis.onMidiMessageInternal = ui.onMidiMessageInternal;
globalThis.onMidiMessageExternal = ui.onMidiMessageExternal;
