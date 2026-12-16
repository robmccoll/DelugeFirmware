/*
 * Copyright © 2026 Synthstrom Audible Limited
 *
 * This file is part of The Synthstrom Audible Deluge Firmware.
 *
 * The Synthstrom Audible Deluge Firmware is free software: you can redistribute it and/or modify it under the
 * terms of the GNU General Public License as published by the Free Software Foundation,
 * either version 3 of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 * without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with this program.
 * If not, see <https://www.gnu.org/licenses/>.
 */

#pragma once

#include "definitions_cxx.hpp"
#include "dsp/stereo_sample.h"
#include <cmath>
#include <span>

namespace deluge::dsp {

class [[gnu::hot]] NoiseGate {
public:
	NoiseGate() = default;

	void reset() {
		envelope = 0.0f;
		gain = 1.0f;
		holdCounter = 0;
		gateOpen = false;
	}

	/// Set threshold from unpatched param (-2^31 .. 2^31-1).
	/// Below -2^31 + 1024 the gate is bypassed.
	void setThreshold(q31_t threshParam) {
		if (threshParam <= -2147482624) {
			enabled = false;
			thresholdLin = 0.0f;
			return;
		}
		enabled = true;
		// Map [-2^31 .. 2^31-1] -> [0.0 .. 1.0] -> -60 dB .. -3 dB relative to 24-bit full scale (2^23)
		float norm = (static_cast<float>(threshParam) + 2147483648.0f) / 4294967296.0f;
		float db = -60.0f + norm * 57.0f;
		thresholdLin = std::pow(10.0f, db * 0.05f) * 8388608.0f;
	}

	/// Set attack from unpatched param (-2^31 .. 2^31-1) -> 0.2 ms .. 50 ms
	void setAttack(q31_t attackParam) {
		float norm = (static_cast<float>(attackParam) + 2147483648.0f) / 4294967296.0f;
		float attackMs = 0.2f + norm * norm * 49.8f;
		attackCoeff = 1.0f - std::exp(-1000.0f / (attackMs * static_cast<float>(kSampleRate)));
	}

	/// Set release from unpatched param (-2^31 .. 2^31-1) -> 15 ms .. 800 ms
	void setRelease(q31_t releaseParam) {
		float norm = (static_cast<float>(releaseParam) + 2147483648.0f) / 4294967296.0f;
		float releaseMs = 15.0f + norm * norm * 785.0f;
		releaseCoeff = 1.0f - std::exp(-1000.0f / (releaseMs * static_cast<float>(kSampleRate)));
	}

	[[nodiscard]] bool isEnabled() const { return enabled; }

	void process(std::span<StereoSample> buffer);

private:
	bool enabled{false};
	bool gateOpen{false};
	float thresholdLin{0.0f};
	float attackCoeff{0.05f};
	float releaseCoeff{0.0005f};
	float envelope{0.0f};
	float gain{1.0f};
	int32_t holdCounter{0};

	static constexpr int32_t kHoldSamples = 661; // ~15 ms at 44.1 kHz
	static constexpr float kHysteresisRatio = 0.70710678f; // -3 dB hysteresis
};

} // namespace deluge::dsp
