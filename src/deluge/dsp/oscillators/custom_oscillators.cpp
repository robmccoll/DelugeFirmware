#include "util/functions.h"
#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif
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
	// LOCAL_OSC_A/B_WAVE_INDEX is hybrid: getFinalParameterValueHybrid() outputs [-2^30 .. +2^30]
	return std::clamp((static_cast<float>(v) + 1073741824.0f) / 2147483648.0f, 0.0f, 1.0f);
}

inline float pulseWidthToUnit(uint32_t pw) {
	// LOCAL_OSC_A/B_PHASE_WIDTH is half-precision hybrid: after lshiftAndSaturate<1>, unmodulated pw spans [0 .. 2^31-1]
	return std::clamp(static_cast<float>(static_cast<int32_t>(pw)) * (1.0f / 2147483647.0f), 0.0f, 1.0f);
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
	int32_t dcLp = 0;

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
		// Center excitation burst to prevent residual DC on short high-register delay lines
		dcLp += (sample - dcLp) >> 3;
		sample -= dcLp;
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
				sideSum += static_cast<int32_t>(p[k] - 2147483648u) >> 3;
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
	uint32_t pwThresh = static_cast<uint32_t>(sym * 4294967040.0f);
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
			// Saw -> Square/PWM (DC-compensated and peak-normalized for extreme pulse widths)
			float biasNorm = 2.0f * sym - 1.0f;
			int32_t dcBias = static_cast<int32_t>(biasNorm * static_cast<float>(0x3FFFFFFF));
			float invPeak = 1.0f / (1.0f + std::fabs(biasNorm));
			sA = (static_cast<int32_t>(phase - 0x80000000u) - polyBlepQ31(phase, phaseIncrement, invInc)) >> 1;
			int32_t sq = (phase < pwThresh) ? 0x3FFFFFFF : -0x3FFFFFFF;
			sq += (polyBlepQ31(phase, phaseIncrement, invInc) >> 1);
			sq -= (polyBlepQ31(phase - pwThresh, phaseIncrement, invInc) >> 1);
			sB = static_cast<int32_t>(static_cast<float>(sq - dcBias) * invPeak);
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

void renderPhaseDistortion(uint32_t* startPhase, int32_t amplitude, int32_t* bufferStart, int32_t numSamples,
                           uint32_t phaseIncrement, uint32_t pulseWidth, int32_t waveIndex, bool applyAmplitude,
                           int32_t amplitudeIncrement) {
	// Casio CZ-inspired Phase Distortion
	// pulseWidth -> distortion depth (0 = pure sine, 1 = maximum harmonic warp)
	// waveIndex  -> shape mode: 0 = Saw, 0.33 = Square, 0.66 = Narrow Pulse, 1.0 = Resonant
	float depth = pulseWidthToUnit(pulseWidth);
	float mode = paramSignedToUnit(waveIndex);

	// Piecewise knee in [0.04, 0.5] for Saw/Square/Pulse
	float knee = 0.5f - depth * 0.46f;
	uint32_t kneeU32 = static_cast<uint32_t>(knee * 4294967040.0f);
	float resMult = 1.0f + depth * 7.0f;

	uint32_t phase = *startPhase - phaseIncrement * static_cast<uint32_t>(numSamples);
	int32_t ampNow = amplitude << 1;
	int32_t ampInc = amplitudeIncrement << 1;
	int32_t* dst = bufferStart;

	for (int32_t i = 0; i < numSamples; ++i) {
		float pNorm = static_cast<float>(phase) / 4294967296.0f;
		int32_t out = 0;

		if (mode < 0.333f) {
			// Saw <-> Square blend
			float b = mode * 3.0f;
			// Saw warp: compress [0, knee] -> [0, 0.5], expand [knee, 1] -> [0.5, 1]
			float pSaw = (pNorm < knee) ? (pNorm * (0.5f / knee)) : (0.5f + (pNorm - knee) * (0.5f / (1.0f - knee)));
			// Square warp: compress both halves symmetrically
			float halfP = (pNorm < 0.5f) ? pNorm : (pNorm - 0.5f);
			float k2 = std::max(0.02f, knee * 0.5f);
			float pSqHalf = (halfP < k2) ? (halfP * (0.5f / k2)) : 0.5f;
			float pSq = (pNorm < 0.5f) ? pSqHalf : (0.5f + pSqHalf);

			float pWarp = pSaw * (1.0f - b) + pSq * b;
			uint32_t warped = static_cast<uint32_t>(std::clamp(pWarp, 0.0f, 1.0f) * 4294967040.0f);
			// Cosine wave starting at -1..+1 (0x40000000 offset)
			out = -lookupSineQ31(warped + 0x40000000u) >> 1;
		}
		else if (mode < 0.666f) {
			// Square <-> Narrow Pulse blend
			float b = (mode - 0.333f) * 3.0f;
			float halfP = (pNorm < 0.5f) ? pNorm : (pNorm - 0.5f);
			float k2 = std::max(0.02f, knee * 0.5f);
			float pSqHalf = (halfP < k2) ? (halfP * (0.5f / k2)) : 0.5f;
			float pSq = (pNorm < 0.5f) ? pSqHalf : (0.5f + pSqHalf);

			float pPulse = (phase < kneeU32) ? (pNorm / knee) : 1.0f;
			float pWarp = std::clamp(pSq * (1.0f - b) + pPulse * b, 0.0f, 1.0f);
			uint32_t warped = static_cast<uint32_t>(pWarp * 4294967040.0f);
			int32_t raw = -lookupSineQ31(warped + 0x40000000u) >> 1;
			// Analytic DC compensation for narrow pulse resting at -cos(2*pi) = -1 over (1 - knee)
			float pulseDC = (1.0f - knee) * b;
			int32_t dcCorr = static_cast<int32_t>(pulseDC * static_cast<float>(0x3FFFFFFF));
			out = raw + dcCorr;
		}
		else {
			// Narrow Pulse <-> CZ Resonant Synced Windowed Carrier
			float b = (mode - 0.666f) * 3.0f;
			float pPulse = (phase < kneeU32) ? std::clamp(pNorm / knee, 0.0f, 1.0f) : 1.0f;
			int32_t pulseOut = -lookupSineQ31(static_cast<uint32_t>(pPulse * 4294967040.0f) + 0x40000000u) >> 1;

			float resCycles = pNorm * resMult;
			resCycles -= std::floor(resCycles);
			uint32_t resPhase = static_cast<uint32_t>(std::clamp(resCycles, 0.0f, 1.0f) * 4294967040.0f);
			int32_t carrier = lookupSineQ31(resPhase + 0x40000000u) >> 1;
			// Window: (1 - pNorm) inverted ramp so carrier decays cleanly to zero at cycle wrap
			int32_t winQ15 = static_cast<int32_t>((1.0f - pNorm) * 32767.0f);
			int32_t resOut = ((carrier >> 15) * winQ15);

			int32_t bQ15 = static_cast<int32_t>(b * 32767.0f);
			out = ((pulseOut >> 15) * (32767 - bQ15)) + ((resOut >> 15) * bQ15);
		}

		writeOscSample(lshiftAndSaturate<1>(out), dst++, applyAmplitude, ampNow, ampInc);
		phase += phaseIncrement;
	}
}

void renderWavefolder(uint32_t* startPhase, int32_t amplitude, int32_t* bufferStart, int32_t numSamples,
                      uint32_t phaseIncrement, uint32_t pulseWidth, int32_t waveIndex, bool applyAmplitude,
                      int32_t amplitudeIncrement) {
	// West Coast Sine-core Wavefolder using lookupSineQ31 as trigonometric folder
	// waveIndex  -> Fold drive (1.0x .. 6.5x)
	// pulseWidth -> Symmetry / DC bias (-0.5 .. +0.5 of a fold cycle)
	float drive = 1.0f + paramSignedToUnit(waveIndex) * 5.5f;
	float symBias = (pulseWidthToUnit(pulseWidth) - 0.5f) * 0.9f;

	// Scale so drive=1.0 maps [-1, +1] -> [-0.25, +0.25] of sine cycle (clean sine)
	int32_t driveQ12 = static_cast<int32_t>((drive * 0.25f) * 4096.0f);
	int32_t biasPhase = static_cast<int32_t>(symBias * 1073741824.0f);

	// Compute exact cycle DC offset (16-point average over 1 sine cycle) so non-zero symmetry stays centered
	int64_t dcSum = 0;
	if (biasPhase != 0) {
		for (uint32_t k = 0; k < 16u; ++k) {
			int32_t coreK = lookupSineQ31(k << 28) >> 12;
			uint32_t fPhaseK = static_cast<uint32_t>(static_cast<int64_t>(coreK) * driveQ12) + static_cast<uint32_t>(biasPhase);
			dcSum += lookupSineQ31(fPhaseK);
		}
	}
	int32_t dcOffset = static_cast<int32_t>(dcSum >> 4);

	uint32_t phase = *startPhase - phaseIncrement * static_cast<uint32_t>(numSamples);
	int32_t ampNow = amplitude << 1;
	int32_t ampInc = amplitudeIncrement << 1;
	int32_t* dst = bufferStart;

	for (int32_t i = 0; i < numSamples; ++i) {
		int32_t core = lookupSineQ31(phase) >> 12; // [-524288, +524287]
		uint32_t foldedPhase = static_cast<uint32_t>(static_cast<int64_t>(core) * driveQ12) + static_cast<uint32_t>(biasPhase);
		int64_t centered = static_cast<int64_t>(lookupSineQ31(foldedPhase)) - static_cast<int64_t>(dcOffset);
		int32_t folded = static_cast<int32_t>(std::clamp<int64_t>(centered, -2147483647LL, 2147483647LL));
		writeOscSample(folded, dst++, applyAmplitude, ampNow, ampInc);
		phase += phaseIncrement;
	}
}

void ModalState::excite(uint8_t velocity, uint32_t seed) {
	uint32_t rng = seed ? seed : 0xDEADBEEFu;
	float vel = 0.25f + 0.75f * (static_cast<float>(velocity) / 127.0f);
	// Mode excitation amplitudes roll off slightly for higher modes + tiny seed jitter
	static constexpr float kBaseAmp[kNumModes] = {0.42f, 0.30f, 0.22f, 0.16f, 0.12f, 0.08f};
	for (int m = 0; m < kNumModes; ++m) {
		rng ^= rng << 13;
		rng ^= rng >> 17;
		rng ^= rng << 5;
		float jitter = 0.85f + 0.30f * (static_cast<float>(rng & 0xFFFFu) / 65536.0f);
		x[m] = kBaseAmp[m] * vel * jitter;
		y[m] = 0.0f;
	}
}

void renderModalOsc(ModalState* state, int32_t amplitude, int32_t* bufferStart, int32_t numSamples,
                    uint32_t phaseIncrement, uint32_t pulseWidth, int32_t waveIndex, bool applyAmplitude,
                    int32_t amplitudeIncrement) {
	if (!state || phaseIncrement == 0) {
		return;
	}

	// 6 coupled-form quadrature modes
	// pulseWidth -> Material / inharmonicity: 0=Wood/Marimba, 0.5=Bell, 1.0=Metallic Plate
	// waveIndex  -> Decay time: 0=Short dry hit, 1.0=Long resonant chime
	static constexpr float kHarmonic[ModalState::kNumModes] = {1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f};
	static constexpr float kBell[ModalState::kNumModes] = {1.0f, 2.0f, 2.756f, 3.89f, 5.404f, 6.90f};
	static constexpr float kPlate[ModalState::kNumModes] = {1.0f, 1.58f, 2.31f, 3.17f, 4.42f, 5.89f};

	float mat = pulseWidthToUnit(pulseWidth);
	float decayParam = paramSignedToUnit(waveIndex);
	// Base per-sample pole radius for mode 0 (~0.9992 short .. ~0.99994 long)
	float baseTau = 1200.0f + decayParam * decayParam * 38000.0f;

	float f0Rad = (static_cast<float>(phaseIncrement) / 4294967296.0f) * 6.283185307f;
	float rc[ModalState::kNumModes];
	float rs[ModalState::kNumModes];
	bool active[ModalState::kNumModes];

	for (int m = 0; m < ModalState::kNumModes; ++m) {
		float ratio;
		if (mat < 0.5f) {
			float t = mat * 2.0f;
			ratio = kHarmonic[m] * (1.0f - t) + kBell[m] * t;
		}
		else {
			float t = (mat - 0.5f) * 2.0f;
			ratio = kBell[m] * (1.0f - t) + kPlate[m] * t;
		}
		float omega = f0Rad * ratio;
		if (omega >= 2.85f) { // Mute modes near/above Nyquist
			active[m] = false;
			rc[m] = 0.0f;
			rs[m] = 0.0f;
			continue;
		}
		active[m] = true;
		// Higher modes decay faster (natural physical damping)
		float modeTau = baseTau / (1.0f + static_cast<float>(m) * 0.55f);
		float r = std::exp(-1.0f / modeTau);
		rc[m] = r * std::cos(omega);
		rs[m] = r * std::sin(omega);
	}

	int32_t ampNow = amplitude << 1;
	int32_t ampInc = amplitudeIncrement << 1;
	int32_t* dst = bufferStart;

#if defined(__ARM_NEON)
	for (int32_t i = 0; i < numSamples; ++i) {
		float sum = 0.0f;
		int m = 0;
		if (active[0] && active[1] && active[2] && active[3]) {
			float32x4_t vx = vld1q_f32(&state->x[0]);
			float32x4_t vy = vld1q_f32(&state->y[0]);
			float32x4_t vrc = vld1q_f32(&rc[0]);
			float32x4_t vrs = vld1q_f32(&rs[0]);
			float32x4_t vnx = vmlsq_f32(vmulq_f32(vx, vrc), vy, vrs);
			float32x4_t vny = vmlaq_f32(vmulq_f32(vx, vrs), vy, vrc);
			vst1q_f32(&state->x[0], vnx);
			vst1q_f32(&state->y[0], vny);
			float32x2_t vPair = vadd_f32(vget_low_f32(vny), vget_high_f32(vny));
			sum = vget_lane_f32(vpadd_f32(vPair, vPair), 0);
			m = 4;
		}
		for (; m < ModalState::kNumModes; ++m) {
			if (!active[m]) {
				continue;
			}
			float x = state->x[m];
			float y = state->y[m];
			float nx = x * rc[m] - y * rs[m];
			float ny = x * rs[m] + y * rc[m];
			state->x[m] = nx;
			state->y[m] = ny;
			sum += ny;
		}
		int32_t q31 = static_cast<int32_t>(std::clamp(sum * 1600000000.0f, -2147483000.0f, 2147483000.0f));
		writeOscSample(q31, dst++, applyAmplitude, ampNow, ampInc);
	}
#else
	for (int32_t i = 0; i < numSamples; ++i) {
		float sum = 0.0f;
		for (int m = 0; m < ModalState::kNumModes; ++m) {
			if (!active[m]) {
				continue;
			}
			float x = state->x[m];
			float y = state->y[m];
			float nx = x * rc[m] - y * rs[m];
			float ny = x * rs[m] + y * rc[m];
			state->x[m] = nx;
			state->y[m] = ny;
			sum += ny;
		}
		int32_t q31 = static_cast<int32_t>(std::clamp(sum * 1600000000.0f, -2147483000.0f, 2147483000.0f));
		writeOscSample(q31, dst++, applyAmplitude, ampNow, ampInc);
	}
#endif
}

void GranularState::init(uint8_t velocity, uint32_t seed) {
	rng = seed ? seed : 0xCAFE1234u;
	float velScale = 0.55f + 0.45f * (static_cast<float>(velocity) / 127.0f);

	// Synthesize an evolving 1024-sample wavetable cloud source:
	// morphs smoothly across harmonics, FM-like partials, and subtle air shimmer
	for (uint16_t i = 0; i < kSourceLen; ++i) {
		float pos = static_cast<float>(i) / static_cast<float>(kSourceLen); // 0..1
		float theta = pos * 6.283185307f;
		float f1 = std::sin(theta * 4.0f);
		float f2 = std::sin(theta * 8.0f + 0.7f * std::sin(theta * 2.0f)) * (0.3f + 0.5f * pos);
		float f3 = std::sin(theta * 12.0f + 1.1f * pos) * (0.15f + 0.45f * std::sin(pos * 3.14159265f));
		float f4 = std::sin(theta * 20.0f) * (0.25f * pos * pos);
		rng ^= rng << 13;
		rng ^= rng >> 17;
		rng ^= rng << 5;
		float air = (static_cast<float>(static_cast<int16_t>(rng >> 16)) / 32768.0f) * 0.04f;
		float val = (f1 * 0.45f + f2 * 0.30f + f3 * 0.25f + f4 * 0.20f + air) * velScale;
		source[i] = static_cast<int16_t>(std::clamp(val * 26000.0f, -32767.0f, 32767.0f));
	}

	for (int g = 0; g < kNumGrains; ++g) {
		grainPhase[g] = static_cast<float>(g) / static_cast<float>(kNumGrains);
		grainPos[g] = static_cast<float>(g * 64);
	}
}

void renderGranularOsc(GranularState* state, int32_t amplitude, int32_t* bufferStart, int32_t numSamples,
                       uint32_t phaseIncrement, uint32_t pulseWidth, int32_t waveIndex, bool applyAmplitude,
                       int32_t amplitudeIncrement) {
	if (!state || phaseIncrement == 0) {
		return;
	}

	// waveIndex  -> Scan position across the 1024-sample cloud wavetable
	// pulseWidth -> Grain size & scatter/detune (0 = tight pitched micro-grains, 1 = wide shimmering cloud)
	float scanCenter = paramSignedToUnit(waveIndex) * static_cast<float>((GranularState::kSourceLen * 3) / 4);
	float spread = pulseWidthToUnit(pulseWidth);

	// Pitch-track grain read speed relative to fundamental (4 cycles per 1024-sample source)
	float cyclesPerSec = (static_cast<float>(phaseIncrement) / 4294967296.0f);
	float baseReadInc = cyclesPerSec * 256.0f; // 1024 / 4 cycles
	// Grain window rate: ~12 Hz (tight) .. ~4 Hz (long lush grains)
	float grainEnvInc = (0.00045f - spread * 0.00030f);

	static constexpr float kGrainDetune[GranularState::kNumGrains] = {-0.018f, -0.005f, 0.006f, 0.021f};

	int32_t ampNow = amplitude << 1;
	int32_t ampInc = amplitudeIncrement << 1;
	int32_t* dst = bufferStart;

	for (int32_t i = 0; i < numSamples; ++i) {
		float sum = 0.0f;
		for (int g = 0; g < GranularState::kNumGrains; ++g) {
			float gp = state->grainPhase[g] + grainEnvInc;
			if (gp >= 1.0f) {
				gp -= 1.0f;
				state->rng ^= state->rng << 13;
				state->rng ^= state->rng >> 17;
				state->rng ^= state->rng << 5;
				float jitter = (static_cast<float>(state->rng & 0xFFFFu) / 65536.0f - 0.5f) * (24.0f + spread * 220.0f);
				state->grainPos[g] = scanCenter + jitter;
			}
			state->grainPhase[g] = gp;

			// Raised parabolic Hann-like window: 4 * p * (1 - p) in [0, 1]
			float win = 4.0f * gp * (1.0f - gp);

			float readPos = state->grainPos[g];
			// Wrap into [0, kSourceLen)
			int32_t pInt = static_cast<int32_t>(std::floor(readPos));
			float frac = readPos - static_cast<float>(pInt);
			uint16_t idx0 = static_cast<uint16_t>(pInt) & GranularState::kSourceMask;
			uint16_t idx1 = (idx0 + 1u) & GranularState::kSourceMask;
			float s0 = static_cast<float>(state->source[idx0]);
			float s1 = static_cast<float>(state->source[idx1]);
			float sample = s0 + (s1 - s0) * frac;

			sum += sample * win;
			state->grainPos[g] = readPos + baseReadInc * (1.0f + kGrainDetune[g] * (0.25f + spread * 1.5f));
		}

		// Normalize 4 overlapping grains (avg window sum ~2.0) to Q31
		int32_t q31 = static_cast<int32_t>(std::clamp(sum * 28000.0f, -2147483000.0f, 2147483000.0f));
		writeOscSample(q31, dst++, applyAmplitude, ampNow, ampInc);
	}
}

} // namespace deluge::dsp
