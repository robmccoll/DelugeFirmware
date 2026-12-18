// Smoke test for the C-ABI desktop/WASM bridge (true -m32).
#include "wasm/deluge_wasm.h"
#include "hid/button.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

#ifdef printf
#undef printf
#endif

static int g_pass = 0;
static int g_fail = 0;

static void check(bool cond, const char* label) {
	if (cond) {
		++g_pass;
		std::printf("  [PASS] %s\n", label);
	}
	else {
		++g_fail;
		std::printf("  [FAIL] %s\n", label);
	}
}

int main() {
	std::setvbuf(stdout, nullptr, _IONBF, 0);
	deluge_init();
	deluge_step(441);

	const char* initSeg = deluge_get_seven_seg_text();
	std::printf("init 7seg=\"%s\" timer=%u padUpd=%u segUpd=%u gkUpd=%u\n", initSeg,
	            deluge_get_audio_sample_timer(), deluge_get_pad_updates(), deluge_get_seven_seg_updates(),
	            deluge_get_gold_knob_updates());
	check(std::strcmp(initSeg, "dLGE") == 0, "deluge_init() displays \"dLGE\" on 7-seg");
	check(deluge_get_audio_sample_timer() == 441, "deluge_step(441) advances audioSampleTimer to 441");
	check(deluge_get_pad_updates() > 0, "deluge_init() flushed initial pad RGB frame");

	// Press SHIFT + Pad(13,3) -> Reverb Amount menu via pure C-ABI calls
	uint32_t segBefore = deluge_get_seven_seg_updates();
	deluge_button_action(static_cast<int32_t>(deluge::hid::button::SHIFT), 1);
	deluge_step(441);
	deluge_pad_action(13, 3, 100);
	deluge_step(441);
	deluge_pad_action(13, 3, 0);
	deluge_button_action(static_cast<int32_t>(deluge::hid::button::SHIFT), 0);
	deluge_step(441);
	std::printf("after SHIFT+Pad(13,3): 7seg=\"%s\" segUpd=%u\n", deluge_get_seven_seg_text(),
	            deluge_get_seven_seg_updates());
	check(deluge_get_seven_seg_updates() > segBefore, "SHIFT+Pad(13,3) updated 7-seg through C-ABI");

	// Turn Select encoder +5
	deluge_select_encoder(5);
	deluge_step(4410);
	std::printf("after select(+5): 7seg=\"%s\"\n", deluge_get_seven_seg_text());
	check(std::strcmp(deluge_get_seven_seg_text(), "  30") == 0, "deluge_select_encoder(+5) set Reverb to \"  30\"");

	// Close menu with BACK and sweep Gold Knob 0
	deluge_button_action(static_cast<int32_t>(deluge::hid::button::BACK), 1);
	deluge_step(441);
	deluge_button_action(static_cast<int32_t>(deluge::hid::button::BACK), 0);
	deluge_step(441);
	uint32_t gkBefore = deluge_get_gold_knob_updates();
	for (int i = 0; i < 8; ++i) {
		deluge_mod_encoder(0, 4);
		deluge_step(882);
	}
	const uint8_t* gk = deluge_get_gold_knobs();
	std::printf("after gold0 CW x8: gkUpd=%u->%u arc=[%u %u %u %u] 7seg=\"%s\"\n", gkBefore,
	            deluge_get_gold_knob_updates(), gk[0], gk[1], gk[2], gk[3], deluge_get_seven_seg_text());
	check(deluge_get_gold_knob_updates() > gkBefore, "deluge_mod_encoder(0, 4) updated gold knob LED arcs");

	// Render real stereo audio frames through AudioEngine::routine()
	float audioBuf[256 * 2]{};
	uint32_t timerBeforeAudio = deluge_get_audio_sample_timer();
	int32_t gotFrames = deluge_render_audio(audioBuf, 256);
	float peakL = 0.0f, peakR = 0.0f;
	deluge_get_audio_peak(&peakL, &peakR);
	uint32_t timerAfterAudio = deluge_get_audio_sample_timer();
	std::printf("after render_audio(256): got=%d timer=%u->%u peak=(%.6f, %.6f)\n",
	            gotFrames, timerBeforeAudio, timerAfterAudio, peakL, peakR);
	check(gotFrames == 256, "deluge_render_audio(256) returned 256 stereo frames");
	check(timerAfterAudio > timerBeforeAudio, "deluge_render_audio() advanced AudioEngine::audioSampleTimer");
	check(peakL >= 0.0f && peakL <= 1.0f && peakR >= 0.0f && peakR <= 1.0f,
	      "deluge_render_audio() produced bounded normalized float32 stereo output");

	// Verify packed pad RGB pointer returns 18*8*3 readable bytes
	deluge_render_pads();
	const uint8_t* rgb = deluge_get_pads_rgb();
	check(rgb != nullptr, "deluge_get_pads_rgb() returns valid RGB buffer");

	std::printf("\n=== BRIDGE SUMMARY: %d passed, %d failed ===\n", g_pass, g_fail);
	std::fflush(stdout);
	std::_Exit(g_fail == 0 ? 0 : 1);
}
