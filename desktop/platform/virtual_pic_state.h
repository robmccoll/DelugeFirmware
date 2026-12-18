// Virtual hardware state mirror for the Deluge PIC coprocessor (pads, LEDs, gold knob arcs, 7-seg, OLED flags).
#pragma once

#include "definitions_cxx.hpp"
#include "gui/colour/colour.h"
#include <array>
#include <cstdint>
#include <functional>
#include <string>

namespace deluge::desktop {

struct VirtualPICState {
	static constexpr size_t kTotalCols = kDisplayWidth + kSideBarWidth; // 18
	static constexpr size_t kTotalRows = kDisplayHeight;                 // 8
	static constexpr size_t kMaxLEDs = 256;

	std::array<std::array<RGB, kTotalRows>, kTotalCols> pads{};
	std::array<bool, kMaxLEDs> leds{};
	std::array<std::array<uint8_t, kNumGoldKnobIndicatorLEDs>, 2> goldKnobs{};
	std::array<uint8_t, kNumericDisplayLength> sevenSeg{};

	uint64_t padUpdates{0};
	uint64_t ledUpdates{0};
	uint64_t sevenSegUpdates{0};
	uint64_t goldKnobUpdates{0};

	bool oledEnabled{false};
	bool oledSelected{false};
	bool oledDCHigh{false};
	uint8_t debounceMs{0};
	uint8_t refreshMs{0};
	uint8_t dimmerInterval{0};

	// Optional push callbacks for live event recording
	std::function<void(size_t ledIdx, bool on)> onLedChange{};
	std::function<void(const std::array<uint8_t, kNumericDisplayLength>&)> on7SegUpdate{};
	std::function<void(size_t pairIdx)> onPadPairUpdate{};
	std::function<void(bool which, const std::array<uint8_t, kNumGoldKnobIndicatorLEDs>&)> onGoldKnobUpdate{};

	void reset() {
		pads = {};
		leds = {};
		goldKnobs = {};
		sevenSeg = {};
		padUpdates = 0;
		ledUpdates = 0;
		sevenSegUpdates = 0;
		goldKnobUpdates = 0;
		oledEnabled = false;
		oledSelected = false;
		oledDCHigh = false;
	}

	// Decode Deluge 7-segment bitmask byte (bit order: A=0x40,B=0x20,C=0x10,D=0x08,E=0x04,F=0x02,G=0x01,DP=0x80)
	// matching src/deluge/hid/display/seven_segment.cpp encoding.
	static char decode7SegChar(uint8_t seg) {
		const uint8_t s = seg & 0x7Fu;
		switch (s) {
		case 0x00: return ' ';
		case 0x7E: return '0';
		case 0x30: return '1';
		case 0x6D: return '2';
		case 0x79: return '3';
		case 0x33: return '4';
		case 0x5B: return '5';
		case 0x5F: return '6';
		case 0x70: return '7';
		case 0x7F: return '8';
		case 0x7B: return '9';
		case 0x77: return 'A';
		case 0x1F: return 'b';
		case 0x4E: return 'C';
		case 0x0D: return 'c';
		case 0x3D: return 'd';
		case 0x4F: return 'E';
		case 0x47: return 'F';
		case 0x5E: return 'G';
		case 0x37: return 'H';
		case 0x17: return 'h';
		case 0x06: return 'I';
		case 0x3C: return 'J';
		case 0x57: return 'K';
		case 0x0E: return 'L';
		case 0x15: return 'n';
		case 0x76: return 'N';
		case 0x1D: return 'o';
		case 0x67: return 'P';
		case 0x73: return 'q';
		case 0x05: return 'r';
		case 0x0F: return 't';
		case 0x55: return 'm';
		case 0x3E: return 'U';
		case 0x1C: return 'u';
		case 0x27: return 'V';
		case 0x5C: return 'W';
		case 0x49: return 'X';
		case 0x3B: return 'Y';
		case 0x01: return '-';
		case 0x08: return '_';
		default: return '?';
		}
	}

	std::string sevenSegString() const {
		std::string out;
		out.reserve(kNumericDisplayLength * 2);
		for (uint8_t b : sevenSeg) {
			out.push_back(decode7SegChar(b));
			if (b & 0x80u) {
				out.push_back('.');
			}
		}
		return out;
	}
};

inline VirtualPICState& virtualPIC() {
	static VirtualPICState state{};
	return state;
}

} // namespace deluge::desktop
