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

#include "dsp/filter/morph.h"
#include <algorithm>

namespace deluge::dsp::filter {

q31_t MorphFilter::setConfig(q31_t freq, q31_t res, FilterMode /*mode*/, q31_t morph, q31_t filterGain) {
	curveFrequency(freq);
	constexpr q31_t POINT_25 = ONE_Q31 * 0.25;
	fc = fc + multiply_32x32_rshift32(fc, POINT_25);

	q = (ONE_Q31 - 4 * res);
	in = (q >> 1) + (ONE_Q31 >> 1);
	q = multiply_32x32_rshift32_rounded(q, q) << 1;

	// Sweep morph [0 .. ONE_Q31] smoothly across 4 responses:
	//   [0,   1/3): LP -> BP
	//   [1/3, 2/3): BP -> HP
	//   [2/3, 1.0]: HP -> Notch (low + high)
	constexpr q31_t ONE_THIRD = ONE_Q31 / 3;
	constexpr q31_t TWO_THIRDS = (ONE_Q31 / 3) * 2;
	q31_t m = std::clamp<q31_t>(morph, 0, ONE_Q31);

	if (m < ONE_THIRD) {
		q31_t t = m * 3;
		c_low = ONE_Q31 - t;
		c_band = t;
		c_high = 0;
	}
	else if (m < TWO_THIRDS) {
		q31_t t = (m - ONE_THIRD) * 3;
		c_low = 0;
		c_band = ONE_Q31 - t;
		c_high = t;
	}
	else {
		q31_t t = std::min<q31_t>((m - TWO_THIRDS) * 3, ONE_Q31);
		// Notch = 0.5*low + 0.5*high (normalized so level stays consistent)
		q31_t halfT = t >> 1;
		c_low = halfT;
		c_band = 0;
		c_high = ONE_Q31 - halfT;
	}

	return filterGain;
}

[[gnu::always_inline]] inline q31_t MorphFilter::stepMorph(q31_t input, MorphState& state) {
	q31_t low = state.low;
	q31_t band = state.band;

	input = multiply_32x32_rshift32(in, input);

	low = low + 2 * multiply_32x32_rshift32(band, fc);
	q31_t high = input - low - 2 * multiply_32x32_rshift32(band, q);
	band = 2 * multiply_32x32_rshift32(high, fc) + band;
	band = getTanHUnknown(band, 3);

	q31_t lowi = low;
	q31_t highi = high;
	q31_t bandi = band;

	low = low + 2 * multiply_32x32_rshift32(band, fc);
	high = input - low - 2 * multiply_32x32_rshift32(band, q);
	band = 2 * multiply_32x32_rshift32(high, fc) + band;

	lowi += low;
	highi += high;
	bandi += band;

	q31_t result = multiply_32x32_rshift32_rounded(lowi, c_low);
	result = multiply_accumulate_32x32_rshift32_rounded(result, bandi, c_band);
	result = multiply_accumulate_32x32_rshift32_rounded(result, highi, c_high);

	band = getTanHUnknown(band, 3);
	result = 3 * result;

	state.low = low;
	state.band = band;

	return result;
}

[[gnu::hot]] void MorphFilter::doFilter(q31_t* startSample, q31_t* endSample, int32_t sampleIncrement) {
	q31_t* currentSample = startSample;
	do {
		*currentSample = stepMorph(*currentSample, l);
		currentSample += sampleIncrement;
	} while (currentSample < endSample);
}

[[gnu::hot]] void MorphFilter::doFilterStereo(q31_t* startSample, q31_t* endSample) {
	q31_t* currentSample = startSample;
	do {
		*currentSample = stepMorph(*currentSample, l);
		*(currentSample + 1) = stepMorph(*(currentSample + 1), r);
		currentSample += 2;
	} while (currentSample < endSample);
}

} // namespace deluge::dsp::filter
