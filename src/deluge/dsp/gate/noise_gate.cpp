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

#include "dsp/gate/noise_gate.h"
#include <algorithm>
#include <cmath>

namespace deluge::dsp {

void NoiseGate::process(std::span<StereoSample> buffer) {
	if (!enabled) {
		return;
	}

	const float openThresh = thresholdLin;
	const float closeThresh = thresholdLin * kHysteresisRatio;

	// Fast detector smoothing (~0.3 ms attack, ~25 ms decay) to track transients without chattering
	constexpr float detAttack = 0.07f;
	constexpr float detDecay = 0.0009f;

	for (StereoSample& sample : buffer) {
		float absL = std::fabs(static_cast<float>(sample.l));
		float absR = std::fabs(static_cast<float>(sample.r));
		float peak = std::max(absL, absR);

		float detCoeff = (peak > envelope) ? detAttack : detDecay;
		envelope += detCoeff * (peak - envelope);

		if (envelope >= openThresh) {
			gateOpen = true;
			holdCounter = kHoldSamples;
		}
		else if (gateOpen && envelope < closeThresh) {
			if (holdCounter > 0) {
				--holdCounter;
			}
			else {
				gateOpen = false;
			}
		}

		float targetGain = gateOpen ? 1.0f : 0.0f;
		float gainCoeff = (targetGain > gain) ? attackCoeff : releaseCoeff;
		gain += gainCoeff * (targetGain - gain);

		sample.l = static_cast<q31_t>(static_cast<float>(sample.l) * gain);
		sample.r = static_cast<q31_t>(static_cast<float>(sample.r) * gain);
	}
}

} // namespace deluge::dsp
