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

#include "dsp/filter/comb.h"
#include <algorithm>

namespace deluge::dsp::filter {

q31_t CombFilter::setConfig(q31_t frequency, q31_t resonance, FilterMode /*mode*/, q31_t morph, q31_t filterGain) {
	curveFrequency(frequency);

	// Map fc (q31) inversely to fractional delay in 24.8 fixed point [2.0 .. 511.0] samples
	uint32_t fcScaled = static_cast<uint32_t>(std::max<q31_t>(fc >> 16, 1));
	uint32_t d = 32000000U / fcScaled;
	delayQ8 = std::clamp<uint32_t>(d, 2U << 8, (kMaxDelay - 1U) << 8);

	// Resonance arrives in ~0 .. 2^29; scale to max ~0.95 (in q31)
	q31_t resMag = std::clamp<q31_t>(resonance << 2, 0, ONE_Q31 - (ONE_Q31 / 20));

	// Adaptive 1-pole LP damping in the feedback loop:
	// Higher frequency opens damping slightly; higher resonance tightens damping to
	// tame harsh metallic ringing so high-feedback settings sing musically.
	q31_t baseDamp = (ONE_Q31 / 5) * 3; // ~0.60
	q31_t freqLift = std::min<q31_t>(fc >> 1, ONE_Q31 / 4);
	q31_t resPull = multiply_32x32_rshift32(resMag, ONE_Q31 / 3) << 1;
	dampCoeff = std::clamp<q31_t>(baseDamp + freqLift - resPull, ONE_Q31 / 4, (ONE_Q31 / 10) * 9);

	// Morph (0 .. ONE_Q31) sweeps feedback polarity: +1 (morph=0) -> 0 (morph=0.5) -> -1 (morph=1)
	q31_t m = std::clamp<q31_t>(morph, 0, ONE_Q31);
	int64_t half = static_cast<int64_t>(ONE_Q31 >> 1);
	int64_t pol64 = (half - static_cast<int64_t>(m)) * 2LL;
	q31_t polarity = static_cast<q31_t>(std::clamp<int64_t>(pol64, -ONE_Q31, ONE_Q31));
	feedback = multiply_32x32_rshift32(resMag, polarity) << 1;

	return filterGain;
}

[[gnu::always_inline]] inline q31_t CombFilter::stepChannel(q31_t input, int32_t ch, uint32_t wPos) {
	uint32_t intDelay = delayQ8 >> 8;
	uint32_t frac = delayQ8 & 0xFFU;

	uint32_t idx0 = (wPos - intDelay) & (kMaxDelay - 1U);
	uint32_t idx1 = (idx0 - 1U) & (kMaxDelay - 1U);

	int32_t s0 = static_cast<int32_t>(buf[ch][idx0]) << 16;
	int32_t s1 = static_cast<int32_t>(buf[ch][idx1]) << 16;
	q31_t delayed = s0 + (((s1 - s0) >> 8) * static_cast<int32_t>(frac));

	// Frequency/resonance-scaled 1-pole LP damping + DC-blocking HPF in the feedback loop
	lpState[ch] = lpState[ch] + (multiply_32x32_rshift32(delayed - lpState[ch], dampCoeff) << 1);
	dcState[ch] += (lpState[ch] - dcState[ch]) >> 8;
	q31_t damped = lpState[ch] - dcState[ch];

	q31_t fb = multiply_32x32_rshift32(damped, feedback) << 1;

	// Scale input slightly for headroom and soft-clip sum before writing to delay line
	q31_t sum = lshiftAndSaturate<2>(getTanHUnknown(((input >> 1) + fb) >> 2, 2));
	buf[ch][wPos] = static_cast<int16_t>(sum >> 16);

	return sum;
}

[[gnu::hot]] void CombFilter::doFilter(q31_t* startSample, q31_t* endSample, int32_t sampleIncrement) {
	q31_t* currentSample = startSample;
	uint32_t wPos = writePos;
	do {
		*currentSample = stepChannel(*currentSample, 0, wPos);
		wPos = (wPos + 1U) & (kMaxDelay - 1U);
		currentSample += sampleIncrement;
	} while (currentSample < endSample);
	writePos = wPos;
}

[[gnu::hot]] void CombFilter::doFilterStereo(q31_t* startSample, q31_t* endSample) {
	q31_t* currentSample = startSample;
	uint32_t wPos = writePos;
	do {
		*currentSample = stepChannel(*currentSample, 0, wPos);
		*(currentSample + 1) = stepChannel(*(currentSample + 1), 1, wPos);
		wPos = (wPos + 1U) & (kMaxDelay - 1U);
		currentSample += 2;
	} while (currentSample < endSample);
	writePos = wPos;
}

} // namespace deluge::dsp::filter
