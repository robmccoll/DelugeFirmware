// Desktop shadow header for src/deluge/drivers/pic/pic.h.
// Intercepts all PIC hardware calls and mirrors state into deluge::desktop::virtualPIC().
#pragma once

#include "definitions_cxx.hpp"
#include "gui/colour/colour.h"
#include "util/misc.h"
#include "virtual_pic_state.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>

class PIC {
public:
	enum class Response : uint8_t {
		NONE = 0,
		UNKNOWN_BOOT_RESPONSE = 129,
		RESET_SETTINGS = 175,
		FIRMWARE_VERSION_NEXT = 245,
		UNKNOWN_OLED_RELATED_COMMAND = 246,
		SET_DC_HIGH = 251,
		NEXT_PAD_OFF = 252,
		UNKNOWN_BREAK = 253,
		NO_PRESSES_HAPPENING = 254,
	};
	static constexpr Response kPadAndButtonMessagesEnd{180};

	static void setupForPads() {}

	static void setColourForTwoColumns(size_t idx, const std::array<RGB, kDisplayHeight * 2>& colours) {
		auto& st = deluge::desktop::virtualPIC();
		const size_t col0 = idx * 2;
		for (size_t c = 0; c < 2; ++c) {
			if (col0 + c >= deluge::desktop::VirtualPICState::kTotalCols) {
				continue;
			}
			for (size_t r = 0; r < kDisplayHeight; ++r) {
				st.pads[col0 + c][r] = colours[c * kDisplayHeight + r];
			}
		}
		++st.padUpdates;
		if (st.onPadPairUpdate) {
			st.onPadPairUpdate(idx);
		}
	}

	static void setDebounce(uint8_t time_ms) { deluge::desktop::virtualPIC().debounceMs = time_ms; }

	static void setGoldKnobIndicator(bool which, const std::array<uint8_t, kNumGoldKnobIndicatorLEDs>& indicator) {
		auto& st = deluge::desktop::virtualPIC();
		st.goldKnobs[which ? 1 : 0] = indicator;
		++st.goldKnobUpdates;
		if (st.onGoldKnobUpdate) {
			st.onGoldKnobUpdate(which, indicator);
		}
	}

	static void setLEDOff(size_t idx) {
		auto& st = deluge::desktop::virtualPIC();
		if (idx < st.leds.size()) {
			st.leds[idx] = false;
			++st.ledUpdates;
			if (st.onLedChange) {
				st.onLedChange(idx, false);
			}
		}
	}

	static void setLEDOn(size_t idx) {
		auto& st = deluge::desktop::virtualPIC();
		if (idx < st.leds.size()) {
			st.leds[idx] = true;
			++st.ledUpdates;
			if (st.onLedChange) {
				st.onLedChange(idx, true);
			}
		}
	}

	static void resendButtonStates() {}
	static void setMinInterruptInterval(uint8_t) {}
	static void setFlashLength(uint8_t) {}
	static void setUARTSpeed() {}
	static void flashMainPad(size_t) {}
	static void flashMainPadWithColourIdx(size_t, int32_t) {}

	static void update7SEG(const std::array<uint8_t, kNumericDisplayLength>& display) {
		auto& st = deluge::desktop::virtualPIC();
		st.sevenSeg = display;
		++st.sevenSegUpdates;
		if (st.on7SegUpdate) {
			st.on7SegUpdate(display);
		}
	}

	static void enableOLED() { deluge::desktop::virtualPIC().oledEnabled = true; }
	static void selectOLED() { deluge::desktop::virtualPIC().oledSelected = true; }
	static void deselectOLED() { deluge::desktop::virtualPIC().oledSelected = false; }
	static void setDCLow() { deluge::desktop::virtualPIC().oledDCHigh = false; }
	static void setDCHigh() { deluge::desktop::virtualPIC().oledDCHigh = true; }
	static void requestFirmwareVersion() {}
	static void sendColour(const RGB&) {}
	static void setRefreshTime(uint8_t time_ms) { deluge::desktop::virtualPIC().refreshMs = time_ms; }
	static void setDimmerInterval(uint8_t interval) { deluge::desktop::virtualPIC().dimmerInterval = interval; }
	static void sendScrollRow(size_t, RGB) {}
	static void setupHorizontalScroll(uint8_t) {}
	static void doVerticalScroll(bool, const std::array<RGB, kDisplayWidth + kSideBarWidth>&) {}
	static void doneSendingRows() {}
	static void flush() {}
	static void waitForFlush() {}

	static Response read() { return Response::NONE; }
	static Response read(uint32_t) { return Response::NONE; }
	static int32_t read(uint32_t, std::function<int32_t(Response)>) { return 1; }
};
