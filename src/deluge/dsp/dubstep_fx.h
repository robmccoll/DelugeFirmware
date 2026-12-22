/*
 * Dubstep / Riddim / Neuro ModFX suite (Cortex-A9 lean, zero per-sample transcendentals):
 *   1. OTT        - 3-band upward + downward multiband compressor (block-rate coeffs, reciprocal shaping)
 *   2. DISPERSER  - 20-stage cascaded first-order allpass phase smearer (pure MACs)
 *   3. VOWEL_COMB - Dual-peak talking formant SVF morph + stereo resonant comb (reuses modFXBuffer)
 * Zero extra heap/SDRAM allocation.
 */
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace deluge::dsp::dubstep {

constexpr float kSR = 44100.0f;
constexpr float kTwoPi = 6.28318530718f;
constexpr float kInvQ31 = 1.0f / 2147483648.0f;
constexpr float kQ31Scale = 2147483647.0f;

inline float clampF(float x, float lo = -0.999f, float hi = 0.999f) {
	if (!std::isfinite(x)) return 0.0f;
	return std::clamp(x, lo, hi);
}

// Fast rational tanh approximation (zero expf calls, smooth saturation for Cortex-A9)
inline float fastTanh(float x) {
	if (!std::isfinite(x)) return 0.0f;
	if (x > 3.0f) return 1.0f;
	if (x < -3.0f) return -1.0f;
	const float x2 = x * x;
	return x * (27.0f + x2) / (27.0f + 9.0f * x2);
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
// 1. OTT - 3-Band Upward + Downward Multiband Compressor
// =====================================================================
struct OttState {
	float lp1L{0.0f}, lp1R{0.0f};
	float lp2L{0.0f}, lp2R{0.0f};
	float envLo{0.0f}, envMid{0.0f}, envHi{0.0f};
};

// offsetNorm: Tilt / High-band emphasis (0.0 = sub heavy, 0.5 = balanced, 1.0 = glossy air)
// depthNorm:  OTT wet blend (0.0 = dry, 1.0 = full OTT squash+lift)
// fbkNorm:    Upward pull intensity (lifts quiet tails/scrapes dramatically)
// rateNorm:   Attack/Release speed (0.0 = slow glue, 1.0 = hyper-fast dubstep snap)
inline void processOtt(int32_t* interleavedLR, int32_t numFrames, OttState& st, float offsetNorm, float depthNorm,
                       float fbkNorm, float rateNorm) {
	if (!interleavedLR || numFrames <= 0) return;

	const float tilt = clampF(offsetNorm, 0.0f, 1.0f) * 2.0f - 1.0f; // -1..+1
	const float wet = clampF(depthNorm, 0.0f, 1.0f);
	const float upAmt = clampF(fbkNorm, 0.0f, 1.0f);
	const float speed = clampF(rateNorm, 0.0f, 1.0f);

	// Block-rate filter & envelope coefficients (zero per-sample math)
	constexpr float kLowAlpha = 0.025f;   // ~180 Hz split
	constexpr float kHighAlpha = 0.30f;   // ~2.5 kHz split
	const float atk = 0.008f + speed * 0.045f;
	const float rel = 0.00025f + speed * 0.0018f;

	const float gLo = std::clamp(1.0f - tilt * 0.42f, 0.50f, 1.45f);
	const float gMid = 1.05f;
	const float gHi = std::clamp(1.0f + tilt * 0.58f, 0.50f, 1.65f);

	// Branchless upward+downward OTT curve (reciprocal shaping, no powf)
	auto ottGain = [&](float env, float bandBoost) -> float {
		const float e = std::max(env, 0.002f);
		// Downward squash for loud peaks (> 0.25)
		const float down = (e > 0.25f) ? (1.0f / (1.0f + (e - 0.25f) * 3.8f)) : 1.0f;
		// Upward lift for quiet details (< 0.22)
		const float up = (e < 0.22f) ? (1.0f + upAmt * std::min((0.22f - e) * 14.0f, 3.2f)) : 1.0f;
		return std::clamp(down * up * bandBoost, 0.25f, 4.2f);
	};

	for (int32_t i = 0; i < numFrames; i++) {
		const float dryL = static_cast<float>(interleavedLR[i * 2]) * kInvQ31;
		const float dryR = static_cast<float>(interleavedLR[i * 2 + 1]) * kInvQ31;

		// 3-band crossover (low / mid / high)
		st.lp1L += kLowAlpha * (dryL - st.lp1L);
		st.lp1R += kLowAlpha * (dryR - st.lp1R);
		st.lp2L += kHighAlpha * (dryL - st.lp2L);
		st.lp2R += kHighAlpha * (dryR - st.lp2R);

		const float loL = st.lp1L, loR = st.lp1R;
		const float midL = st.lp2L - st.lp1L, midR = st.lp2R - st.lp1R;
		const float hiL = dryL - st.lp2L, hiR = dryR - st.lp2R;

		const float pLo = std::max(std::abs(loL), std::abs(loR));
		const float pMid = std::max(std::abs(midL), std::abs(midR));
		const float pHi = std::max(std::abs(hiL), std::abs(hiR));

		st.envLo += ((pLo > st.envLo) ? atk : rel) * (pLo - st.envLo);
		st.envMid += ((pMid > st.envMid) ? atk : rel) * (pMid - st.envMid);
		st.envHi += ((pHi > st.envHi) ? atk : rel) * (pHi - st.envHi);

		const float gnLo = ottGain(st.envLo, gLo);
		const float gnMid = ottGain(st.envMid, gMid);
		const float gnHi = ottGain(st.envHi, gHi);

		const float wetL = fastTanh((loL * gnLo + midL * gnMid + hiL * gnHi) * 0.92f);
		const float wetR = fastTanh((loR * gnLo + midR * gnMid + hiR * gnHi) * 0.92f);

		interleavedLR[i * 2] = static_cast<int32_t>(clampF(dryL * (1.0f - wet) + wetL * wet) * kQ31Scale);
		interleavedLR[i * 2 + 1] = static_cast<int32_t>(clampF(dryR * (1.0f - wet) + wetR * wet) * kQ31Scale);
	}
}

// =====================================================================
// 2. DISPERSER - 20-Stage Allpass Phase Smearer (Pure MACs)
// =====================================================================
struct DisperserState {
	static constexpr int kStages = 20;
	float zL[kStages]{};
	float zR[kStages]{};
	float curAL{0.52f};
	float curAR{0.52f};
	bool init{false};
};

// offsetNorm: Allpass center frequency (low-end liquid laser -> high crisp chirp)
// depthNorm:  Dry/Wet blend
// fbkNorm:    Active stage count / smear intensity (4..20 stages)
// rateNorm:   Stereo offset (detunes R allpass coeff for wide laser smear)
inline void processDisperser(int32_t* interleavedLR, int32_t numFrames, DisperserState& st, float offsetNorm,
                             float depthNorm, float fbkNorm, float rateNorm) {
	if (!interleavedLR || numFrames <= 0) return;

	const float freqNorm = clampF(offsetNorm, 0.0f, 1.0f);
	const float wet = clampF(depthNorm, 0.0f, 1.0f);
	const int32_t stages =
	    std::clamp<int32_t>(4 + static_cast<int32_t>(clampF(fbkNorm, 0.0f, 1.0f) * 16.0f), 4, DisperserState::kStages);
	const float spread = clampF(rateNorm, 0.0f, 1.0f) * 0.14f;

	// Block-rate first-order allpass coefficients (a = (1 - w)/(1 + w), mapped directly)
	const float aL = std::clamp(0.88f - freqNorm * 0.72f, 0.08f, 0.92f);
	const float aR = std::clamp(aL + spread * ((freqNorm > 0.5f) ? -1.0f : 1.0f), 0.08f, 0.92f);

	constexpr float kSmooth = 0.004f; // ~5.6 ms de-click smoothing
	if (!st.init) {
		st.curAL = aL;
		st.curAR = aR;
		st.init = true;
	}

	for (int32_t i = 0; i < numFrames; i++) {
		const float dryL = static_cast<float>(interleavedLR[i * 2]) * kInvQ31;
		const float dryR = static_cast<float>(interleavedLR[i * 2 + 1]) * kInvQ31;

		st.curAL += kSmooth * (aL - st.curAL);
		st.curAR += kSmooth * (aR - st.curAR);
		const float cL = st.curAL;
		const float cR = st.curAR;

		float xL = dryL;
		float xR = dryR;
		for (int32_t s = 0; s < stages; s++) {
			const float yL = cL * xL + st.zL[s];
			st.zL[s] = xL - cL * yL;
			xL = yL;

			const float yR = cR * xR + st.zR[s];
			st.zR[s] = xR - cR * yR;
			xR = yR;
		}

		// Tiny soft-clip to keep smeared peak crest factors safe
		const float outL = dryL * (1.0f - wet) + fastTanh(xL) * wet;
		const float outR = dryR * (1.0f - wet) + fastTanh(xR) * wet;

		interleavedLR[i * 2] = static_cast<int32_t>(clampF(outL) * kQ31Scale);
		interleavedLR[i * 2 + 1] = static_cast<int32_t>(clampF(outR) * kQ31Scale);
	}
}

// =====================================================================
// 3. VOWEL_COMB - Dual-Peak Talking Formant SVF + Stereo Resonant Comb
// =====================================================================
struct VowelCombState {
	int32_t writePos{0};
	float lp1L{0.0f}, bp1L{0.0f}, lp2L{0.0f}, bp2L{0.0f};
	float lp1R{0.0f}, bp1R{0.0f}, lp2R{0.0f}, bp2R{0.0f};
	float wubPhase{0.0f};
};

// offsetNorm: Vowel morph (0.0=OO/YOI, 0.33=AA/YAH, 0.66=AE/WOW, 1.0=EE)
// depthNorm:  Dry/Wet blend
// fbkNorm:    Comb resonance / metallic growl intensity
// rateNorm:   Auto-wub sweep speed (0.0 = static manual vowel, 1.0 = fast dubstep wub)
inline void processVowelComb(int32_t* interleavedLR, int32_t numFrames, float* ringL, float* ringR, int32_t ringSize,
                             VowelCombState& st, float offsetNorm, float depthNorm, float fbkNorm, float rateNorm) {
	if (!interleavedLR || numFrames <= 0 || !ringL || !ringR || ringSize < 512) return;

	const float baseMorph = clampF(offsetNorm, 0.0f, 1.0f);
	const float wet = clampF(depthNorm, 0.0f, 1.0f);
	const float res = clampF(fbkNorm, 0.0f, 1.0f);
	const float wubHz = clampF(rateNorm, 0.0f, 1.0f) * 6.5f;

	// 4 talking vowel formant pairs (F1, F2) in normalized SVF frequency coefficients
	static constexpr float kF1[4] = {0.048f, 0.110f, 0.095f, 0.042f}; // OO, AA, AE, EE
	static constexpr float kF2[4] = {0.130f, 0.185f, 0.285f, 0.380f};
	const float q = 0.26f - res * 0.14f; // sharper talking formants with higher feedback
	const float combFb = res * 0.78f;

	auto readTap = [&](const float* buf, float delaySamp) -> float {
		float idx = static_cast<float>(st.writePos) - delaySamp;
		while (idx < 0.0f) idx += static_cast<float>(ringSize);
		while (idx >= static_cast<float>(ringSize)) idx -= static_cast<float>(ringSize);
		int32_t i0 = static_cast<int32_t>(idx);
		int32_t i1 = (i0 + 1) % ringSize;
		float frac = idx - static_cast<float>(i0);
		return buf[i0] + (buf[i1] - buf[i0]) * frac;
	};

	const float wubInc = wubHz / kSR;

	for (int32_t i = 0; i < numFrames; i++) {
		const float dryL = static_cast<float>(interleavedLR[i * 2]) * kInvQ31;
		const float dryR = static_cast<float>(interleavedLR[i * 2 + 1]) * kInvQ31;

		// Triangle LFO when rate > 0 (zero sinf!)
		float tri = (st.wubPhase < 0.5f) ? (st.wubPhase * 2.0f) : (2.0f - st.wubPhase * 2.0f);
		float morph = (wubHz > 0.02f) ? std::clamp(baseMorph * 0.45f + tri * 0.75f, 0.0f, 1.0f) : baseMorph;

		float scaled = morph * 3.0f;
		int32_t idx = std::clamp<int32_t>(static_cast<int32_t>(scaled), 0, 2);
		float frac = scaled - static_cast<float>(idx);
		const float f1 = kF1[idx] + (kF1[idx + 1] - kF1[idx]) * frac;
		const float f2 = kF2[idx] + (kF2[idx + 1] - kF2[idx]) * frac;

		// Slight L/R comb pitch offset for savage stereo growl width
		const float combDelayL = 110.0f + morph * 210.0f;
		const float combDelayR = 118.0f + morph * 224.0f;
		const float cL = readTap(ringL, combDelayL);
		const float cR = readTap(ringR, combDelayR);

		ringL[st.writePos] = fastTanh(dryL + cL * combFb);
		ringR[st.writePos] = fastTanh(dryR + cR * combFb);
		st.writePos = (st.writePos + 1) % ringSize;

		const float excL = dryL * 0.55f + cL * 0.65f;
		const float excR = dryR * 0.55f + cR * 0.65f;

		// Dual parallel resonant SVF formants
		float hp1L = excL - st.lp1L - q * st.bp1L;
		st.bp1L = clampF(st.bp1L + f1 * hp1L, -4.0f, 4.0f);
		st.lp1L = clampF(st.lp1L + f1 * st.bp1L, -4.0f, 4.0f);
		float hp2L = excL - st.lp2L - q * st.bp2L;
		st.bp2L = clampF(st.bp2L + f2 * hp2L, -4.0f, 4.0f);
		st.lp2L = clampF(st.lp2L + f2 * st.bp2L, -4.0f, 4.0f);

		float hp1R = excR - st.lp1R - q * st.bp1R;
		st.bp1R = clampF(st.bp1R + f1 * hp1R, -4.0f, 4.0f);
		st.lp1R = clampF(st.lp1R + f1 * st.bp1R, -4.0f, 4.0f);
		float hp2R = excR - st.lp2R - q * st.bp2R;
		st.bp2R = clampF(st.bp2R + f2 * hp2R, -4.0f, 4.0f);
		st.lp2R = clampF(st.lp2R + f2 * st.bp2R, -4.0f, 4.0f);

		const float wetL = fastTanh((st.bp1L * 0.72f + st.bp2L * 0.58f) * 1.15f);
		const float wetR = fastTanh((st.bp1R * 0.72f + st.bp2R * 0.58f) * 1.15f);

		st.wubPhase += wubInc;
		if (st.wubPhase >= 1.0f) st.wubPhase -= 1.0f;

		interleavedLR[i * 2] = static_cast<int32_t>(clampF(dryL * (1.0f - wet) + wetL * wet) * kQ31Scale);
		interleavedLR[i * 2 + 1] = static_cast<int32_t>(clampF(dryR * (1.0f - wet) + wetR * wet) * kQ31Scale);
	}
}

} // namespace deluge::dsp::dubstep
