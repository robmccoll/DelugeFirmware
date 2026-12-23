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

namespace deluge::dsp::filter {

/// Continuous 4-shape morphing SVF (LP -> BP -> HP -> Notch) driven by the
/// modulatable LPF_MORPH / HPF_MORPH parameter, with resonance/shape loudness compensation.
class MorphFilter : public Filter<MorphFilter> {
public:
	MorphFilter() = default;

	q31_t setConfig(q31_t frequency, q31_t resonance, FilterMode mode, q31_t morph, q31_t filterGain);
	void doFilter(q31_t* startSample, q31_t* endSample, int32_t sampleIncrement);
	void doFilterStereo(q31_t* startSample, q31_t* endSample);
	void resetFilter() {
		l = {0, 0};
		r = {0, 0};
		configured = false;
	}

private:
	struct MorphState {
		q31_t low{0};
		q31_t band{0};
	};

	[[gnu::always_inline]] inline q31_t stepMorph(q31_t input, MorphState& state);

	MorphState l;
	MorphState r;

	q31_t q{0};
	q31_t in{0};
	q31_t inCur{0};
	q31_t c_low{0};
	q31_t c_band{0};
	q31_t c_high{0};
	q31_t outGain{ONE_Q31 >> 1}; // Q30 output compensation gain (1.0 = ONE_Q31 >> 1)
	q31_t outGainCur{ONE_Q31 >> 1};
	bool configured{false};
};

} // namespace deluge::dsp::filter
