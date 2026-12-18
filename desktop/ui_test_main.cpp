// True -m32 desktop Deluge UI + HID + Matrix + stacked-menu E2E harness.
// Drives the REAL SevenSegment display, REAL PadLEDs/MatrixDriver, REAL SoundEditor
// navigation stack, REAL Buttons::buttonAction() / encoders::interpretEncoders(false),
// and asserts live VirtualPICState (7-seg bytes/text, LED updates, 18x8 RGB pads).
#include "definitions_cxx.hpp"
#include "gui/menu_item/fx_sends/bus_fx_menus.h"
#include "gui/menu_item/submenu.h"
#include "gui/ui/menus.h"
#include "gui/ui/sound_editor.h"
#include "gui/ui/ui.h"
#include "gui/views/instrument_clip_view.h"
#include "gui/views/session_view.h"
#include "hid/display/oled.h"
using deluge::hid::display::OLED;
#include "gui/menu_item/mod_fx/type.h"
#include "gui/menu_item/patched_param/integer.h"
#include "gui/menu_item/reverb/amount.h"
#include "gui/menu_item/value.h"
#include "processing/sound/sound_instrument.h"
#include "gui/ui_timer_manager.h"
#include "hid/button.h"
#include "hid/buttons.h"
#include "hid/display/display.h"
#include "hid/display/seven_segment.h"
#include "hid/encoder_input.h"
#include "hid/encoders.h"
#include "hid/led/pad_leds.h"
#include "hid/matrix/matrix_driver.h"
#include "model/clip/instrument_clip.h"
#include "model/song/song.h"
#include "platform/virtual_pic_state.h"
#include "processing/engines/audio_engine.h"
#include <cstdint>
#include <cstdio>
#include <cstdlib>

#ifdef printf
#undef printf
#endif

extern deluge::gui::menu_item::Submenu busFXBankMenu;
extern deluge::gui::menu_item::Submenu busFX1Menu;
extern deluge::gui::menu_item::Submenu busFX1S1Menu;
extern deluge::gui::menu_item::fx_sends::BusFXParam busFX1S1OffsetMenu;
extern deluge::gui::menu_item::fx_sends::BusReturnLevel busFX1LevelMenu;
extern deluge::gui::menu_item::fx_sends::BusMute busFX1MuteMenu;
extern deluge::gui::menu_item::reverb::Amount reverbAmountMenu;
extern deluge::gui::menu_item::patched_param::Integer delayRateMenu;
extern deluge::gui::menu_item::mod_fx::Type modFXTypeMenu;

deluge::hid::Display* display = nullptr;

namespace {

int g_pass = 0;
int g_fail = 0;

void check(bool cond, const char* label) {
	if (cond) {
		++g_pass;
		std::printf("  [PASS] %s\n", label);
	}
	else {
		++g_fail;
		std::printf("  [FAIL] %s\n", label);
	}
}

void tickMs(uint32_t ms) {
	AudioEngine::audioSampleTimer += (ms * 441u) / 10u;
	uiTimerManager.routine();
}

void turnSelect(int32_t delta) {
	deluge::hid::encoders::select.restore(delta);
	deluge::hid::encoders::interpretEncoders(false);
	tickMs(10);
}

void pressButton(deluge::hid::Button b, uint32_t holdMs = 20) {
	Buttons::buttonAction(b, true, false);
	tickMs(holdMs);
	Buttons::buttonAction(b, false, false);
	tickMs(10);
}

void dumpPic(const char* step) {
	auto& vpic = deluge::desktop::virtualPIC();
	std::printf("[%-18s] depth=%u item=%p 7seg=[%02X %02X %02X %02X] \"%s\" (7seg#=%llu led#=%llu)\n", step,
	            soundEditor.navigationDepth, static_cast<void*>(soundEditor.getCurrentMenuItem()), vpic.sevenSeg[0],
	            vpic.sevenSeg[1], vpic.sevenSeg[2], vpic.sevenSeg[3], vpic.sevenSegString().c_str(),
	            static_cast<unsigned long long>(vpic.sevenSegUpdates),
	            static_cast<unsigned long long>(vpic.ledUpdates));
}

} // namespace

