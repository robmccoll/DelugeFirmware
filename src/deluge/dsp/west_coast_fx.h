/*
 * West Coast / Buchla-inspired ModFX suite:
 *   1. LPG        - Vactrol Low-Pass Gate (asymmetric photoresistor envelope, LP/Combo/VCA morph)
 *   2. SPECTRAL   - Buchla 296e-style 8-band resonant spectral filter bank w/ odd/even tilt & rotation
 *   3. FREQ_SHIFT - Bode-style inharmonic frequency shifter (Hilbert allpass network + feedback)
 * Zero heap/SDRAM allocation (no modFXBuffer needed).
 */
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace deluge::dsp::westcoast {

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
// 1. LPG - Vactrol Low-Pass Gate (Buchla 292 style)
// =====================================================================
struct LpgState {
	float vactrolL{0.0f};
	float vactrolR{0.0f};
	float memDecayL{0.0f};
	float memDecayR{0.0f};
	float s1L{0.0f};
	float s2L{0.0f};
	float s1R{0.0f};
	float s2R{0.0f};
};

// offsetNorm: Mode morph (0.0 = LP only, 0.5 = Both/Combo, 1.0 = VCA only)
// depthNorm:  Gate/Sensitivity amount (how hard input/ping drives the vactrol)
// fbkNorm:    Vactrol Ring / Resonance (adds woody Buchla "plonk" & tail)
// rateNorm:   Decay speed (0.0 = sluggish dark vactrol tail, 1.0 = snappy bongo)
inline void processLpg(int32_t* interleavedLR, int32_t numFrames, LpgState& st, float offsetNorm, float depthNorm,
                       float fbkNorm, float rateNorm) {
	if (!interleavedLR || numFrames <= 0) return;

	const float mode = clampF(offsetNorm, 0.0f, 1.0f);
	const float sens = clampF(depthNorm, 0.0f, 1.0f);
	const float ring = clampF(fbkNorm, 0.0f, 1.0f);
	const float speed = clampF(rateNorm, 0.0f, 1.0f);

	// Blend weights between resonant SVF LP (combo) and pure VCA
	const float lpMix = std::clamp(1.0f - std::max(0.0f, (mode - 0.65f) * 2.85f), 0.0f, 1.0f);
	const float vcaMix = std::clamp(mode * 2.0f, 0.0f, 1.0f);

	// Asymmetric vactrol physics: fast bright rise, sluggish memory-dependent dark fall
	const float atkCoeff = 0.025f + speed * 0.14f;
	const float baseRel = 0.00018f + speed * 0.0022f;
	const float drive = 0.8f + sens * 2.6f;

	for (int32_t i = 0; i < numFrames; i++) {
		const float inL = static_cast<float>(interleavedLR[i * 2]) * kInvQ31;
		const float inR = static_cast<float>(interleavedLR[i * 2 + 1]) * kInvQ31;

		const float envInL = std::min(1.0f, std::abs(inL) * drive);
		const float envInR = std::min(1.0f, std::abs(inR) * drive);

		// Memory resistance: hard pings temporarily slow down release tail
		if (envInL > st.vactrolL) {
			st.vactrolL += atkCoeff * (envInL - st.vactrolL);
			st.memDecayL = std::max(st.memDecayL, envInL);
		}
		else {
			const float tailScale = 1.0f / (1.0f + st.memDecayL * (1.8f + ring * 2.2f));
			st.vactrolL += (baseRel * tailScale) * (envInL - st.vactrolL);
			st.memDecayL *= 0.99985f;
		}
		if (envInR > st.vactrolR) {
			st.vactrolR += atkCoeff * (envInR - st.vactrolR);
			st.memDecayR = std::max(st.memDecayR, envInR);
		}
		else {
			const float tailScale = 1.0f / (1.0f + st.memDecayR * (1.8f + ring * 2.2f));
			st.vactrolR += (baseRel * tailScale) * (envInR - st.vactrolR);
			st.memDecayR *= 0.99985f;
		}

		// Nonlinear vactrol control curves (closed = dark & silent, open = bright & full)
		const float vL = std::clamp(st.vactrolL, 0.0f, 1.0f);
		const float vR = std::clamp(st.vactrolR, 0.0f, 1.0f);
		const float effL = (1.0f - sens) + sens * vL;
		const float effR = (1.0f - sens) + sens * vR;

		// Resonant Chamberlin SVF low-pass driven by vactrol for woody Buchla ping & bite
		const float fL = std::clamp(0.018f + (effL * effL * effL) * 0.50f, 0.016f, 0.54f);
		const float fR = std::clamp(0.018f + (effR * effR * effR) * 0.50f, 0.016f, 0.54f);
		const float q = 1.15f - ring * 0.88f; // 1.15 (gentle) .. 0.27 (woody self-ringing ping)

		const float hpL = std::tanh(inL * (1.0f + ring * 0.65f)) - st.s2L - q * st.s1L;
		st.s1L = std::clamp(st.s1L + fL * hpL, -2.0f, 2.0f);
		st.s2L = std::clamp(st.s2L + fL * st.s1L, -2.0f, 2.0f);

		const float hpR = std::tanh(inR * (1.0f + ring * 0.65f)) - st.s2R - q * st.s1R;
		st.s1R = std::clamp(st.s1R + fR * hpR, -2.0f, 2.0f);
		st.s2R = std::clamp(st.s2R + fR * st.s1R, -2.0f, 2.0f);

		// Pure LP mode stays at full amplitude when open; Combo & VCA also apply vactrol gain
		const float ampL = (mode < 0.5f) ? (1.0f - vcaMix * 0.5f + vcaMix * 0.5f * effL) : effL;
		const float ampR = (mode < 0.5f) ? (1.0f - vcaMix * 0.5f + vcaMix * 0.5f * effR) : effR;

		const float outL = (st.s2L * lpMix + inL * (1.0f - lpMix)) * ampL * (1.0f + ring * 0.35f);
		const float outR = (st.s2R * lpMix + inR * (1.0f - lpMix)) * ampR * (1.0f + ring * 0.35f);

		interleavedLR[i * 2] = static_cast<int32_t>(clampF(outL) * kQ31Scale);
		interleavedLR[i * 2 + 1] = static_cast<int32_t>(clampF(outR) * kQ31Scale);
	}
}

// =====================================================================
// 2. SPECTRAL - Buchla 296e-style 8-Band Resonant Filter Bank
// =====================================================================
struct SpectralState {
	std::array<float, 8> lpL{};
	std::array<float, 8> bpL{};
	std::array<float, 8> lpR{};
	std::array<float, 8> bpR{};
	float rotPhase{0.0f};
};

// offsetNorm: Odd / Even harmonic tilt (0.0 = odd heavy, 0.5 = flat, 1.0 = even heavy)
// depthNorm:  Dry/Wet blend
// fbkNorm:    Band resonance / Q (woody formant peaks)
// rateNorm:   Slow spectral rotation / animation rate
inline void processSpectral(int32_t* interleavedLR, int32_t numFrames, SpectralState& st, float offsetNorm,
                            float depthNorm, float fbkNorm, float rateNorm) {
	if (!interleavedLR || numFrames <= 0) return;

	// Fixed musical Buchla-like band centers (Hz)
	static constexpr float kBandHz[8] = {130.0f, 240.0f, 430.0f, 760.0f, 1320.0f, 2250.0f, 3800.0f, 6200.0f};

	const float tilt = clampF(offsetNorm, 0.0f, 1.0f) * 2.0f - 1.0f; // -1 = odd, +1 = even
	const float wet = clampF(depthNorm, 0.0f, 1.0f);
	const float q = 1.0f - clampF(fbkNorm, 0.0f, 1.0f) * 0.86f; // SVF damping (lower = more resonant)
	const float rotHz = clampF(rateNorm, 0.0f, 1.0f) * 1.4f;

	float fCoeff[8];
	for (int b = 0; b < 8; b++) {
		fCoeff[b] = std::clamp(2.0f * std::sin(3.14159265f * kBandHz[b] / kSR), 0.01f, 0.88f);
	}

	for (int32_t i = 0; i < numFrames; i++) {
		const float inL = static_cast<float>(interleavedLR[i * 2]) * kInvQ31;
		const float inR = static_cast<float>(interleavedLR[i * 2 + 1]) * kInvQ31;

		float sumL = 0.0f;
		float sumR = 0.0f;
		for (int b = 0; b < 8; b++) {
			// Alternate stereo spread + odd/even tilt
			const bool isEven = ((b & 1) == 1);
			const float tiltGain = isEven ? std::clamp(1.0f + tilt * 0.85f, 0.05f, 1.85f)
			                              : std::clamp(1.0f - tilt * 0.85f, 0.05f, 1.85f);

			// Slow spectral sweep/rotation across bands
			const float wave = 0.65f + 0.35f * std::sin(st.rotPhase * kTwoPi + b * 0.785398f);
			const float bandGain = tiltGain * wave * 0.36f;

			// Chamberlin SVF bandpass
			const float f = fCoeff[b];
			const float hpL = inL - st.lpL[b] - q * st.bpL[b];
			st.bpL[b] = clampF(st.bpL[b] + f * hpL, -4.0f, 4.0f);
			st.lpL[b] = clampF(st.lpL[b] + f * st.bpL[b], -4.0f, 4.0f);

			const float hpR = inR - st.lpR[b] - q * st.bpR[b];
			st.bpR[b] = clampF(st.bpR[b] + f * hpR, -4.0f, 4.0f);
			st.lpR[b] = clampF(st.lpR[b] + f * st.bpR[b], -4.0f, 4.0f);

			// Subtle stereo alternation between L/R band weights
			const float wL = isEven ? 0.62f : 1.15f;
			const float wR = isEven ? 1.15f : 0.62f;
			sumL += st.bpL[b] * bandGain * wL;
			sumR += st.bpR[b] * bandGain * wR;
		}

		st.rotPhase += rotHz / kSR;
		if (st.rotPhase >= 1.0f) st.rotPhase -= 1.0f;

		const float wetL = std::tanh(sumL * (1.2f + clampF(fbkNorm, 0.0f, 1.0f) * 0.8f));
		const float wetR = std::tanh(sumR * (1.2f + clampF(fbkNorm, 0.0f, 1.0f) * 0.8f));

		interleavedLR[i * 2] = static_cast<int32_t>(clampF(inL * (1.0f - wet) + wetL * wet) * kQ31Scale);
		interleavedLR[i * 2 + 1] = static_cast<int32_t>(clampF(inR * (1.0f - wet) + wetR * wet) * kQ31Scale);
	}
}

// =====================================================================
// 3. FREQ_SHIFT - Bode-style Inharmonic Frequency Shifter (Hilbert)
// =====================================================================
struct FreqShiftState {
	// 4th-order allpass pair per channel (classic Niemitalo/Olli Hilbert coefficients)
	float aX1L[4]{}, aX2L[4]{}, aY1L[4]{}, aY2L[4]{};
	float bX1L[4]{}, bX2L[4]{}, bY1L[4]{}, bY2L[4]{};
	float aX1R[4]{}, aX2R[4]{}, aY1R[4]{}, aY2R[4]{};
	float bX1R[4]{}, bX2R[4]{}, bY1R[4]{}, bY2R[4]{};
	float delayA_L{0.0f};
	float delayA_R{0.0f};
	float fbL{0.0f};
	float fbR{0.0f};
	float phaseL{0.0f};
	float phaseR{0.0f};
};

// offsetNorm: Through-zero shift direction/range (0.5 = 0 Hz, 0.0 = -450 Hz, 1.0 = +450 Hz)
// depthNorm:  Dry/Wet blend
// fbkNorm:    Feedback (creates metallic spiral Barberpole drones)
// rateNorm:   Stereo spread (detunes R channel opposite/offset from L)
inline void processFreqShift(int32_t* interleavedLR, int32_t numFrames, FreqShiftState& st, float offsetNorm,
                             float depthNorm, float fbkNorm, float rateNorm) {
	if (!interleavedLR || numFrames <= 0) return;

	static constexpr float kCoeffA[4] = {0.6923878f, 0.9360654322959f, 0.9882295226860f, 0.9987488452737f};
	static constexpr float kCoeffB[4] = {0.4021921162426f, 0.8561710882420f, 0.9722909545651f, 0.9952884791278f};

	const float shiftBaseHz = (clampF(offsetNorm, 0.0f, 1.0f) * 2.0f - 1.0f) * 450.0f;
	const float wet = clampF(depthNorm, 0.0f, 1.0f);
	const float fbk = clampF(fbkNorm, 0.0f, 1.0f) * 0.72f;
	const float spread = clampF(rateNorm, 0.0f, 1.0f);

	const float shiftHzL = shiftBaseHz;
	const float shiftHzR = shiftBaseHz * (1.0f - spread * 2.0f); // 0=mono shift, 0.5=L shifted/R zero, 1=opposite

	auto apStep = [](float x, float c, float& x1, float& x2, float& y1, float& y2) -> float {
		const float y = c * c * (x + y2) - x2;
		x2 = x1;
		x1 = x;
		y2 = y1;
		y1 = y;
		return y;
	};

	for (int32_t i = 0; i < numFrames; i++) {
		const float dryL = static_cast<float>(interleavedLR[i * 2]) * kInvQ31;
		const float dryR = static_cast<float>(interleavedLR[i * 2 + 1]) * kInvQ31;

		const float inL = clampF(dryL + st.fbL * fbk, -1.5f, 1.5f);
		const float inR = clampF(dryR + st.fbR * fbk, -1.5f, 1.5f);

		float xAL = inL, xBL = inL;
		float xAR = inR, xBR = inR;
		for (int s = 0; s < 4; s++) {
			xAL = apStep(xAL, kCoeffA[s], st.aX1L[s], st.aX2L[s], st.aY1L[s], st.aY2L[s]);
			xBL = apStep(xBL, kCoeffB[s], st.bX1L[s], st.bX2L[s], st.bY1L[s], st.bY2L[s]);
			xAR = apStep(xAR, kCoeffA[s], st.aX1R[s], st.aX2R[s], st.aY1R[s], st.aY2R[s]);
			xBR = apStep(xBR, kCoeffB[s], st.bX1R[s], st.bX2R[s], st.bY1R[s], st.bY2R[s]);
		}

		// 1-sample alignment on branch A gives ~90° quadrature over audio band
		const float iL = st.delayA_L;
		st.delayA_L = xAL;
		const float qL = xBL;

		const float iR = st.delayA_R;
		st.delayA_R = xAR;
		const float qR = xBR;

		const float cL = std::cos(st.phaseL * kTwoPi);
		const float sL = std::sin(st.phaseL * kTwoPi);
		const float cR = std::cos(st.phaseR * kTwoPi);
		const float sR = std::sin(st.phaseR * kTwoPi);

		const float shiftedL = iL * cL - qL * sL;
		const float shiftedR = iR * cR - qR * sR;

		st.fbL = std::tanh(shiftedL);
		st.fbR = std::tanh(shiftedR);

		st.phaseL += shiftHzL / kSR;
		if (st.phaseL >= 1.0f) st.phaseL -= 1.0f;
		if (st.phaseL < 0.0f) st.phaseL += 1.0f;

		st.phaseR += shiftHzR / kSR;
		if (st.phaseR >= 1.0f) st.phaseR -= 1.0f;
		if (st.phaseR < 0.0f) st.phaseR += 1.0f;

		interleavedLR[i * 2] = static_cast<int32_t>(clampF(dryL * (1.0f - wet) + st.fbL * wet) * kQ31Scale);
		interleavedLR[i * 2 + 1] = static_cast<int32_t>(clampF(dryR * (1.0f - wet) + st.fbR * wet) * kQ31Scale);
	}
}

} // namespace deluge::dsp::westcoast
