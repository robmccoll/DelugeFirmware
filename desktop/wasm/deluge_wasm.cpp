// C-ABI implementation wrapping the real Deluge firmware stack for desktop/WASM UIs.
#include "wasm/deluge_wasm.h"

#include "definitions_cxx.hpp"
#include "gui/ui/sound_editor.h"
#include "gui/ui/ui.h"
#include "gui/ui_timer_manager.h"
#include "gui/views/instrument_clip_view.h"
#include "gui/views/view.h"
#include "gui/ui/load/load_song_ui.h"
#include "gui/views/arranger_view.h"
#include "gui/views/audio_clip_view.h"
#include "gui/views/automation_view.h"
#include "gui/views/session_view.h"
#include "hid/button.h"
#include "hid/buttons.h"
#include "hid/display/display.h"
#include "hid/display/seven_segment.h"
#include "hid/encoder_input.h"
#include "hid/encoders.h"
#include "hid/led/indicator_leds.h"
#include "hid/led/pad_leds.h"
#include "hid/matrix/matrix_driver.h"
#include "model/clip/instrument_clip.h"
#include "model/song/song.h"
#include "model/note/note.h"
#include "playback/mode/session.h"
#include "playback/playback_handler.h"
#include "storage/audio/audio_file_manager.h"
#include "storage/flash_storage.h"
#include "storage/storage_manager.h"
#include "model/model_stack.h"
#include "modulation/patch/patch_cable_set.h"
void functionsInit();
#include "platform/virtual_pic_state.h"
#include "processing/engines/audio_engine.h"
#include "processing/sound/sound_instrument.h"
#include "model/voice/voice.h"
#include "fatfs/fatfs.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
#ifdef printf
#undef printf
#endif
#include <cstring>
#include <new>
#include "memory/general_memory_allocator.h"

deluge::hid::Display* display = nullptr;

namespace deluge::desktop {
void setHostSystemTimeMs(uint32_t ms);
int32_t* virtualTxBufferStart();
size_t virtualTxReadFrame();
void setVirtualTxReadFrame(size_t frame);
void advanceVirtualTxReadFrame(size_t frames);
} // namespace deluge::desktop

static float g_last_peak_l = 0.0f;
static float g_last_peak_r = 0.0f;

namespace {

bool g_initialized = false;
uint64_t g_total_samples = 0;

uint8_t g_pads_rgb_packed[DELUGE_PADS_RGB_BYTES]{};
uint8_t g_gold_knobs_packed[DELUGE_NUM_GOLD_KNOBS * DELUGE_GOLD_KNOB_LEDS]{};
char g_seven_seg_text_buf[DELUGE_SEVEN_SEG_LEN * 2 + 1]{};

deluge::hid::display::SevenSegment& hostSevenSeg() {
	static deluge::hid::display::SevenSegment s{};
	return s;
}

Song* g_song = nullptr;
SoundInstrument* g_synth = nullptr;
InstrumentClip* g_clip = nullptr;

Song& hostSong() { return *g_song; }
SoundInstrument& hostSynth() { return *g_synth; }
InstrumentClip& hostSynthClip() { return *g_clip; }

} // namespace


void deleteOldSongBeforeLoadingNew() {
	if (!currentSong) {
		return;
	}
	currentSong->stopAllAuditioning();
	AudioEngine::killAllVoices(true);
	view.activeModControllableModelStack.modControllable = nullptr;
	view.activeModControllableModelStack.setTimelineCounter(nullptr);
	view.activeModControllableModelStack.paramManager = nullptr;

	Song* toDelete = currentSong;
	currentSong = nullptr;
	if (toDelete == g_song) {
		g_song = nullptr;
		g_synth = nullptr;
		g_clip = nullptr;
	}
	toDelete->~Song();
	delugeDealloc(toDelete);
}

