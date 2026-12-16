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

#include "dsp/oscillators/custom_oscillators.h"
#include "util/fixedpoint.h"
#include "util/lookuptables/lookuptables.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace deluge::dsp {

namespace {
inline float paramSignedToUnit(int32_t v) {
	return std::clamp((static_cast<float>(v) + 2147483648.0f) / 4294967296.0f, 0.0f, 1.0f);
}

inline float pulseWidthToUnit(uint32_t pw) {
	return paramSignedToUnit(static_cast<int32_t>(pw));
}

inline int32_t writeOscSample(int32_t q31Sample, int32_t* dst, bool applyAmplitude, int32_t& ampNow,
                              int32_t ampInc) {
	if (applyAmplitude) {
		ampNow += ampInc;
		*dst += multiply_32x32_rshift32(q31Sample, ampNow);
	}
	else {
		*dst = q31Sample >> 1;
	}
	return 0;
}

// PolyBLEP residual for 32-bit phase and phaseIncrement using precomputed 1.0f / inc
inline int32_t polyBlepQ31(uint32_t phase, uint32_t inc, float invInc) {
	if (phase < inc) {
		float t = static_cast<float>(phase) * invInc;
		float corr = t + t - t * t - 1.0f;
		return static_cast<int32_t>(corr * 1073741824.0f);
	}
	uint32_t distToEnd = 0xFFFFFFFFu - phase;
	if (distToEnd < inc) {
		float t = -static_cast<float>(distToEnd + 1u) * invInc;
		float corr = t * t + t + t + 1.0f;
		return static_cast<int32_t>(corr * 1073741824.0f);
	}
	return 0;
}
} // namespace

int32_t lookupSineQ31(uint32_t phase) {
	// sineWaveSmall has 256 entries (8-bit index + 16-bit frac)
	uint32_t idx = phase >> 24;
	uint32_t frac = (phase >> 8) & 0xFFFFu;
	int32_t s0 = sineWaveSmall[idx];
	int32_t s1 = sineWaveSmall[(idx + 1u) & 255u];
	int32_t interp = (s0 << 16) + ((s1 - s0) * static_cast<int32_t>(frac));
	return interp;
}

void KarplusState::excite(uint8_t velocity, uint32_t seed) {
	memset(delayLine, 0, sizeof(delayLine));
	writeIdx = 0;
	lpState = 0;
	uint32_t rng = seed ? seed : 0xCAFEBABEu;
	int32_t velScale = 8192 + (static_cast<int32_t>(velocity) * 180); // up to ~31232
	int32_t prev = 0;

	// Pick-position comb notch (4..7 samples) + subtle initial pluck snap (tiny 16-byte ring)
	uint16_t pickOffset = 4u + static_cast<uint16_t>((rng >> 4) & 3u);
	int16_t pickRing[8]{};

	for (uint16_t i = 0; i < kMaxDelaySamples; ++i) {
		rng ^= rng << 13;
		rng ^= rng >> 17;
		rng ^= rng << 5;
		int32_t w = static_cast<int32_t>(static_cast<int16_t>(rng >> 16));
		// Gentle 1-pole pre-smoothing on pluck burst for warm acoustic transient
		prev = (prev + w) >> 1;
		int32_t raw = std::clamp<int32_t>(prev, -32767, 32767);
		pickRing[i & 7u] = static_cast<int16_t>(raw);

		int32_t sample = raw;
		if (i >= pickOffset) {
			// Comb notch simulates plucking away from the bridge
			sample -= static_cast<int32_t>(pickRing[(i - pickOffset) & 7u]) >> 1;
		}
		if (i < 48u) {
			// Subtle initial plectrum/finger snap over the first ~1 ms
			sample += (sample * static_cast<int32_t>(48u - i)) >> 6;
		}
		int32_t scaled = (sample * velScale) >> 15;
		delayLine[i] = static_cast<int16_t>(std::clamp<int32_t>(scaled, -32767, 32767));
	}
}

