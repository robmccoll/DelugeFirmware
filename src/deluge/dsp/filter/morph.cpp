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

	q31_t resClamped = std::clamp<q31_t>(res, 0, ONE_Q31 >> 2);
	q = ONE_Q31 - (resClamped << 2);
	uint32_t targetIn15 = static_cast<uint32_t>(((q >> 1) + (ONE_Q31 >> 1)) >> 16) & 0x7FFFU;
	uint32_t curIn15 = (static_cast<uint32_t>(in) >> 16) & 0x7FFFU;
	if (curIn15 == 0) {
		curIn15 = targetIn15; // snap on first setConfig (after default init / resetFilter)
	}
	in = static_cast<q31_t>((curIn15 << 16) | targetIn15);
	q = multiply_32x32_rshift32_rounded(q, q) << 1;

	// Normalized resonance [0 .. ONE_Q31] for loudness compensation
	q31_t resNorm = std::clamp<q31_t>(res << 2, 0, ONE_Q31);

	// Sweep morph [0 .. ONE_Q31] smoothly across 4 responses:
	//   [0,   1/3): LP -> BP
	//   [1/3, 2/3): BP -> HP
	//   [2/3, 1.0]: HP -> Notch (low + high)
	// Per-shape gain targets (in Q30, where 1.0 = ONE_Q31 >> 1) keep perceived
	// loudness steady across morph & resonance without Notch dips or BP spikes.
	constexpr q31_t ONE_THIRD = ONE_Q31 / 3;
	constexpr q31_t TWO_THIRDS = (ONE_Q31 / 3) * 2;
	constexpr q31_t Q30_ONE = ONE_Q31 >> 1;
	q31_t m = std::clamp<q31_t>(morph, 0, ONE_Q31);

	// LP/HP gain: 1.0 + 0.18 * resNorm (compensates passband drop from `in` attenuation)
	q31_t lpHpGain = Q30_ONE + multiply_32x32_rshift32(Q30_ONE / 5, resNorm);
	// BP gain: 1.25 at res=0 down to 0.72 at res=1 (tames resonant peak, lifts low-Q BP)
	q31_t bpGain = (Q30_ONE + (Q30_ONE >> 2)) - multiply_32x32_rshift32(Q30_ONE / 2, resNorm);
	// Notch gain: 1.0 + 0.45 * resNorm (Notch cancels resonant peak so it needs full passband recovery)
	q31_t notchGain = Q30_ONE + multiply_32x32_rshift32((Q30_ONE / 20) * 9, resNorm);

	if (m < ONE_THIRD) {
		q31_t t = m * 3;
		c_low = ONE_Q31 - t;
		c_band = t;
		c_high = 0;
		outGain = lpHpGain + (multiply_32x32_rshift32(bpGain - lpHpGain, t) << 1);
	}
	else if (m < TWO_THIRDS) {
		q31_t t = (m - ONE_THIRD) * 3;
		c_low = 0;
		c_band = ONE_Q31 - t;
		c_high = t;
		outGain = bpGain + (multiply_32x32_rshift32(lpHpGain - bpGain, t) << 1);
	}
	else {
		q31_t t = static_cast<q31_t>(std::min<int64_t>(static_cast<int64_t>(m - TWO_THIRDS) * 3LL, ONE_Q31));
		// Notch = 0.85 * low + 0.85 * high at t=1 (preserves passband level while cancelling fc peak)
		q31_t lowTarget = (t >> 1) + (t >> 2) + (t >> 3); // ~0.875 * t
		c_low = lowTarget;
		c_band = 0;
		c_high = ONE_Q31 - (t >> 3); // 1.0 -> 0.875
		outGain = lpHpGain + (multiply_32x32_rshift32(notchGain - lpHpGain, t) << 1);
	}

	return filterGain;
}

[[gnu::always_inline]] inline q31_t MorphFilter::stepMorph(q31_t input, MorphState& state) {
	q31_t low = state.low;
	q31_t band = state.band;

	int32_t curIn15 = (static_cast<uint32_t>(in) >> 16) & 0x7FFFU;
	int32_t targetIn15 = static_cast<int32_t>(static_cast<uint32_t>(in) & 0x7FFFU);
	int32_t dIn = targetIn15 - curIn15;
	if (dIn > 63 || dIn < -63) {
		curIn15 += dIn >> 6;
	}
	else if (dIn != 0) {
		curIn15 += (dIn > 0) ? 1 : -1;
	}
	in = static_cast<q31_t>((static_cast<uint32_t>(curIn15) << 16) | static_cast<uint32_t>(targetIn15));
	input = multiply_32x32_rshift32(curIn15 << 16, input);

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
	result = 3 * (multiply_32x32_rshift32_rounded(result, outGain) << 2);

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