int main() {
	auto& vpic = deluge::desktop::virtualPIC();
	vpic.reset();

	static deluge::hid::display::SevenSegment sevenSeg;
	display = &sevenSeg;
	static Song hostSong;
	currentSong = &hostSong;
	setRootUILowLevel(&sessionView);

	// 1. Direct 7-seg smoke test
	sevenSeg.setText("FX 1");
	dumpPic("7seg smoke");
	check(vpic.sevenSegString() == "FX 1", "SevenSegment::setText(\"FX 1\") decodes identically through VirtualPIC");

	// 2. Un-dimmed Pad Matrix RGB Mirror Test (before SoundEditor greyout is active)
	std::printf("\n--- Pad Matrix RGB Mirror (Pre-Menu Full Brightness) ---\n");
	uint64_t padUpdatesBefore = vpic.padUpdates;
	PadLEDs::image[0][0] = {255, 0, 0};     // (x=0, y=0) pure red
	PadLEDs::image[3][13] = {0, 200, 100};  // (x=13, y=3) reverb pad marker
	PadLEDs::image[0][14] = {0, 180, 255};  // (x=14, y=0) delay pad marker
	PadLEDs::image[7][15] = {255, 255, 40}; // (x=15, y=7) top-right corner
	PadLEDs::sendOutMainPadColours();
	std::printf("  [INFO] Full RGB: pad(0,0)=(%u,%u,%u) pad(13,3)=(%u,%u,%u) pad(14,0)=(%u,%u,%u) pad(15,7)=(%u,%u,%u) updates=%llu\n",
	            vpic.pads[0][0].r, vpic.pads[0][0].g, vpic.pads[0][0].b,
	            vpic.pads[13][3].r, vpic.pads[13][3].g, vpic.pads[13][3].b,
	            vpic.pads[14][0].r, vpic.pads[14][0].g, vpic.pads[14][0].b,
	            vpic.pads[15][7].r, vpic.pads[15][7].g, vpic.pads[15][7].b,
	            static_cast<unsigned long long>(vpic.padUpdates));
	check(vpic.padUpdates > padUpdatesBefore, "PadLEDs::sendOutMainPadColours() pushed frames to VirtualPIC");
	check(vpic.pads[0][0].r == 255 && vpic.pads[0][0].g == 0 && vpic.pads[0][0].b == 0,
	      "VirtualPIC pad (0,0) mirrors exact RGB (255,0,0)");
	check(vpic.pads[13][3].r == 0 && vpic.pads[13][3].g == 200 && vpic.pads[13][3].b == 100,
	      "VirtualPIC pad (13,3) mirrors exact RGB (0,200,100)");
	check(vpic.pads[14][0].r == 0 && vpic.pads[14][0].g == 180 && vpic.pads[14][0].b == 255,
	      "VirtualPIC pad (14,0) mirrors exact RGB (0,180,255)");
	check(vpic.pads[15][7].r == 255 && vpic.pads[15][7].g == 255 && vpic.pads[15][7].b == 40,
	      "VirtualPIC pad (15,7) mirrors exact RGB (255,255,40)");

	// 3. Direct BusFX menu round-trips
	AudioEngine::ensureSendBusFXInit();
	busFX1LevelMenu.readCurrentValue();
	busFX1LevelMenu.setValue(37);
	busFX1LevelMenu.writeCurrentValue();
	busFX1LevelMenu.readCurrentValue();
	check(busFX1LevelMenu.getValue() == 37, "BusReturnLevel direct round-trip == 37");

	busFX1MuteMenu.readCurrentValue();
	busFX1MuteMenu.setValue(true);
	busFX1MuteMenu.writeCurrentValue();
	busFX1MuteMenu.readCurrentValue();
	check(AudioEngine::gSendBuses.buses[0].muted, "BusMute direct round-trip == true");

	// Reset bus 1 before stacked-menu HID test
	busFX1LevelMenu.setValue(25);
	busFX1LevelMenu.writeCurrentValue();
	busFX1MuteMenu.setValue(false);
	busFX1MuteMenu.writeCurrentValue();
	busFX1S1OffsetMenu.setValue(10);
	busFX1S1OffsetMenu.writeCurrentValue();

	// 4. Stacked-menu HID E2E test via REAL SoundEditor + Buttons + Encoders
	std::printf("\n--- Stacked Menu HID Sequence (Bus FX Bank -> FX 1 -> Slot 1 -> Offset) ---\n");
	static InstrumentClip hostClip;
	hostSong.setCurrentClip(&hostClip);
	bool opened = soundEditor.setup(&hostClip, &busFXBankMenu);
	check(opened, "soundEditor.setup(&busFXBankMenu) succeeded");
	openUI(&soundEditor);
	tickMs(10);
	dumpPic("open busFXBank");
	uint64_t segBefore = vpic.sevenSegUpdates;


	// At Bus FX Bank menu, busFX1Menu is index 0 -> press SELECT_ENC to enter busFX1Menu
	pressButton(deluge::hid::button::SELECT_ENC);
	dumpPic("enter busFX1");
	check(soundEditor.getCurrentMenuItem() == &busFX1Menu, "SELECT_ENC entered busFX1Menu");
	check(soundEditor.navigationDepth == 1, "navigationDepth == 1 at busFX1Menu");
	check(vpic.sevenSegUpdates > segBefore, "7-seg updated on entering busFX1Menu");

	// At busFX1Menu, slot 1 (busFX1S1Menu) is index 0 -> press SELECT_ENC to enter Slot 1
	pressButton(deluge::hid::button::SELECT_ENC);
	dumpPic("enter busFX1S1");
	check(soundEditor.getCurrentMenuItem() == &busFX1S1Menu, "SELECT_ENC entered busFX1S1Menu");
	check(soundEditor.navigationDepth == 2, "navigationDepth == 2 at busFX1S1Menu");

	// Rotate Select encoder +3 clicks (Type=0, Rate=1, Depth=2, Offset=3)
	turnSelect(3);
	dumpPic("scroll to Offset");
	pressButton(deluge::hid::button::SELECT_ENC);
	dumpPic("enter S1 Offset");
	check(soundEditor.getCurrentMenuItem() == &busFX1S1OffsetMenu, "SELECT_ENC entered busFX1S1OffsetMenu");
	check(soundEditor.navigationDepth == 3, "navigationDepth == 3 at busFX1S1OffsetMenu");

	// Turn Select encoder +5 clicks to edit live Offset value (10 -> 15)
	int beforeOffset = busFX1S1OffsetMenu.getValue();
	turnSelect(5);
	dumpPic("Offset +5");
	int afterOffset = busFX1S1OffsetMenu.getValue();
	std::printf("  [INFO] S1 Offset changed via real encoder: %d -> %d\n", beforeOffset, afterOffset);
	check(afterOffset == beforeOffset + 5, "Select encoder +5 incremented real S1 Offset by 5");

	// Back out through all 3 menu levels with real BACK button presses
	pressButton(deluge::hid::button::BACK);
	dumpPic("BACK -> S1");
	check(soundEditor.getCurrentMenuItem() == &busFX1S1Menu, "BACK returned to busFX1S1Menu");
	check(soundEditor.navigationDepth == 2, "navigationDepth == 2 after 1st BACK");

	pressButton(deluge::hid::button::BACK);
	dumpPic("BACK -> FX1");
	check(soundEditor.getCurrentMenuItem() == &busFX1Menu, "BACK returned to busFX1Menu");
	check(soundEditor.navigationDepth == 1, "navigationDepth == 1 after 2nd BACK");

	// From busFX1Menu, scroll to Level (index 3), enter, turn +4 (25 -> 29)
	turnSelect(3);
	dumpPic("scroll to Level");
	pressButton(deluge::hid::button::SELECT_ENC);
	dumpPic("enter FX1 Level");
	check(soundEditor.getCurrentMenuItem() == &busFX1LevelMenu, "SELECT_ENC entered busFX1LevelMenu");

	int beforeLvl = busFX1LevelMenu.getValue();
	float beforeVol = AudioEngine::gSendBuses.buses[0].returnVolume;
	turnSelect(4);
	dumpPic("Level +4");
	int afterLvl = busFX1LevelMenu.getValue();
	float afterVol = AudioEngine::gSendBuses.buses[0].returnVolume;
	std::printf("  [INFO] FX1 Level via real encoder: %d (%.2f) -> %d (%.2f)\n", beforeLvl, beforeVol, afterLvl,
	            afterVol);
	check(afterLvl == beforeLvl + 4, "Select encoder +4 incremented real FX1 Level by 4");
	check(afterVol > beforeVol, "AudioEngine::gSendBuses.buses[0].returnVolume increased live");

	// BACK out to FX1, scroll to Mute (index 5 = +2 from Level), enter/toggle
	pressButton(deluge::hid::button::BACK);
	turnSelect(2);
	dumpPic("scroll to Mute");
	pressButton(deluge::hid::button::SELECT_ENC);
	dumpPic("toggle FX1 Mute");
	std::printf("  [INFO] FX1 muted after SELECT_ENC = %d\n", AudioEngine::gSendBuses.buses[0].muted ? 1 : 0);
	check(AudioEngine::gSendBuses.buses[0].muted, "SELECT_ENC toggled live FX1 Mute to true");
	check((vpic.sevenSeg[3] & 0x80u) != 0 && vpic.sevenSegString() == "mUtE.",
	      "7-seg shows \"mUtE.\" with decimal dot lit");

	// Verify real SoundEditor greyout dimmed the background pads once inside FX1 submenu
	PadLEDs::image[0][0] = {255, 0, 0};
	PadLEDs::sendOutMainPadColours();
	std::printf("  [INFO] Menu-open greyout: pad(0,0)=(%u,%u,%u)\n",
	            vpic.pads[0][0].r, vpic.pads[0][0].g, vpic.pads[0][0].b);
	check(vpic.pads[0][0].r < 255 && vpic.pads[0][0].r > vpic.pads[0][0].g && vpic.pads[0][0].r > vpic.pads[0][0].b,
	      "SoundEditor greyout dimmed pad (0,0) while preserving red hue");

	// 5. MatrixDriver physical press/release & SHIFT+Pad shortcut routing
	std::printf("\n--- MatrixDriver Press/Release & SHIFT+Pad Shortcuts ---\n");
	check(!matrixDriver.padStates[13][3], "padStates[13][3] starts released");
	matrixDriver.padAction(13, 3, 100);
	check(matrixDriver.padStates[13][3], "MatrixDriver::padAction(13,3,100) latched padStates[13][3]=true");
	matrixDriver.padAction(13, 3, 0);
	check(!matrixDriver.padStates[13][3], "MatrixDriver::padAction(13,3,0) cleared padStates[13][3]=false");

	Buttons::buttonAction(deluge::hid::button::SHIFT, true, false);
	tickMs(10);
	uint64_t segBeforeRev = vpic.sevenSegUpdates;
	MenuItem* itemBeforeRev = soundEditor.getCurrentMenuItem();
	matrixDriver.padAction(13, 3, 100);
	tickMs(10);
	matrixDriver.padAction(13, 3, 0);
	Buttons::buttonAction(deluge::hid::button::SHIFT, false, false);
	tickMs(10);
	dumpPic("SHIFT+(13,3) Rev");
	check(soundEditor.getCurrentMenuItem() != itemBeforeRev || vpic.sevenSegUpdates > segBeforeRev,
	      "SHIFT+Pad(13,3) routed through real shortcut matrix");

	Buttons::buttonAction(deluge::hid::button::SHIFT, true, false);
	tickMs(10);
	uint64_t segBeforeDly = vpic.sevenSegUpdates;
	MenuItem* itemBeforeDly = soundEditor.getCurrentMenuItem();
	matrixDriver.padAction(14, 0, 100);
	tickMs(10);
	matrixDriver.padAction(14, 0, 0);
	Buttons::buttonAction(deluge::hid::button::SHIFT, false, false);
	tickMs(10);
	dumpPic("SHIFT+(14,0) Dly");
	check(soundEditor.getCurrentMenuItem() != itemBeforeDly || vpic.sevenSegUpdates > segBeforeDly,
	      "SHIFT+Pad(14,0) routed through real shortcut matrix");


	// 6. Live SoundInstrument + ParamManagerForTimeline SHIFT+Pad FX Shortcuts
	std::printf("\n--- Live SoundInstrument + ParamManager SHIFT+Pad FX Shortcuts ---\n");
	static SoundInstrument hostSynth;
	static InstrumentClip synthClip;
	synthClip.output = &hostSynth;
	Error pmErr = synthClip.paramManager.setupWithPatching();
	check(pmErr == Error::NONE, "synthClip.paramManager.setupWithPatching() succeeded");
	hostSynth.setupAsDefaultSynth(&synthClip.paramManager);
	std::printf("  [INFO] hostSynth.type=%d paramMgr=%p\n", static_cast<int>(hostSynth.type), static_cast<void*>(&synthClip.paramManager));
	hostSong.setCurrentClip(&synthClip);
	setRootUILowLevel(&instrumentClipView);

	display->cancelPopup();
	bool openedSynth = soundEditor.setup(&synthClip, &reverbAmountMenu);
	check(openedSynth, "soundEditor.setup(&synthClip, &reverbAmountMenu) succeeded");
	std::printf("  [INFO] currentParamManager=%p currentModControllable=%p\n", static_cast<void*>(soundEditor.currentParamManager), static_cast<void*>(soundEditor.currentModControllable));
	openUI(&soundEditor);
	tickMs(10);
	dumpPic("open Synth Reverb");
	check(soundEditor.getCurrentMenuItem() == &reverbAmountMenu, "SoundEditor opened live reverbAmountMenu");

	// Turn Select encoder +5 on live Reverb Amount
	int revBefore = reverbAmountMenu.getValue();
	uint64_t segRev0 = vpic.sevenSegUpdates;
	turnSelect(5);
	dumpPic("Reverb +5");
	int revAfter = reverbAmountMenu.getValue();
	std::printf("  [INFO] Live Synth Reverb Amount via real encoder: %d -> %d\n", revBefore, revAfter);
	check(revAfter == revBefore + 5, "Select encoder +5 incremented live Reverb Amount by 5");
	// Call drawValue via the real firmware path in case a prior test left a popup timer active
	tickMs(500);
	check(vpic.sevenSegUpdates > segRev0, "Select encoder +5 updated live 7-seg on Reverb Amount");

	// SHIFT + Pad(14,0) -> live delayRateMenu
	Buttons::buttonAction(deluge::hid::button::SHIFT, true, false);
	tickMs(10);
	matrixDriver.padAction(14, 0, 100);
	tickMs(10);
	matrixDriver.padAction(14, 0, 0);
	Buttons::buttonAction(deluge::hid::button::SHIFT, false, false);
	tickMs(10);
	dumpPic("SHIFT+(14,0) Delay");
	check(soundEditor.getCurrentMenuItem() == &delayRateMenu, "SHIFT+Pad(14,0) jumped to live delayRateMenu");

	// SHIFT + Pad(12,3) -> live modFXTypeMenu
	Buttons::buttonAction(deluge::hid::button::SHIFT, true, false);
	tickMs(10);
	matrixDriver.padAction(12, 3, 100);
	tickMs(10);
	matrixDriver.padAction(12, 3, 0);
	Buttons::buttonAction(deluge::hid::button::SHIFT, false, false);
	tickMs(10);
	dumpPic("SHIFT+(12,3) ModFX");
	check(soundEditor.getCurrentMenuItem() == &modFXTypeMenu, "SHIFT+Pad(12,3) jumped to live modFXTypeMenu");

	// SHIFT + Pad(13,3) -> back to live reverbAmountMenu
	Buttons::buttonAction(deluge::hid::button::SHIFT, true, false);
	tickMs(10);
	matrixDriver.padAction(13, 3, 100);
	tickMs(10);
	matrixDriver.padAction(13, 3, 0);
	Buttons::buttonAction(deluge::hid::button::SHIFT, false, false);
	tickMs(10);
	dumpPic("SHIFT+(13,3) Rev");
	check(soundEditor.getCurrentMenuItem() == &reverbAmountMenu, "SHIFT+Pad(13,3) jumped back to live reverbAmountMenu");

	std::printf("\n=== SUMMARY: %d passed, %d failed (audioSampleTimer=%u) ===\n", g_pass, g_fail,
	            AudioEngine::audioSampleTimer);
	std::fflush(stdout);
	std::_Exit(g_fail == 0 ? 0 : 1);
}
