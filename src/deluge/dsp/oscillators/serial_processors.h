/*
 * Serial Engine 2 (Osc 1 -> Osc 2) processor modes for Deluge custom firmware.
 * All modes operate in-place on oscBuffer (containing Osc 1's output) and reuse
 * VoiceUnisonPartSource's existing serial state floats + oscPos with zero extra SDRAM.
 */
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace deluge::dsp::serial {

constexpr float kInvQ31 = 1.0f / 2147483648.0f;
constexpr float kQ31Scale = 2147483647.0f;

struct SerialState {
	uint32_t oscPos{0};
	float serialLpL{0.0f};
	float serialBpL{0.0f};
	float serialLpR{0.0f};
	float serialBpR{0.0f};
};

inline float clampFinite(float x, float lo = -0.999f, float hi = 0.999f) {
	if (!std::isfinite(x)) {
		return 0.0f;
	}
	return std::clamp(x, lo, hi);
}

// Asymmetric multi-stage sine wavefolder + bias + post-fold tilt/soft-clip.
// waveNorm [0..1]: fold drive (1x..8x)
// pwNorm [-1..1]: DC bias asymmetry (creates even harmonics; DC-cancelled)
// charNorm [-1..1]: < 0 darkens via 1-pole LP, >= 0 adds soft-clip grit
inline void processWavefold(int32_t* oscBuffer, int32_t numSamples, bool stereoBuffer, SerialState& st, float waveNorm,
                            float pwNorm, float charNorm, float wet, float wetInc) {
	const float w = std::clamp(waveNorm, 0.0f, 1.0f);
	const float p = std::clamp(pwNorm, -1.0f, 1.0f);
	const float c = std::clamp(charNorm, -1.0f, 1.0f);

	const float drive = 1.0f + 7.0f * w;
	const float bias = p * 0.75f;
	const float biasOffset = std::sin(bias);
	const float normScale = 1.0f / (1.0f + 0.15f * drive);

	const float lpAlpha = (c < 0.0f) ? std::clamp(1.0f + c * 0.92f, 0.06f, 1.0f) : 1.0f;
	const float grit = (c > 0.0f) ? (1.0f + 3.0f * c) : 1.0f;
	const float invTanhGrit = (c > 0.0f) ? (1.0f / std::tanh(grit)) : 1.0f;

	float lpL = st.serialLpL;
	float lpR = st.serialLpR;

	for (int32_t i = 0; i < numSamples; i++) {
		if (stereoBuffer) {
			const float dryL = static_cast<float>(oscBuffer[(i << 1)]) * kInvQ31;
			const float dryR = static_cast<float>(oscBuffer[(i << 1) + 1]) * kInvQ31;

			float fldL = (std::sin(dryL * drive + bias) - biasOffset) * (0.75f + 0.25f * normScale);
			float fldR = (std::sin(dryR * drive + bias) - biasOffset) * (0.75f + 0.25f * normScale);
			if (c > 0.0f) {
				fldL = std::tanh(fldL * grit) * invTanhGrit;
				fldR = std::tanh(fldR * grit) * invTanhGrit;
			}
			lpL += lpAlpha * (fldL - lpL);
			lpR += lpAlpha * (fldR - lpR);

			const float outL = clampFinite(dryL * (1.0f - wet) + lpL * wet);
			const float outR = clampFinite(dryR * (1.0f - wet) + lpR * wet);
			oscBuffer[(i << 1)] = static_cast<int32_t>(outL * kQ31Scale);
			oscBuffer[(i << 1) + 1] = static_cast<int32_t>(outR * kQ31Scale);
		}
		else {
			const float dry = static_cast<float>(oscBuffer[i]) * kInvQ31;
			float fld = (std::sin(dry * drive + bias) - biasOffset) * (0.75f + 0.25f * normScale);
			if (c > 0.0f) {
				fld = std::tanh(fld * grit) * invTanhGrit;
			}
			lpL += lpAlpha * (fld - lpL);
			const float out = clampFinite(dry * (1.0f - wet) + lpL * wet);
			oscBuffer[i] = static_cast<int32_t>(out * kQ31Scale);
		}
		wet = std::clamp(wet + wetInc, 0.0f, 1.0f);
	}

	st.serialLpL = clampFinite(lpL, -2.0f, 2.0f);
	st.serialLpR = clampFinite(lpR, -2.0f, 2.0f);
}

// Key-tracked sample-rate reducer (decimator) + bit-crusher + post-crush smoothing LP.
// waveNorm [0..1]: bit-crush depth (16-bit clean -> 2-bit crunchy)
// pwNorm [-1..1]: hold rate scale relative to Osc 2 pitch (0.25x .. 16x)
// charNorm [-1..1]: post-crush 1-pole LP smoothing (dark vintage -> raw digital)
inline void processDestroy(int32_t* oscBuffer, int32_t numSamples, bool stereoBuffer, SerialState& st,
                           uint32_t phaseIncrement, float waveNorm, float pwNorm, float charNorm, float wet,
                           float wetInc) {
	const float w = std::clamp(waveNorm, 0.0f, 1.0f);
	const float p = std::clamp(pwNorm, -1.0f, 1.0f);
	const float c = std::clamp(charNorm, -1.0f, 1.0f);

	const float bits = 15.0f - 13.0f * w;
	const float quantSteps = std::exp2(bits);
	const float invQuantSteps = 1.0f / quantSteps;

	const float rateMult = std::exp2(p * 3.0f + 1.0f); // 0.25x .. 16x
	const double incD = static_cast<double>(phaseIncrement) * static_cast<double>(rateMult);
	const uint32_t holdInc = (incD >= 4294967295.0) ? 0xFFFFFFFFu : static_cast<uint32_t>(std::max(1.0, incD));

	const float lpAlpha = std::clamp(0.06f + 0.94f * (0.5f * c + 0.5f), 0.06f, 1.0f);

	uint32_t phase = st.oscPos;
	float holdL = st.serialLpL;
	float holdR = st.serialLpR;
	float lpL = st.serialBpL;
	float lpR = st.serialBpR;

	for (int32_t i = 0; i < numSamples; i++) {
		const uint32_t prevPhase = phase;
		phase += holdInc;
		const bool sampleTrigger = (phase < prevPhase);

		if (stereoBuffer) {
			const float dryL = static_cast<float>(oscBuffer[(i << 1)]) * kInvQ31;
			const float dryR = static_cast<float>(oscBuffer[(i << 1) + 1]) * kInvQ31;

			if (sampleTrigger) {
				holdL = std::round(dryL * quantSteps) * invQuantSteps;
				holdR = std::round(dryR * quantSteps) * invQuantSteps;
			}
			lpL += lpAlpha * (holdL - lpL);
			lpR += lpAlpha * (holdR - lpR);

			const float outL = clampFinite(dryL * (1.0f - wet) + lpL * wet);
			const float outR = clampFinite(dryR * (1.0f - wet) + lpR * wet);
			oscBuffer[(i << 1)] = static_cast<int32_t>(outL * kQ31Scale);
			oscBuffer[(i << 1) + 1] = static_cast<int32_t>(outR * kQ31Scale);
		}
		else {
			const float dry = static_cast<float>(oscBuffer[i]) * kInvQ31;
			if (sampleTrigger) {
				holdL = std::round(dry * quantSteps) * invQuantSteps;
			}
			lpL += lpAlpha * (holdL - lpL);
			const float out = clampFinite(dry * (1.0f - wet) + lpL * wet);
			oscBuffer[i] = static_cast<int32_t>(out * kQ31Scale);
		}
		wet = std::clamp(wet + wetInc, 0.0f, 1.0f);
	}

	st.oscPos = phase;
	st.serialLpL = clampFinite(holdL, -2.0f, 2.0f);
	st.serialLpR = clampFinite(holdR, -2.0f, 2.0f);
	st.serialBpL = clampFinite(lpL, -2.0f, 2.0f);
	st.serialBpR = clampFinite(lpR, -2.0f, 2.0f);
}

// 4-stage all-pass phaser / audio-rate comb driven by Osc 2 phase.
// Mono: 4 cascaded all-pass stages. Stereo: 2 L + 2 R stages with quadrature sweep.
// waveNorm [0..1]: modulation depth from Osc 2 triangle carrier
// pwNorm [-1..1]: base all-pass corner coefficient bias
// charNorm [-1..1]: feedback (-0.88 .. +0.88, polarity flips hollow vs peaky)
inline void processPhaser(int32_t* oscBuffer, int32_t numSamples, bool stereoBuffer, SerialState& st,
                          uint32_t phaseIncrement, float waveNorm, float pwNorm, float charNorm, float wet,
                          float wetInc) {
	const float w = std::clamp(waveNorm, 0.0f, 1.0f);
	const float p = std::clamp(pwNorm, -1.0f, 1.0f);
	const float c = std::clamp(charNorm, -1.0f, 1.0f);

	const float baseCoeff = std::clamp(0.45f + 0.40f * p, 0.02f, 0.90f);
	const float modDepth = 0.42f * w;
	const float feedback = std::clamp(c * 0.88f, -0.88f, 0.88f);

	uint32_t phase = st.oscPos;
	float z0 = st.serialLpL;
	float z1 = st.serialBpL;
	float z2 = st.serialLpR;
	float z3 = st.serialBpR;

	auto apStep = [](float x, float& z, float a) -> float {
		const float y = -a * x + z;
		z = x + a * y;
		return y;
	};

	for (int32_t i = 0; i < numSamples; i++) {
		phase += phaseIncrement;
		// Triangle [-1..1] from uint32_t phase
		const float triL = 1.0f - 4.0f * std::abs(static_cast<float>(static_cast<int32_t>(phase)) * kInvQ31 * 0.5f);
		const float aL = std::clamp(baseCoeff + modDepth * triL, 0.01f, 0.95f);

		if (stereoBuffer) {
			const uint32_t phaseR = phase + 0x40000000u; // quadrature offset
			const float triR =
			    1.0f - 4.0f * std::abs(static_cast<float>(static_cast<int32_t>(phaseR)) * kInvQ31 * 0.5f);
			const float aR = std::clamp(baseCoeff + modDepth * triR, 0.01f, 0.95f);

			const float dryL = static_cast<float>(oscBuffer[(i << 1)]) * kInvQ31;
			const float dryR = static_cast<float>(oscBuffer[(i << 1) + 1]) * kInvQ31;

			float xL = clampFinite(dryL + feedback * z1, -1.5f, 1.5f);
			xL = apStep(xL, z0, aL);
			xL = apStep(xL, z1, aL);

			float xR = clampFinite(dryR + feedback * z3, -1.5f, 1.5f);
			xR = apStep(xR, z2, aR);
			xR = apStep(xR, z3, aR);

			const float wetL = 0.5f * (dryL + xL);
			const float wetR = 0.5f * (dryR + xR);

			oscBuffer[(i << 1)] = static_cast<int32_t>(clampFinite(dryL * (1.0f - wet) + wetL * wet) * kQ31Scale);
			oscBuffer[(i << 1) + 1] = static_cast<int32_t>(clampFinite(dryR * (1.0f - wet) + wetR * wet) * kQ31Scale);
		}
		else {
			const float dry = static_cast<float>(oscBuffer[i]) * kInvQ31;
			float x = clampFinite(dry + feedback * z3, -1.5f, 1.5f);
			x = apStep(x, z0, aL);
			x = apStep(x, z1, aL);
			x = apStep(x, z2, aL);
			x = apStep(x, z3, aL);
			const float wetS = 0.5f * (dry + x);
			oscBuffer[i] = static_cast<int32_t>(clampFinite(dry * (1.0f - wet) + wetS * wet) * kQ31Scale);
		}
		wet = std::clamp(wet + wetInc, 0.0f, 1.0f);
	}

	st.oscPos = phase;
	st.serialLpL = clampFinite(z0, -2.0f, 2.0f);
	st.serialBpL = clampFinite(z1, -2.0f, 2.0f);
	st.serialLpR = clampFinite(z2, -2.0f, 2.0f);
	st.serialBpR = clampFinite(z3, -2.0f, 2.0f);
}

} // namespace deluge::dsp::serial
