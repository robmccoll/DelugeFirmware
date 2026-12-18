// First live true -m32 desktop Deluge UI executable!
// Attaches the REAL SevenSegment display backed by our shadow PIC/VirtualPICState mirror,
// tests real 7-seg text encoding + FX Send menu read/write round-trips directly through
// the real firmware bus_fx_menus.h / AudioEngine / gSendBuses code.
#include "definitions_cxx.hpp"
#include "gui/menu_item/fx_sends/bus_fx_menus.h"
#include "gui/ui/menus.h"
#include "gui/ui_timer_manager.h"
#include "hid/display/display.h"
#include "hid/display/seven_segment.h"
#include "platform/virtual_pic_state.h"
#include "processing/engines/audio_engine.h"
#include <cstdint>
#include <cstdio>
#include <cstdlib>

#ifdef printf
#undef printf
#endif

extern deluge::gui::menu_item::fx_sends::BusReturnLevel busFX1LevelMenu;
extern deluge::gui::menu_item::fx_sends::BusMute busFX1MuteMenu;
extern deluge::gui::menu_item::fx_sends::BusFXParam busFX1S1OffsetMenu;

deluge::hid::Display* display = nullptr;

int main() {
	auto& vpic = deluge::desktop::virtualPIC();
	vpic.reset();

	// Wire up the REAL SevenSegment display (no mock!)
	static deluge::hid::display::SevenSegment sevenSeg;
	display = &sevenSeg;

	sevenSeg.setText("FX 1");
	std::printf("[7seg] setText(\"FX 1\") -> raw=[%02X %02X %02X %02X] decoded=\"%s\" updates=%llu\n",
	            vpic.sevenSeg[0], vpic.sevenSeg[1], vpic.sevenSeg[2], vpic.sevenSeg[3],
	            vpic.sevenSegString().c_str(), static_cast<unsigned long long>(vpic.sevenSegUpdates));

	// Exercise the REAL BusFX menus from menus.cpp!
	AudioEngine::ensureSendBusFXInit();
	busFX1LevelMenu.readCurrentValue();
	busFX1LevelMenu.setValue(37);
	busFX1LevelMenu.writeCurrentValue();
	busFX1LevelMenu.readCurrentValue();
	std::printf("[FX1] BusReturnLevel round-trip: set=37 read=%d returnVolume=%.4f\n",
	            busFX1LevelMenu.getValue(), AudioEngine::gSendBuses.buses[0].returnVolume);

	busFX1MuteMenu.readCurrentValue();
	busFX1MuteMenu.setValue(true);
	busFX1MuteMenu.writeCurrentValue();
	busFX1MuteMenu.readCurrentValue();
	std::printf("[FX1] BusMute round-trip: muted=%d\n", AudioEngine::gSendBuses.buses[0].muted ? 1 : 0);

	for (int v : {0, 12, 25, 38, 50}) {
		busFX1S1OffsetMenu.setValue(v);
		busFX1S1OffsetMenu.writeCurrentValue();
		busFX1S1OffsetMenu.readCurrentValue();
		std::printf("[FX1 S1] Offset %2d -> %2d\n", v, busFX1S1OffsetMenu.getValue());
	}

	// Drive real UITimerManager virtual clock forward
	AudioEngine::audioSampleTimer += 44100;
	uiTimerManager.routine();
	std::printf("[timer] virtual 1.0s tick OK (audioSampleTimer=%u)\n", AudioEngine::audioSampleTimer);

	std::fflush(stdout);
	std::_Exit(0);
}
