/*
 * Ambient / Analog-inspired ModFX suite for Deluge custom firmware:
 *   1. DRIFT   - Organic slow random-walk pitch/filter/pan vintage analog slop
 *   2. BLOOM   - Slow-attack modulated ambient hall with transient auto-ducking
 *   3. CAB_SIM - Clean JC-120 / Fender Twin / Tweed tone stack + cab rolloff + optical comp
 * Zero heap/SDRAM allocation (DRIFT and BLOOM reuse existing modFXBuffer).
 */
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace deluge::dsp::ambient {

constexpr float kSR = 44100.0f;
constexpr float kTwoPi = 6.28318530718f;
constexpr float kInvQ31 = 1.0f / 2147483648.0f;
constexpr float kQ31Scale = 2147483647.0f;

inline float clampF(float x, float lo = -0.999f, float hi = 0.999f) {
	if (!std::isfinite(x)) return 0.0f;
	return std::clamp(x, lo, hi);
}

inline uint32_t xorshift32(uint32_t& s) {
	if (s == 0) s = 0x9E3779B9u;
	s ^= s << 13;
	s ^= s >> 17;
	s ^= s << 5;
	return s;
}

inline float randSigned(uint32_t& s) {
	return static_cast<float>(xorshift32(s) & 0xFFFFu) * (2.0f / 65535.0f) - 1.0f;
}

// =====================================================================
// 1. DRIFT - Organic Vintage Analog Pitch / Filter / Pan Slop
// =====================================================================
struct DriftState {
	int32_t writePos{0};
	uint32_t rng{0x5A17C0DEu};
	float driftL{0.0f};
	float driftR{0.0f};
	float driftTgtL{0.0f};
	float driftTgtR{0.0f};
	float filtDrift{0.0f};
	float filtTgt{0.0f};
	float panDrift{0.0f};
	float panTgt{0.0f};
	float lpL{0.0f};
	float lpR{0.0f};
	int32_t tick{0};
};

inline void processDrift(int32_t* interleavedLR, int32_t numFrames, float* ringL, float* ringR, int32_t ringSize,
                         DriftState& st, float offsetNorm, float depthNorm, float fbkNorm, float rateNorm) {
	if (!interleavedLR || numFrames <= 0 || !ringL || !ringR || ringSize < 512) return;

	const float width = clampF(offsetNorm, 0.0f, 1.0f);
	const float depth = clampF(depthNorm, 0.0f, 1.0f);
	const float filtAmt = clampF(fbkNorm, 0.0f, 1.0f);
	const float rate = clampF(rateNorm, 0.0f, 1.0f);

	// Period between random walk target updates (slow organic drift)
	const int32_t updateInterval = std::clamp<int32_t>(static_cast<int32_t>(18000.0f - rate * 14000.0f), 1500, 18000);
	const float slew = 0.00018f + rate * 0.0009f;
	const float maxPitchSamples = 4.0f + depth * 52.0f;
	const float baseDelay = 160.0f;

	auto readTap = [&](const float* buf, float delaySamp) -> float {
		float idx = static_cast<float>(st.writePos) - delaySamp;
		while (idx < 0.0f) idx += static_cast<float>(ringSize);
		while (idx >= static_cast<float>(ringSize)) idx -= static_cast<float>(ringSize);
		int32_t i0 = static_cast<int32_t>(idx);
		int32_t i1 = (i0 + 1) % ringSize;
		float frac = idx - static_cast<float>(i0);
		return buf[i0] + (buf[i1] - buf[i0]) * frac;
	};

	for (int32_t i = 0; i < numFrames; i++) {
		if (st.tick <= 0) {
			st.driftTgtL = randSigned(st.rng);
			st.driftTgtR = st.driftTgtL * (1.0f - width) + randSigned(st.rng) * width;
			st.filtTgt = randSigned(st.rng);
			st.panTgt = randSigned(st.rng);
			st.tick = updateInterval;
		}
		st.tick--;

		st.driftL += slew * (st.driftTgtL - st.driftL);
		st.driftR += slew * (st.driftTgtR - st.driftR);
		st.filtDrift += slew * 0.8f * (st.filtTgt - st.filtDrift);
		st.panDrift += slew * 0.6f * (st.panTgt - st.panDrift);

		const float dryL = static_cast<float>(interleavedLR[i * 2]) * kInvQ31;
		const float dryR = static_cast<float>(interleavedLR[i * 2 + 1]) * kInvQ31;

		ringL[st.writePos] = dryL;
		ringR[st.writePos] = dryR;

		const float dL = readTap(ringL, baseDelay + st.driftL * maxPitchSamples);
		const float dR = readTap(ringR, baseDelay + st.driftR * maxPitchSamples);

		// Warm 1-pole filter drift (aging capacitor feel)
		const float lpAlpha = std::clamp(0.85f - filtAmt * 0.72f + st.filtDrift * filtAmt * 0.22f, 0.05f, 0.98f);
		st.lpL += lpAlpha * (dL - st.lpL);
		st.lpR += lpAlpha * (dR - st.lpR);

		// Gentle stereo pan wander
		const float pan = st.panDrift * width * depth * 0.30f;
		const float outL = std::tanh((st.lpL * (1.0f - pan)) * (1.0f + depth * 0.18f));
		const float outR = std::tanh((st.lpR * (1.0f + pan)) * (1.0f + depth * 0.18f));

		st.writePos = (st.writePos + 1) % ringSize;

		interleavedLR[i * 2] = static_cast<int32_t>(clampF(dryL * (1.0f - depth * 0.85f) + outL * (depth * 0.85f)) * kQ31Scale);
		interleavedLR[i * 2 + 1] =
		    static_cast<int32_t>(clampF(dryR * (1.0f - depth * 0.85f) + outR * (depth * 0.85f)) * kQ31Scale);
	}
}

// =====================================================================
// 2. BLOOM - Slow-Attack Modulated Ambient Hall w/ Auto-Ducking
// =====================================================================
struct BloomState {
	int32_t writePos{0};
	float modPhase{0.0f};
	float lpL{0.0f};
	float lpR{0.0f};
	float env{0.0f};
};

inline void processBloom(int32_t* interleavedLR, int32_t numFrames, float* ringL, float* ringR, int32_t ringSize,
                         BloomState& st, float offsetNorm, float depthNorm, float fbkNorm, float rateNorm) {
	if (!interleavedLR || numFrames <= 0 || !ringL || !ringR || ringSize < 512) return;

	const float duckAmt = clampF(offsetNorm, 0.0f, 1.0f);
	const float wet = clampF(depthNorm, 0.0f, 1.0f);
	const float decay = 0.25f + clampF(fbkNorm, 0.0f, 1.0f) * 0.715f; // strictly < 0.965
	const float modHz = 0.15f + clampF(rateNorm, 0.0f, 1.0f) * 1.15f;

	// Golden ambient prime-ratio tap offsets with asymmetric L/R diffusion for wide stereo bloom
	const float scale = static_cast<float>(ringSize - 256);
	const float t0L = scale * 0.045f;
	const float t0R = scale * 0.068f;
	const float t1L = scale * 0.17f;
	const float t1R = scale * 0.21f;
	const float t2L = scale * 0.33f;
	const float t2R = scale * 0.29f;
	const float t3L = scale * 0.53f;
	const float t3R = scale * 0.61f;
	const float t4L = scale * 0.79f;
	const float t4R = scale * 0.85f;

	auto readTap = [&](const float* buf, float delaySamp) -> float {
		float idx = static_cast<float>(st.writePos) - delaySamp;
		while (idx < 0.0f) idx += static_cast<float>(ringSize);
		while (idx >= static_cast<float>(ringSize)) idx -= static_cast<float>(ringSize);
		int32_t i0 = static_cast<int32_t>(idx);
		int32_t i1 = (i0 + 1) % ringSize;
		float frac = idx - static_cast<float>(i0);
		return buf[i0] + (buf[i1] - buf[i0]) * frac;
	};

	for (int32_t i = 0; i < numFrames; i++) {
		const float dryL = static_cast<float>(interleavedLR[i * 2]) * kInvQ31;
		const float dryR = static_cast<float>(interleavedLR[i * 2 + 1]) * kInvQ31;

		// Envelope follower for transient-clear auto-ducking
		const float peak = std::max(std::abs(dryL), std::abs(dryR));
		const float envCoeff = (peak > st.env) ? 0.03f : 0.00035f;
		st.env += envCoeff * (peak - st.env);
		const float duck = std::clamp(1.0f - duckAmt * std::min(st.env * 2.2f, 0.82f), 0.18f, 1.0f);

		const float mod = std::sin(st.modPhase * kTwoPi) * 68.0f;
		const float modQ = std::cos(st.modPhase * kTwoPi) * 68.0f;

		// Read diffused asymmetric tank taps (early bloom + lush stereo cross-feed)
		const float l0 = readTap(ringL, t0L + mod * 0.35f);
		const float lA = readTap(ringL, t1L + mod);
		const float lB = readTap(ringR, t2L - modQ * 0.8f);
		const float lC = readTap(ringL, t3L + modQ);
		const float lD = readTap(ringR, t4L - mod * 0.6f);

		const float r0 = readTap(ringR, t0R - modQ * 0.35f);
		const float rA = readTap(ringR, t1R - modQ);
		const float rB = readTap(ringL, t2R + mod * 0.8f);
		const float rC = readTap(ringR, t3R - mod);
		const float rD = readTap(ringL, t4R + modQ * 0.6f);

		const float tankL = (l0 * 0.24f + lA * 0.22f + lB * 0.20f + lC * 0.18f + lD * 0.16f);
		const float tankR = (r0 * 0.24f + rA * 0.22f + rB * 0.20f + rC * 0.18f + rD * 0.16f);

		// Silky VintageVerb-style HF damping inside tank
		st.lpL += 0.38f * (tankL - st.lpL);
		st.lpR += 0.38f * (tankR - st.lpR);

		// Feed dry input + damped cross-fed tank back in
		ringL[st.writePos] = clampF(dryL * 0.85f + st.lpR * decay, -1.5f, 1.5f);
		ringR[st.writePos] = clampF(dryR * 0.85f + st.lpL * decay, -1.5f, 1.5f);

		st.modPhase += modHz / kSR;
		if (st.modPhase >= 1.0f) st.modPhase -= 1.0f;
		st.writePos = (st.writePos + 1) % ringSize;

		const float wetL = st.lpL * duck;
		const float wetR = st.lpR * duck;
		auto sLim = [](float x) -> float {
			if (!std::isfinite(x)) return 0.0f;
			const float a = std::abs(x);
			if (a <= 0.75f) return x;
			const float y = 0.75f + 0.23f * std::tanh((a - 0.75f) / 0.23f);
			return (x >= 0.0f) ? y : -y;
		};
		interleavedLR[i * 2] = static_cast<int32_t>(sLim(dryL + wetL * wet * 1.55f) * kQ31Scale);
		interleavedLR[i * 2 + 1] = static_cast<int32_t>(sLim(dryR + wetR * wet * 1.55f) * kQ31Scale);
	}
}

// =====================================================================
// 3. CAB_SIM - Clean JC-120 / Fender Twin / Tweed Amp + Cab + Opto Comp
// =====================================================================
struct CabSimState {
	float lowLpL{0.0f};
	float lowLpR{0.0f};
	float midLpL{0.0f};
	float midLpR{0.0f};
	float cabLpL{0.0f};
	float cabLpR{0.0f};
	float cabLp2L{0.0f};
	float cabLp2R{0.0f};
	float optoEnv{0.0f};
};

inline void processCabSim(int32_t* interleavedLR, int32_t numFrames, CabSimState& st, float offsetNorm,
                          float depthNorm, float fbkNorm, float rateNorm) {
	if (!interleavedLR || numFrames <= 0) return;

	const float amp = clampF(offsetNorm, 0.0f, 1.0f);   // 0=JC120, 0.5=Twin, 1=Tweed
	const float comp = clampF(depthNorm, 0.0f, 1.0f);   // optical comp + gentle preamp warmth
	const float scoop = clampF(fbkNorm, 0.0f, 1.0f);    // mid-scoop amount
	const float bright = clampF(rateNorm, 0.0f, 1.0f);  // cabinet speaker rolloff

	const float drive = 1.0f + amp * 1.6f + comp * 0.8f;
	const float lowGain = 1.05f + (amp * 0.35f);
	const float midGain = std::clamp(1.0f - scoop * 0.55f - ((amp > 0.3f && amp < 0.7f) ? 0.15f : 0.0f), 0.35f, 1.1f);
	const float highGain = 1.15f - amp * 0.35f;

	constexpr float kLowAlpha = 0.025f;  // ~180 Hz
	constexpr float kMidAlpha = 0.16f;   // ~1.2 kHz
	const float cabAlpha = std::clamp(0.18f + bright * 0.36f, 0.16f, 0.56f); // 2-pole ~1.4kHz .. ~5.0kHz speaker rolloff

	for (int32_t i = 0; i < numFrames; i++) {
		const float inL = static_cast<float>(interleavedLR[i * 2]) * kInvQ31;
		const float inR = static_cast<float>(interleavedLR[i * 2 + 1]) * kInvQ31;

		// Smooth optical leveling (slow dreamy attack/release)
		const float peak = std::max(std::abs(inL), std::abs(inR));
		const float eCoeff = (peak > st.optoEnv) ? 0.004f : 0.00025f;
		st.optoEnv += eCoeff * (peak - st.optoEnv);
		const float optoGain = 1.0f / (1.0f + comp * st.optoEnv * 2.4f);

		const float preL = std::tanh(inL * optoGain * drive);
		const float preR = std::tanh(inR * optoGain * drive);

		// 3-band tone stack
		st.lowLpL += kLowAlpha * (preL - st.lowLpL);
		st.lowLpR += kLowAlpha * (preR - st.lowLpR);
		st.midLpL += kMidAlpha * (preL - st.midLpL);
		st.midLpR += kMidAlpha * (preR - st.midLpR);

		const float lowL = st.lowLpL;
		const float lowR = st.lowLpR;
		const float midL = st.midLpL - st.lowLpL;
		const float midR = st.midLpR - st.lowLpR;
		const float hiL = preL - st.midLpL;
		const float hiR = preR - st.midLpR;

		const float stackL = lowL * lowGain + midL * midGain + hiL * highGain;
		const float stackR = lowR * lowGain + midR * midGain + hiR * highGain;

		// 2-pole (12 dB/oct) speaker cabinet low-pass rolloff
		st.cabLpL += cabAlpha * (stackL - st.cabLpL);
		st.cabLpR += cabAlpha * (stackR - st.cabLpR);
		st.cabLp2L += cabAlpha * (st.cabLpL - st.cabLp2L);
		st.cabLp2R += cabAlpha * (st.cabLpR - st.cabLp2R);

		const float makeup = 1.0f + comp * 0.45f;
		interleavedLR[i * 2] = static_cast<int32_t>(clampF(st.cabLp2L * makeup) * kQ31Scale);
		interleavedLR[i * 2 + 1] = static_cast<int32_t>(clampF(st.cabLp2R * makeup) * kQ31Scale);
	}
}

} // namespace deluge::dsp::ambient