void renderKarplusStrong(KarplusState* state, int32_t amplitude, int32_t* bufferStart, int32_t numSamples,
                         uint32_t phaseIncrement, uint32_t pulseWidth, int32_t waveIndex, bool applyAmplitude,
                         int32_t amplitudeIncrement) {
	if (!state || phaseIncrement == 0) {
		return;
	}

	// Delay length in samples = 2^32 / phaseIncrement
	float period = 4294967296.0f / static_cast<float>(phaseIncrement);
	// Subtract 0.5 sample for 1-pole loop filter phase delay
	period = std::clamp(period - 0.5f, 4.0f, static_cast<float>(KarplusState::kMaxDelaySamples - 2));
	int32_t dInt = static_cast<int32_t>(period);
	float frac = period - static_cast<float>(dInt);
	int32_t fracQ15 = static_cast<int32_t>(frac * 32768.0f);

	// pulseWidth -> loop damping (0 = bright, 1 = muted nylon/bass)
	float damp = pulseWidthToUnit(pulseWidth);
	int32_t dampCoeffQ15 = static_cast<int32_t>((0.92f - damp * 0.68f) * 32768.0f);

	// waveIndex -> sustain / decay feedback (0.980 .. 0.9994)
	float sustainNorm = paramSignedToUnit(waveIndex);
	int32_t fbQ15 = static_cast<int32_t>((0.980f + sustainNorm * 0.0194f) * 32768.0f);

	int32_t ampNow = amplitude << 1;
	int32_t ampInc = amplitudeIncrement << 1;
	int32_t* dst = bufferStart;

	for (int32_t i = 0; i < numSamples; ++i) {
		uint16_t idx0 = (state->writeIdx - dInt) & KarplusState::kDelayMask;
		uint16_t idx1 = (state->writeIdx - dInt - 1) & KarplusState::kDelayMask;
		int32_t s0 = state->delayLine[idx0];
		int32_t s1 = state->delayLine[idx1];
		int32_t delayed = s0 + (((s1 - s0) * fracQ15) >> 15);

		// 1-pole lowpass + sustain scaling
		state->lpState += ((delayed - state->lpState) * dampCoeffQ15) >> 15;
		int32_t fbSample = std::clamp<int32_t>((state->lpState * fbQ15) >> 15, -32767, 32767);
		state->delayLine[state->writeIdx] = static_cast<int16_t>(fbSample);
		state->writeIdx = (state->writeIdx + 1) & KarplusState::kDelayMask;

		writeOscSample(delayed << 16, dst++, applyAmplitude, ampNow, ampInc);
	}
}

