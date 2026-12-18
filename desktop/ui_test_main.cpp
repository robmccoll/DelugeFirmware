// True -m32 desktop Deluge UI + HID + stacked-menu E2E harness.
// Drives the REAL SevenSegment display, REAL SoundEditor navigation stack,
// REAL Buttons::buttonAction() / encoders::interpretEncoders(false) pipeline,
// and asserts live VirtualPICState (7-seg bytes/text, LED updates) + BusFX state.
#include "definitions_cxx.hpp"
#include "gui/menu_item/fx_sends/bus_fx_menus.h"
#include "gui/menu_item/submenu.h"
#include "gui/ui/menus.h"
#include "gui/ui/sound_editor.h"
#include "gui/ui/ui.h"
#include "gui/views/session_view.h"
#include "gui/ui_timer_manager.h"
#include "hid/button.h"
#include "hid/buttons.h"
#include "hid/display/display.h"
#include "hid/display/seven_segment.h"
#include "hid/encoder_input.h"
#include "hid/encoders.h"
#include "platform/virtual_pic_state.h"
#include "model/clip/instrument_clip.h"
#include "model/song/song.h"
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

	// 2. Direct BusFX menu round-trips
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

	// 3. Stacked-menu HID E2E test via REAL SoundEditor + Buttons + Encoders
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
	check((vpic.sevenSeg[3] & 0x80u) != 0 && vpic.sevenSegString() == "mUtE.", "7-seg shows \"mUtE.\" with decimal dot lit");

	std::printf("\n=== SUMMARY: %d passed, %d failed (audioSampleTimer=%u) ===\n", g_pass, g_fail,
	            AudioEngine::audioSampleTimer);
	std::fflush(stdout);
	std::_Exit(g_fail == 0 ? 0 : 1);
}
