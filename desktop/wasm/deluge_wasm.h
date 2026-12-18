// C-ABI bridge for running the real Deluge firmware UI/HID/matrix/engine stack
// on desktop hosts (-m32 / native) and WebAssembly (Emscripten wasm32).
#pragma once

#include <stdint.h>

#ifdef __EMSCRIPTEN__
#include <emscripten/emscripten.h>
#define DELUGE_WASM_EXPORT EMSCRIPTEN_KEEPALIVE
#else
#define DELUGE_WASM_EXPORT
#endif

#ifdef __cplusplus
extern "C" {
#endif

enum {
	DELUGE_TOTAL_COLS = 18, // 16 main pads + 2 sidebar columns
	DELUGE_TOTAL_ROWS = 8,
	DELUGE_SEVEN_SEG_LEN = 4,
	DELUGE_NUM_GOLD_KNOBS = 2,
	DELUGE_GOLD_KNOB_LEDS = 4,
	DELUGE_PADS_RGB_BYTES = DELUGE_TOTAL_COLS * DELUGE_TOTAL_ROWS * 3,
};

// Initialize the real firmware UI, song, default SoundInstrument/InstrumentClip,
// Bus FX bank, PadLEDs, and root view (instrumentClipView).
DELUGE_WASM_EXPORT void deluge_init(void);

// Advance firmware clocks and UI timers by `samples` audio samples (44.1 kHz).
DELUGE_WASM_EXPORT void deluge_step(int32_t samples);

// Hardware input entry points.
DELUGE_WASM_EXPORT void deluge_pad_action(int32_t x, int32_t y, int32_t velocity);
DELUGE_WASM_EXPORT void deluge_button_action(int32_t button_id, int32_t on);
DELUGE_WASM_EXPORT void deluge_select_encoder(int32_t delta);
// Rotate a detented black encoder (0=scrollX, 1=scrollY, 2=tempo, 3=select).
DELUGE_WASM_EXPORT void deluge_encoder(int32_t which, int32_t delta);
DELUGE_WASM_EXPORT void deluge_mod_encoder(int32_t index, int32_t edges);

// Trigger an immediate pad RGB flush into VirtualPICState.
DELUGE_WASM_EXPORT void deluge_render_pads(void);

// Mount a POSIX / Emscripten MEMFS directory as the Deluge SD card root (e.g. "/sd").
// Returns 0 on success, non-zero FRESULT error code on failure.
DELUGE_WASM_EXPORT int32_t deluge_mount_sd(const char* root_path);
// Returns 1 if `path` exists inside the mounted SD root, 0 otherwise.
DELUGE_WASM_EXPORT int32_t deluge_sd_exists(const char* path);

// Render `frames` interleaved stereo float32 samples (L, R, L, R...) through AudioEngine::routine().
// Returns number of frames rendered (always `frames` when initialized).
DELUGE_WASM_EXPORT int32_t deluge_render_audio(float* out_interleaved_lr, int32_t frames);
DELUGE_WASM_EXPORT void deluge_get_audio_peak(float* out_l, float* out_r);

// Trigger notes directly on the active SoundInstrument (MIDI note 0..127, velocity 1..127).
DELUGE_WASM_EXPORT void deluge_note_on(int32_t note, int32_t velocity);
DELUGE_WASM_EXPORT void deluge_note_off(int32_t note);

// State snapshot getters (pointers remain valid across calls, zero heap allocs).
// RGB buffer layout: [y * DELUGE_TOTAL_COLS + x] * 3 => (r, g, b).
DELUGE_WASM_EXPORT const uint8_t* deluge_get_pads_rgb(void);
DELUGE_WASM_EXPORT const uint8_t* deluge_get_seven_seg_bytes(void);
DELUGE_WASM_EXPORT const char* deluge_get_seven_seg_text(void);
DELUGE_WASM_EXPORT const uint8_t* deluge_get_gold_knobs(void);
DELUGE_WASM_EXPORT int32_t deluge_get_led_state(int32_t led_index);
DELUGE_WASM_EXPORT int32_t deluge_get_menu_depth(void);
DELUGE_WASM_EXPORT uint32_t deluge_get_audio_sample_timer(void);
DELUGE_WASM_EXPORT uint32_t deluge_get_pad_updates(void);
DELUGE_WASM_EXPORT uint32_t deluge_get_seven_seg_updates(void);
DELUGE_WASM_EXPORT uint32_t deluge_get_gold_knob_updates(void);
DELUGE_WASM_EXPORT uint32_t deluge_get_led_updates(void);

#ifdef __cplusplus
} // extern "C"
#endif