void renderSuperSaw(uint32_t* extraPhases, uint32_t* startPhase, int32_t amplitude, int32_t* bufferStart,
                    int32_t numSamples, uint32_t phaseIncrement, uint32_t pulseWidth, int32_t waveIndex,
                    bool applyAmplitude, int32_t amplitudeIncrement) {
	// JP-8000 inspired 7-saw detune ratios
	static constexpr float kDetuneRatios[6] = {-0.1100f, -0.0628f, -0.0195f, 0.0199f, 0.0621f, 0.1074f};

	float detune = pulseWidthToUnit(pulseWidth);
	// Quadratic curve for musical fine-detune control
	float detuneAmt = detune * detune * 0.55f;
	float sideMix = paramSignedToUnit(waveIndex);

	float invInc0 = (phaseIncrement != 0) ? (1.0f / static_cast<float>(phaseIncrement)) : 0.0f;
	bool aaSides = (phaseIncrement > 0x04000000u);

	uint32_t incs[6];
	float invIncs[6]{};
	for (int k = 0; k < 6; ++k) {
		float ratio = 1.0f + kDetuneRatios[k] * detuneAmt;
		incs[k] = static_cast<uint32_t>(static_cast<float>(phaseIncrement) * ratio);
		if (aaSides && incs[k] != 0) {
			invIncs[k] = 1.0f / static_cast<float>(incs[k]);
		}
	}

	int32_t centerGainQ15 = static_cast<int32_t>((1.0f - sideMix * 0.45f) * 32768.0f);
	int32_t sideGainQ15 = static_cast<int32_t>((sideMix * 0.22f) * 32768.0f);

	uint32_t p0 = *startPhase - phaseIncrement * static_cast<uint32_t>(numSamples);
	uint32_t p[6];
	if (extraPhases) {
		for (int k = 0; k < 6; ++k) {
			p[k] = extraPhases[k];
		}
	}
	else {
		for (int k = 0; k < 6; ++k) {
			p[k] = p0 + 0x24924924u * static_cast<uint32_t>(k + 1);
		}
	}

	int32_t ampNow = amplitude << 1;
	int32_t ampInc = amplitudeIncrement << 1;
	int32_t* dst = bufferStart;

	if (aaSides) {
		for (int32_t i = 0; i < numSamples; ++i) {
			int32_t saw0 = static_cast<int32_t>(p0 - 2147483648u) - polyBlepQ31(p0, phaseIncrement, invInc0);
			p0 += phaseIncrement;

			int32_t sideSum = 0;
			for (int k = 0; k < 6; ++k) {
				int32_t side = static_cast<int32_t>(p[k] - 2147483648u) - polyBlepQ31(p[k], incs[k], invIncs[k]);
				sideSum += (side >> 3);
				p[k] += incs[k];
			}

			int32_t mixed = multiply_32x32_rshift32(saw0, centerGainQ15 << 16)
			                + multiply_32x32_rshift32(sideSum << 3, sideGainQ15 << 16);
			mixed = lshiftAndSaturate<1>(mixed);
			writeOscSample(mixed, dst++, applyAmplitude, ampNow, ampInc);
		}
	}
	else {
		for (int32_t i = 0; i < numSamples; ++i) {
			int32_t saw0 = static_cast<int32_t>(p0 - 2147483648u) - polyBlepQ31(p0, phaseIncrement, invInc0);
			p0 += phaseIncrement;

			int32_t sideSum = 0;
			for (int k = 0; k < 6; ++k) {
				sideSum += static_cast<int32_t>((p[k] - 2147483648u) >> 3);
				p[k] += incs[k];
			}

			int32_t mixed = multiply_32x32_rshift32(saw0, centerGainQ15 << 16)
			                + multiply_32x32_rshift32(sideSum << 3, sideGainQ15 << 16);
			mixed = lshiftAndSaturate<1>(mixed);
			writeOscSample(mixed, dst++, applyAmplitude, ampNow, ampInc);
		}
	}

	if (extraPhases) {
		for (int k = 0; k < 6; ++k) {
			extraPhases[k] = p[k];
		}
	}
}

