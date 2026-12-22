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

#include "dsp/filter/ms20.h"
#include <algorithm>

namespace deluge::dsp::filter {

namespace {

/// Asymmetric diode-like soft clipper used in the Sallen-Key feedback path.
/// Positive peaks clip slightly earlier than negative peaks to introduce
/// characteristic Korg-35 even + odd harmonics without DC runaway.
[[gnu::always_inline]] inline q31_t ms20DiodeClip(q31_t x) {
	q31_t asym = (x > 0) ? (x + (x >> 3)) : x;
	return lshiftAndSaturate<2>(getTanHUnknown(asym, 2));
}

} // namespace

q31_t MS20Filter::setConfig(q31_t frequency, q31_t resonance, FilterMode mode, q31_t morph, q31_t filterGain) {
	curveFrequency(frequency);
	constexpr q31_t POINT_25 = ONE_Q31 * 0.25;
	fc = std::min<q31_t>(fc + multiply_32x32_rshift32(fc, POINT_25), ONE_Q31 - (ONE_Q31 >> 5));

	isHPF = (mode == FilterMode::MS20_HPF);

	// resonance arrives in ~0 .. 2^29; scale so max hits ~1.98x Sallen-Key feedback
	q31_t resNorm = std::clamp<q31_t>(resonance << 2, 0, ONE_Q31);
	// Give a slightly steeper curve near self-oscillation
	resGain = resNorm - (multiply_32x32_rshift32(resNorm, ONE_Q31 - resNorm) >> 1);

	// morph (0 .. ONE_Q31) acts as feedback/input drive
	driveAmt = morph;
	inputScale = (ONE_Q31 >> 1) + (driveAmt >> 2);

	return filterGain;
}

[[gnu::always_inline]] inline q31_t MS20Filter::stepLPF(q31_t input, MS20State& state) {
	q31_t in = multiply_32x32_rshift32(input, inputScale);
	q31_t s1 = state.s1;
	q31_t s2 = state.s2;
	q31_t fb = state.fb;
	q31_t out = 0;

	// 2x oversampled TPT Sallen-Key LPF
	for (int32_t pass = 0; pass < 2; pass++) {
		q31_t sum = in + fb;
		q31_t v1 = multiply_32x32_rshift32(sum - s1, fc) << 1;
		q31_t y1 = s1 + v1;
		s1 = y1 + v1;

		q31_t v2 = multiply_32x32_rshift32(y1 - s2, fc) << 1;
		q31_t y2 = s2 + v2;
		s2 = y2 + v2;

		// Bandpass-like Sallen-Key feedback (y1 - y2) passed through asymmetric diode clipper
		q31_t bp = y1 - y2;
		q31_t scaled = (multiply_32x32_rshift32(bp, resGain) << 2)
		               + (multiply_32x32_rshift32(bp, driveAmt) >> 1);
		fb = ms20DiodeClip(scaled);
		out = y2;
	}

	state.s1 = s1;
	state.s2 = s2;
	state.fb = fb;

	// Compensate for inputScale (0.5x -> 1.0x) with gentle output saturation
	return lshiftAndSaturate<2>(getTanHUnknown(lshiftAndSaturate<1>(out), 2));
}

[[gnu::always_inline]] inline q31_t MS20Filter::stepHPF(q31_t input, MS20State& state) {
	q31_t in = multiply_32x32_rshift32(input, inputScale);
	q31_t s1 = state.s1;
	q31_t s2 = state.s2;
	q31_t fb = state.fb;
	q31_t out = 0;

	// 2x oversampled TPT Sallen-Key HPF
	for (int32_t pass = 0; pass < 2; pass++) {
		q31_t sum = in + fb;
		q31_t v1 = multiply_32x32_rshift32(sum - s1, fc) << 1;
		q31_t lp1 = s1 + v1;
		s1 = lp1 + v1;
		q31_t hp1 = sum - lp1;

		q31_t v2 = multiply_32x32_rshift32(hp1 - s2, fc) << 1;
		q31_t lp2 = s2 + v2;
		s2 = lp2 + v2;
		q31_t hp2 = hp1 - lp2;

		// Feedback from first HP stage minus second HP stage (bandpass-like node)
		q31_t bp = hp1 - hp2;
		q31_t scaled = (multiply_32x32_rshift32(bp, resGain) << 2)
		               + (multiply_32x32_rshift32(bp, driveAmt) >> 1);
		fb = ms20DiodeClip(scaled);
		out = hp2;
	}

	state.s1 = s1;
	state.s2 = s2;
	state.fb = fb;

	return lshiftAndSaturate<2>(getTanHUnknown(lshiftAndSaturate<1>(out), 2));
}

[[gnu::hot]] void MS20Filter::doFilter(q31_t* startSample, q31_t* endSample, int32_t sampleIncrement) {
	q31_t* currentSample = startSample;
	if (isHPF) {
		do {
			*currentSample = stepHPF(*currentSample, l);
			currentSample += sampleIncrement;
		} while (currentSample < endSample);
	}
	else {
		do {
			*currentSample = stepLPF(*currentSample, l);
			currentSample += sampleIncrement;
		} while (currentSample < endSample);
	}
}

[[gnu::hot]] void MS20Filter::doFilterStereo(q31_t* startSample, q31_t* endSample) {
	q31_t* currentSample = startSample;
	if (isHPF) {
		do {
			*currentSample = stepHPF(*currentSample, l);
			*(currentSample + 1) = stepHPF(*(currentSample + 1), r);
			currentSample += 2;
		} while (currentSample < endSample);
	}
	else {
		do {
			*currentSample = stepLPF(*currentSample, l);
			*(currentSample + 1) = stepLPF(*(currentSample + 1), r);
			currentSample += 2;
		} while (currentSample < endSample);
	}
}

} // namespace deluge::dsp::filter