void setUIForLoadedSong(Song* song) {
	if (!song) {
		return;
	}
	UI* newUI = &sessionView;
	Clip* currentClip = song->getCurrentClip();
	if (currentClip && song->inClipMinderViewOnLoad) {
		if (currentClip->onAutomationClipView) {
			newUI = &automationView;
		}
		else if (currentClip->type == ClipType::INSTRUMENT) {
			newUI = &instrumentClipView;
		}
		else {
			newUI = &audioClipView;
		}
	}
	else if (song->lastClipInstanceEnteredStartPos != -1) {
		newUI = &arrangerView;
	}
	setRootUILowLevel(newUI);
	getCurrentUI()->opened();
	uiNeedsRendering(newUI);
	doAnyPendingUIRendering();
	PadLEDs::sendOutMainPadColours();
	PadLEDs::sendOutSidebarColours();
}

extern "C" int fatfs_posix_set_root(const char* rootDir);

extern "C" {

DELUGE_WASM_EXPORT void deluge_init(void) {
	if (g_initialized) {
		return;
	}
	auto& vpic = deluge::desktop::virtualPIC();
	vpic.reset();
	functionsInit();
	FlashStorage::resetSettings();
	AudioEngine::init();

	auto& seg = hostSevenSeg();
	display = &seg;

	void* songMem = GeneralMemoryAllocator::get().allocLowSpeed(sizeof(Song));
	void* synthMem = GeneralMemoryAllocator::get().allocLowSpeed(sizeof(SoundInstrument));
	void* clipMem = GeneralMemoryAllocator::get().allocLowSpeed(sizeof(InstrumentClip));
	if (!songMem || !synthMem || !clipMem) {
		if (songMem) delugeDealloc(songMem);
		if (synthMem) delugeDealloc(synthMem);
		if (clipMem) delugeDealloc(clipMem);
		return;
	}
	g_song = new (songMem) Song();
	g_synth = new (synthMem) SoundInstrument();
	g_clip = new (clipMem) InstrumentClip(g_song);
	auto& song = *g_song;
	auto& synth = *g_synth;
	auto& clip = *g_clip;

	playbackHandler.midiOutClockEnabled = false;
	currentPlaybackMode = &session;
	currentSong = &song;
	song.paramManager.setupUnpatched();
	GlobalEffectable::initParams(&song.paramManager);
	song.setBPM(120, false);
	song.xZoom[NAVIGATION_CLIP] = increaseMagnitude(kDefaultClipLength, song.insideWorldTickMagnitude - kDisplayWidthMagnitude);
	clip.output = &synth;
	clip.loopLength = kDefaultClipLength << song.insideWorldTickMagnitude;
	clip.yScroll = clip.getYVisualFromYNote(60, &song);
	clip.paramManager.setupWithPatching();
	Sound::initParams(&clip.paramManager);
	synth.defaultVelocity = 64;
	synth.setupAsDefaultSynth(&clip.paramManager);
	song.addOutput(&synth);
	clip.activeIfNoSolo = true;
	song.sessionClips.insertClipAtIndex(&clip, 0);
	song.setCurrentClip(&clip);
	char initMsMem[MODEL_STACK_MAX_SIZE];
	ModelStackWithTimelineCounter* msClip = setupModelStackWithSong(initMsMem, &song)->addTimelineCounter(&clip);
	synth.setActiveClip(msClip, PgmChangeSend::NEVER);
	synth.inValidState = true;
	ModelStackWithParamCollection* msPc = msClip
	                                          ->addOtherTwoThingsButNoNoteRow(&synth, &clip.paramManager)
	                                          ->addParamCollectionSummary(clip.paramManager.getPatchCableSetSummary());
	static_cast<PatchCableSet*>(msPc->paramCollection)->setupPatching(msPc);
	synth.patcher.performInitialPatching(synth, clip.paramManager);
	// Also ensure Sound::setupPatching registers the default synth param manager
	synth.setupPatchingForAllParamManagers(msClip->song);

	AudioEngine::ensureSendBusFXInit();
	changeRootUI(&instrumentClipView);
	view.setActiveModControllableTimelineCounter(&clip);
	view.setLedStates();
	view.setKnobIndicatorLevels();
	uiNeedsRendering(&instrumentClipView);
	doAnyPendingUIRendering();
	seg.setText("DLGE");
	PadLEDs::flashCursor = FLASH_CURSOR_SLOW;
	PadLEDs::sendOutMainPadColours();

	g_total_samples = 0;
	deluge::desktop::setHostSystemTimeMs(0);
	g_initialized = true;
}

DELUGE_WASM_EXPORT void deluge_step(int32_t samples) {
	if (!g_initialized || samples < 0) {
		return;
	}
	if (samples > 0) {
		g_total_samples += static_cast<uint64_t>(samples);
		AudioEngine::audioSampleTimer += static_cast<uint32_t>(samples);
		uint32_t ms = static_cast<uint32_t>((g_total_samples * 1000ull) / 44100ull);
		deluge::desktop::setHostSystemTimeMs(ms);
	}
	audioFileManager.loadAnyEnqueuedClusters(128, false);
	uiTimerManager.routine();
	doAnyPendingUIRendering();
}

DELUGE_WASM_EXPORT void deluge_pad_action(int32_t x, int32_t y, int32_t velocity) {
	if (!g_initialized) {
		return;
	}
	if (x < 0 || x >= DELUGE_TOTAL_COLS || y < 0 || y >= DELUGE_TOTAL_ROWS) {
		return;
	}
	matrixDriver.padAction(x, y, velocity);
	doAnyPendingUIRendering();
}

DELUGE_WASM_EXPORT void deluge_button_action(int32_t button_id, int32_t on) {
	if (!g_initialized || button_id < 0) {
		return;
	}
	Buttons::buttonAction(static_cast<deluge::hid::Button>(button_id), on != 0, false);
	doAnyPendingUIRendering();
}

DELUGE_WASM_EXPORT void deluge_select_encoder(int32_t delta) {
	if (!g_initialized || delta == 0) {
		return;
	}
	deluge::hid::encoders::select.restore(delta);
	deluge::hid::encoders::interpretEncoders(false);
	doAnyPendingUIRendering();
}

DELUGE_WASM_EXPORT void deluge_encoder(int32_t which, int32_t delta) {
	if (!g_initialized || delta == 0) {
		return;
	}
	switch (which) {
	case 0:
		deluge::hid::encoders::scrollX.restore(delta);
		break;
	case 1:
		deluge::hid::encoders::scrollY.restore(delta);
		break;
	case 2:
		deluge::hid::encoders::tempo.restore(delta);
		break;
	case 3:
		deluge::hid::encoders::select.restore(delta);
		break;
	default:
		return;
	}
	deluge::hid::encoders::interpretEncoders(false);
	doAnyPendingUIRendering();
}

DELUGE_WASM_EXPORT void deluge_mod_encoder(int32_t index, int32_t edges) {
	if (!g_initialized || index < 0 || index >= DELUGE_NUM_GOLD_KNOBS || edges == 0) {
		return;
	}
	deluge::hid::encoders::modEncoderAt(static_cast<size_t>(index)).apply_edges(static_cast<int8_t>(edges));
	deluge::hid::encoders::interpretEncoders(false);
	doAnyPendingUIRendering();
}

DELUGE_WASM_EXPORT int32_t deluge_mount_sd(const char* root_path) {
	if (!root_path || !root_path[0]) {
		return -1;
	}
	int rc = fatfs_posix_set_root(root_path);
	if (rc == 0) {
		f_mount(&fileSystem, "", 0);
		audioFileManager.firstCardRead();
	}
	return static_cast<int32_t>(rc);
}

DELUGE_WASM_EXPORT int32_t deluge_sd_exists(const char* path) {
	if (!path || !path[0]) {
		return 0;
	}
	auto res = FatFS::stat(path);
	return res.has_value() ? 1 : 0;
}

DELUGE_WASM_EXPORT void deluge_render_pads(void) {
	if (!g_initialized) {
		return;
	}
	if (UI* ui = getCurrentUI()) {
		ui->graphicsRoutine();
	}
	doAnyPendingUIRendering();
	PadLEDs::sendOutMainPadColours();
	PadLEDs::sendOutSidebarColours();
}

DELUGE_WASM_EXPORT int32_t deluge_render_audio(float* out_interleaved_lr, int32_t frames) {
	if (!g_initialized || out_interleaved_lr == nullptr || frames <= 0) {
		return 0;
	}
	constexpr int32_t kMaxChunk = 32;
	constexpr float kInvQ31 = 1.0f / 2147483648.0f;
	int32_t* txBuf = deluge::desktop::virtualTxBufferStart();
	int32_t rendered = 0;
	float peakL = 0.0f;
	float peakR = 0.0f;

	while (rendered < frames) {
		int32_t chunk = frames - rendered;
		if (chunk > kMaxChunk) {
			chunk = kMaxChunk;
		}
		const size_t startFrame = deluge::desktop::virtualTxReadFrame();
		deluge::desktop::advanceVirtualTxReadFrame(static_cast<size_t>(chunk));

		AudioEngine::routine();

		for (int32_t i = 0; i < chunk; ++i) {
			const size_t rf = (startFrame + static_cast<size_t>(i)) % SSI_TX_BUFFER_NUM_SAMPLES;
			const float l = static_cast<float>(txBuf[rf * NUM_MONO_OUTPUT_CHANNELS + 0]) * kInvQ31;
			const float r = static_cast<float>(txBuf[rf * NUM_MONO_OUTPUT_CHANNELS + 1]) * kInvQ31;
			out_interleaved_lr[(rendered + i) * 2 + 0] = l;
			out_interleaved_lr[(rendered + i) * 2 + 1] = r;
			const float al = l < 0.0f ? -l : l;
			const float ar = r < 0.0f ? -r : r;
			if (al > peakL) peakL = al;
			if (ar > peakR) peakR = ar;
		}

		rendered += chunk;
		g_total_samples += static_cast<uint64_t>(chunk);
	}

	const uint32_t ms = static_cast<uint32_t>((g_total_samples * 1000ull) / 44100ull);
	deluge::desktop::setHostSystemTimeMs(ms);
	g_last_peak_l = peakL;
	g_last_peak_r = peakR;
	return rendered;
}

DELUGE_WASM_EXPORT void deluge_note_on(int32_t note, int32_t velocity) {
	if (!g_initialized) {
		return;
	}
	if (velocity <= 0) {
		deluge_note_off(note);
		return;
	}
	static constexpr int16_t kZeroMpe[3]{0, 0, 0};
	char msMem[MODEL_STACK_MAX_SIZE];
	if (!currentSong || !currentSong->getCurrentClip()) {
		return;
	}
	Clip* curClip = currentSong->getCurrentClip();
	if (curClip->output && curClip->output->type == OutputType::SYNTH) {
		auto* curSynth = static_cast<SoundInstrument*>(curClip->output);
		ModelStackWithThreeMainThings* ms =
		    setupModelStackWithSong(msMem, currentSong)->addTimelineCounter(curClip)->addOtherTwoThingsButNoNoteRow(curSynth, &curClip->paramManager);
		curSynth->sendNote(ms, true, note, kZeroMpe, MIDI_CHANNEL_NONE, static_cast<uint8_t>(velocity), 0, 0, 0);
	}
}

DELUGE_WASM_EXPORT void deluge_note_off(int32_t note) {
	if (!g_initialized) {
		return;
	}
	static constexpr int16_t kZeroMpe[3]{0, 0, 0};
	char msMem[MODEL_STACK_MAX_SIZE];
	if (!currentSong || !currentSong->getCurrentClip()) {
		return;
	}
	Clip* curClip = currentSong->getCurrentClip();
	if (curClip->output && curClip->output->type == OutputType::SYNTH) {
		auto* curSynth = static_cast<SoundInstrument*>(curClip->output);
		ModelStackWithThreeMainThings* ms =
		    setupModelStackWithSong(msMem, currentSong)->addTimelineCounter(curClip)->addOtherTwoThingsButNoNoteRow(curSynth, &curClip->paramManager);
		curSynth->sendNote(ms, false, note, kZeroMpe, MIDI_CHANNEL_NONE, 0, 0, 0, 0);
	}
}

DELUGE_WASM_EXPORT void deluge_get_audio_peak(float* out_l, float* out_r) {
	if (out_l) *out_l = g_last_peak_l;
	if (out_r) *out_r = g_last_peak_r;
}

DELUGE_WASM_EXPORT const uint8_t* deluge_get_pads_rgb(void) {
	auto& vpic = deluge::desktop::virtualPIC();
	for (int32_t y = 0; y < DELUGE_TOTAL_ROWS; ++y) {
		for (int32_t x = 0; x < DELUGE_TOTAL_COLS; ++x) {
			const auto& px = vpic.pads[static_cast<size_t>(x)][static_cast<size_t>(y)];
			const size_t idx = static_cast<size_t>((y * DELUGE_TOTAL_COLS + x) * 3);
			g_pads_rgb_packed[idx + 0] = px.r;
			g_pads_rgb_packed[idx + 1] = px.g;
			g_pads_rgb_packed[idx + 2] = px.b;
		}
	}
	return g_pads_rgb_packed;
}

DELUGE_WASM_EXPORT const uint8_t* deluge_get_seven_seg_bytes(void) {
	return deluge::desktop::virtualPIC().sevenSeg.data();
}

DELUGE_WASM_EXPORT const char* deluge_get_seven_seg_text(void) {
	const auto& seg = deluge::desktop::virtualPIC().sevenSeg;
	size_t n = 0;
	for (uint8_t b : seg) {
		if (n + 1 >= sizeof(g_seven_seg_text_buf)) break;
		g_seven_seg_text_buf[n++] = deluge::desktop::VirtualPICState::decode7SegChar(b);
		if ((b & 0x80u) && n + 1 < sizeof(g_seven_seg_text_buf)) {
			g_seven_seg_text_buf[n++] = '.';
		}
	}
	g_seven_seg_text_buf[n] = '\0';
	return g_seven_seg_text_buf;
}

DELUGE_WASM_EXPORT const uint8_t* deluge_get_gold_knobs(void) {
	auto& vpic = deluge::desktop::virtualPIC();
	for (int32_t k = 0; k < DELUGE_NUM_GOLD_KNOBS; ++k) {
		for (int32_t i = 0; i < DELUGE_GOLD_KNOB_LEDS; ++i) {
			g_gold_knobs_packed[k * DELUGE_GOLD_KNOB_LEDS + i] =
			    vpic.goldKnobs[static_cast<size_t>(k)][static_cast<size_t>(i)];
		}
	}
	return g_gold_knobs_packed;
}

DELUGE_WASM_EXPORT int32_t deluge_get_led_state(int32_t led_index) {
	auto& vpic = deluge::desktop::virtualPIC();
	if (led_index < 0 || static_cast<size_t>(led_index) >= vpic.leds.size()) {
		return 0;
	}
	return vpic.leds[static_cast<size_t>(led_index)] ? 1 : 0;
}

DELUGE_WASM_EXPORT int32_t deluge_get_menu_depth(void) {
	return static_cast<int32_t>(soundEditor.navigationDepth);
}

DELUGE_WASM_EXPORT uint32_t deluge_get_audio_sample_timer(void) {
	return AudioEngine::audioSampleTimer;
}

DELUGE_WASM_EXPORT uint32_t deluge_get_pad_updates(void) {
	return static_cast<uint32_t>(deluge::desktop::virtualPIC().padUpdates);
}

DELUGE_WASM_EXPORT uint32_t deluge_get_seven_seg_updates(void) {
	return static_cast<uint32_t>(deluge::desktop::virtualPIC().sevenSegUpdates);
}

DELUGE_WASM_EXPORT uint32_t deluge_get_gold_knob_updates(void) {
	return static_cast<uint32_t>(deluge::desktop::virtualPIC().goldKnobUpdates);
}

DELUGE_WASM_EXPORT uint32_t deluge_get_led_updates(void) {
	return static_cast<uint32_t>(deluge::desktop::virtualPIC().ledUpdates);
}

} // extern "C"