void renderMorphOsc(uint32_t* startPhase, int32_t amplitude, int32_t* bufferStart, int32_t numSamples,
                    uint32_t phaseIncrement, uint32_t pulseWidth, int32_t waveIndex, bool applyAmplitude,
                    int32_t amplitudeIncrement) {
	float morph = paramSignedToUnit(waveIndex) * 3.0f; // 0..3: Sine -> Tri -> Saw -> Square
	float sym = 0.10f + pulseWidthToUnit(pulseWidth) * 0.80f;
	uint32_t pwThresh = static_cast<uint32_t>(sym * 4294967295.0f);
	float invInc = (phaseIncrement != 0) ? (1.0f / static_cast<float>(phaseIncrement)) : 0.0f;

	int32_t seg = std::min<int32_t>(2, static_cast<int32_t>(morph));
	float frac = morph - static_cast<float>(seg);
	int32_t w1Q15 = static_cast<int32_t>(frac * 32768.0f);
	int32_t w0Q15 = 32768 - w1Q15;

	uint32_t phase = *startPhase - phaseIncrement * static_cast<uint32_t>(numSamples);
	int32_t ampNow = amplitude << 1;
	int32_t ampInc = amplitudeIncrement << 1;
	int32_t* dst = bufferStart;

	for (int32_t i = 0; i < numSamples; ++i) {
		int32_t sA = 0, sB = 0;
		if (seg == 0) {
			// Sine -> Triangle
			sA = lookupSineQ31(phase) >> 1;
			uint32_t tri = (phase < 0x80000000u) ? (phase << 1) : (0xFFFFFFFFu - ((phase - 0x80000000u) << 1));
			sB = static_cast<int32_t>(tri - 0x80000000u) >> 1;
		}
		else if (seg == 1) {
			// Triangle -> Saw
			uint32_t tri = (phase < 0x80000000u) ? (phase << 1) : (0xFFFFFFFFu - ((phase - 0x80000000u) << 1));
			sA = static_cast<int32_t>(tri - 0x80000000u) >> 1;
			sB = (static_cast<int32_t>(phase - 0x80000000u) - polyBlepQ31(phase, phaseIncrement, invInc)) >> 1;
		}
		else {
			// Saw -> Square/PWM
			sA = (static_cast<int32_t>(phase - 0x80000000u) - polyBlepQ31(phase, phaseIncrement, invInc)) >> 1;
			int32_t sq = (phase < pwThresh) ? 0x3FFFFFFF : -0x3FFFFFFF;
			sq += (polyBlepQ31(phase, phaseIncrement, invInc) >> 1);
			sq -= (polyBlepQ31(phase - pwThresh, phaseIncrement, invInc) >> 1);
			sB = sq;
		}

		int32_t out = ((sA >> 15) * w0Q15) + ((sB >> 15) * w1Q15);
		out = lshiftAndSaturate<1>(out);
		writeOscSample(out, dst++, applyAmplitude, ampNow, ampInc);
		phase += phaseIncrement;
	}
}

void renderFormantOsc(uint32_t* startPhase, int32_t amplitude, int32_t* bufferStart, int32_t numSamples,
                      uint32_t phaseIncrement, uint32_t pulseWidth, int32_t waveIndex, bool applyAmplitude,
                      int32_t amplitudeIncrement) {
	// Ultra-cheap phase-synchronized dual-formant burst (A - E - I - O - U)
	// F1/F2 ratios relative to a nominal ~130 Hz fundamental, scaled by throat shift
	static constexpr float kF1[5] = {6.0f, 3.8f, 2.3f, 3.6f, 2.6f};
	static constexpr float kF2[5] = {9.5f, 15.0f, 18.0f, 6.8f, 5.8f};

	float vowel = pulseWidthToUnit(pulseWidth) * 4.0f; // 0..4
	int32_t vIdx = std::min<int32_t>(3, static_cast<int32_t>(vowel));
	float vFrac = vowel - static_cast<float>(vIdx);

	float throat = 0.65f + paramSignedToUnit(waveIndex) * 0.90f; // 0.65x .. 1.55x
	float f1Ratio = (kF1[vIdx] + vFrac * (kF1[vIdx + 1] - kF1[vIdx])) * throat;
	float f2Ratio = (kF2[vIdx] + vFrac * (kF2[vIdx + 1] - kF2[vIdx])) * throat;

	uint32_t f1MulQ8 = static_cast<uint32_t>(f1Ratio * 256.0f);
	uint32_t f2MulQ8 = static_cast<uint32_t>(f2Ratio * 256.0f);

	uint32_t phase = *startPhase - phaseIncrement * static_cast<uint32_t>(numSamples);
	int32_t ampNow = amplitude << 1;
	int32_t ampInc = amplitudeIncrement << 1;
	int32_t* dst = bufferStart;

	for (int32_t i = 0; i < numSamples; ++i) {
		// Glottal decay window: (1 - p)^2 in [0, 1] using top 15 bits
		int32_t invP = 32767 - static_cast<int32_t>(phase >> 17);
		int32_t winQ15 = (invP * invP) >> 15;

		uint32_t p1 = (phase >> 8) * f1MulQ8;
		uint32_t p2 = (phase >> 8) * f2MulQ8;

		int32_t fund = lookupSineQ31(phase) >> 2;
		int32_t form1 = lookupSineQ31(p1) >> 2;
		int32_t form2 = lookupSineQ31(p2) >> 3;

		int32_t burst = ((form1 + form2) >> 15) * winQ15;
		int32_t out = lshiftAndSaturate<1>(fund + burst);
		writeOscSample(out, dst++, applyAmplitude, ampNow, ampInc);
		phase += phaseIncrement;
	}
}

