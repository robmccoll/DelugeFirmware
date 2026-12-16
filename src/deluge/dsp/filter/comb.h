/*
 * Copyright © 2024 Synthstrom Audible Limited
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

#include "dsp/filter/filter.h"
#include "util/fixedpoint.h"
#include <cstring>

namespace deluge::dsp::filter {

/// Resonant feedback comb filter with linear-interpolated fractional delay,
/// adaptive 1-pole LP damping, DC-blocking HPF, and morphable polarity (+feedback -> 0 -> -feedback).
class CombFilter : public Filter<CombFilter> {
public:
	static constexpr uint32_t kMaxDelay = 512; // ~86 Hz fundamental at 44.1 kHz

	CombFilter() = default;

	q31_t setConfig(q31_t frequency, q31_t resonance, FilterMode mode, q31_t morph, q31_t filterGain);
	void doFilter(q31_t* startSample, q31_t* endSample, int32_t sampleIncrement);
	void doFilterStereo(q31_t* startSample, q31_t* endSample);
	void resetFilter() {
		std::memset(buf, 0, sizeof(buf));
		lpState[0] = 0;
		lpState[1] = 0;
		dcState[0] = 0;
		dcState[1] = 0;
		writePos = 0;
	}

private:
	[[gnu::always_inline]] inline q31_t stepChannel(q31_t input, int32_t ch, uint32_t wPos);

	int16_t buf[2][kMaxDelay]{};
	q31_t lpState[2]{0, 0};
	q31_t dcState[2]{0, 0};
	uint32_t writePos{0};
	uint32_t delayQ8{64 << 8};          // 24.8 fixed-point delay in samples
	q31_t feedback{0};                  // signed q31: positive or negative via morph
	q31_t dampCoeff{ONE_Q31 >> 1};      // adaptive 1-pole LP coefficient in q31
};

} // namespace deluge::dsp::filter