void renderAdditiveOsc(uint32_t* startPhase, int32_t amplitude, int32_t* bufferStart, int32_t numSamples,
                       uint32_t phaseIncrement, uint32_t pulseWidth, int32_t waveIndex, bool applyAmplitude,
                       int32_t amplitudeIncrement) {
	// 8-harmonic alias-free additive bank using sineWaveSmall LUT, with block-level weight caching
	struct AdditiveWeightCache {
		uint32_t lastInc{0};
		uint32_t lastPw{0};
		int32_t lastWave{0};
		int32_t hGainQ15[8]{};
		bool valid{false};
	};
	static AdditiveWeightCache cache;

	if (!cache.valid || cache.lastInc != phaseIncrement || cache.lastPw != pulseWidth
	    || cache.lastWave != waveIndex) {
		float tilt = pulseWidthToUnit(pulseWidth); // 0 = dark fundamental, 1 = bright harmonics
		float oddEven = paramSignedToUnit(waveIndex) * 2.0f - 1.0f; // -1 = odd only, 0 = all, +1 = even/octaves

		int32_t totalWeight = 0;
		float slope = 2.6f - tilt * 2.2f; // exponent 2.6 .. 0.4

		for (int h = 0; h < 8; ++h) {
			int harmonic = h + 1;
			// Mute harmonics above Nyquist (phaseIncrement * harmonic >= 2^31)
			if (static_cast<uint64_t>(phaseIncrement) * static_cast<uint64_t>(harmonic) >= 0x80000000ULL) {
				cache.hGainQ15[h] = 0;
				continue;
			}
			float w = 1.0f / std::pow(static_cast<float>(harmonic), slope);
			if (harmonic > 1) {
				if ((harmonic & 1) == 0 && oddEven < 0.0f) {
					w *= (1.0f + oddEven);
				}
				else if ((harmonic & 1) == 1 && oddEven > 0.0f) {
					w *= (1.0f - oddEven);
				}
			}
			int32_t g = static_cast<int32_t>(w * 16384.0f);
			cache.hGainQ15[h] = g;
			totalWeight += g;
		}
		if (totalWeight > 32768) {
			for (int h = 0; h < 8; ++h) {
				cache.hGainQ15[h] = (cache.hGainQ15[h] * 32768) / totalWeight;
			}
		}
		cache.lastInc = phaseIncrement;
		cache.lastPw = pulseWidth;
		cache.lastWave = waveIndex;
		cache.valid = true;
	}

	uint32_t phase = *startPhase - phaseIncrement * static_cast<uint32_t>(numSamples);
	int32_t ampNow = amplitude << 1;
	int32_t ampInc = amplitudeIncrement << 1;
	int32_t* dst = bufferStart;

	for (int32_t i = 0; i < numSamples; ++i) {
		int32_t sum = 0;
		for (int h = 0; h < 8; ++h) {
			if (cache.hGainQ15[h] != 0) {
				sum += ((lookupSineQ31(phase * static_cast<uint32_t>(h + 1)) >> 16) * cache.hGainQ15[h]);
			}
		}
		writeOscSample(lshiftAndSaturate<1>(sum), dst++, applyAmplitude, ampNow, ampInc);
		phase += phaseIncrement;
	}
}

} // namespace deluge::dsp
