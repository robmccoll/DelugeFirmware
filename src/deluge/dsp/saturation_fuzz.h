/*
 * Multi-mode Saturation / Fuzz ModFX DSP for Deluge custom firmware.
 * Five distinct nonlinear topologies selected via Offset:
 *   0: OCTAFUZZ    - Full-wave rectifier octave-up fuzz + starved-voltage bias choke
 *   1: SLEW_DRIVE  - Op-amp slew-rate (dx/dt) limiter + warm soft clip
 *   2: XOVER_DRIVE - Sub-clean crossover (clean lows, driven/folded mids & highs)
 *   3: DEADZONE    - Class-B broken-amp zero-crossing deadzone distortion
 *   4: TUBE_SAG    - Asymmetric even-harmonic tube clipping with dynamic bias sag
 * Zero heap/SDRAM allocation; 28 bytes of state per slot.
 */
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace deluge::dsp::satfuzz {

constexpr float kInvQ31 = 1.0f / 2147483648.0f;
constexpr float kQ31Scale = 2147483647.0f;

enum class Mode : uint8_t {
	OCTAFUZZ = 0,
	SLEW_DRIVE = 1,
	XOVER_DRIVE = 2,
	DEADZONE = 3,
	TUBE_SAG = 4,
};

struct SatFuzzState {
	float lpL{0.0f};
	float lpR{0.0f};
	float stateL{0.0f};
	float stateR{0.0f};
	float dcL{0.0f};
	float dcR{0.0f};
	float env{0.0f};
};

inline Mode modeFromOffset(float offsetNorm) {
	const float o = std::isfinite(offsetNorm) ? std::clamp(offsetNorm, 0.0f, 1.0f) : 0.0f;
	if (o < 0.20f) return Mode::OCTAFUZZ;
	if (o < 0.40f) return Mode::SLEW_DRIVE;
	if (o < 0.60f) return Mode::XOVER_DRIVE;
	if (o < 0.80f) return Mode::DEADZONE;
	return Mode::TUBE_SAG;
}

inline float clampFinite(float x, float lo = -0.999f, float hi = 0.999f) {
	if (!std::isfinite(x)) return 0.0f;
	return std::clamp(x, lo, hi);
}

inline float processSample(float x, Mode mode, float drive, float param, float& st, float env) {
	switch (mode) {
	case Mode::OCTAFUZZ: {
		// Full-wave rectifier blend + starved-voltage bias choke gate
		const float rect = std::abs(x) * 2.0f - std::abs(x) * 0.35f;
		// Pre-shaper DC centering via slow high-pass state
		st += 0.02f * (rect - st);
		const float oct = rect - st;
		const float mixed = x * (1.0f - 0.55f * param) + oct * (0.45f + 0.55f * param);
		const float thresh = param * 0.08f;
		const float gated = (std::abs(x) < thresh) ? (mixed * (std::abs(x) / std::max(thresh, 1e-4f))) : mixed;
		return std::tanh(gated * drive * 1.4f);
	}
	case Mode::SLEW_DRIVE: {
		// Op-amp slew-rate limiter (exponential dx/dt curve so full knob is active on bass/mids) + soft saturation
		const float maxStep = 0.50f * std::pow(0.045f, param);
		const float driven = std::tanh(x * drive);
		const float delta = driven - st;
		st += std::clamp(delta, -maxStep, maxStep);
		return st;
	}
	case Mode::XOVER_DRIVE: {
		// Sub-clean crossover: keep lows tight, fold/fuzz only mids & highs
		const float alpha = 0.015f + param * 0.10f; // ~100 Hz .. ~800 Hz @ 44.1 kHz
		st += alpha * (x - st);
		const float low = st;
		const float high = x - st;
		const float drivenHigh = std::sin(std::clamp(high * drive * 1.1f, -6.283f, 6.283f)) * 0.65f
		                         + std::tanh(high * drive) * 0.35f;
		return low + drivenHigh;
	}
	case Mode::DEADZONE: {
		// Class-B crossover notch distortion (scaled so normal synth levels stay active across full range)
		const float dz = 0.015f + param * 0.16f;
		const float ax = std::abs(x);
		float y = 0.0f;
		if (ax > dz) {
			y = (x > 0.0f) ? (ax - dz) : -(ax - dz);
		}
		return std::tanh(y * drive * (1.25f + dz * 3.5f));
	}
	case Mode::TUBE_SAG:
	default: {
		// Asymmetric tube saturation with dynamic envelope bias sag
		const float bias = param * 0.72f * (0.35f + env * 1.6f);
		const float sagGain = drive / (1.0f + param * env * 2.4f);
		const float v = x * sagGain + bias;
		const float sat = (v >= 0.0f) ? std::tanh(v * 1.15f) : (std::tanh(v * 0.62f) * 1.12f);
		const float center = std::tanh(bias * 1.15f);
		return sat - center;
	}
	}
}

// Processes interleaved stereo int32_t buffer in place (L0, R0, L1, R1, ...).
// offsetNorm [0..1]: topology selector (5 modes)
// depthNorm  [0..1]: drive / wet amount
// fbkNorm    [0..1]: character parameter (starve / slew / crossover / deadzone / sag)
// rateNorm   [0..1]: post-saturation 1-pole LP tone (0=dark, 1=open)
inline void processStereo(int32_t* interleavedLR, int32_t numFrames, SatFuzzState& st, float offsetNorm,
                          float depthNorm, float fbkNorm, float rateNorm) {
	if (!interleavedLR || numFrames <= 0) return;

	const Mode mode = modeFromOffset(offsetNorm);
	const float depth = std::isfinite(depthNorm) ? std::clamp(depthNorm, 0.0f, 1.0f) : 0.0f;
	const float param = std::isfinite(fbkNorm) ? std::clamp(fbkNorm, 0.0f, 1.0f) : 0.0f;
	const float rate = std::isfinite(rateNorm) ? std::clamp(rateNorm, 0.0f, 1.0f) : 1.0f;

	const float drive = 1.0f + depth * 11.0f;
	// Makeup compensation keeps perceived loudness balanced across the drive sweep
	const float outComp = 1.0f / (1.0f + depth * 1.15f);
	const float wet = std::clamp(0.15f + depth * 0.85f, 0.0f, 1.0f);
	const float toneAlpha = std::clamp(0.08f + rate * 0.92f, 0.08f, 1.0f);
	constexpr float kDcAlpha = 0.004f; // ~28 Hz high-pass DC blocker @ 44.1 kHz

	float lpL = st.lpL;
	float lpR = st.lpR;
	float sL = st.stateL;
	float sR = st.stateR;
	float dcL = st.dcL;
	float dcR = st.dcR;
	float env = st.env;

	for (int32_t i = 0; i < numFrames; i++) {
		const float dryL = static_cast<float>(interleavedLR[i * 2]) * kInvQ31;
		const float dryR = static_cast<float>(interleavedLR[i * 2 + 1]) * kInvQ31;

		const float peak = std::max(std::abs(dryL), std::abs(dryR));
		const float envCoeff = (peak > env) ? 0.015f : 0.0005f;
		env += envCoeff * (peak - env);

		float wL = processSample(dryL, mode, drive, param, sL, env);
		float wR = processSample(dryR, mode, drive, param, sR, env);

		// Post-shaper DC blocker removes rectification / asymmetric tube offset
		dcL += kDcAlpha * (wL - dcL);
		dcR += kDcAlpha * (wR - dcR);
		wL = (wL - dcL) * outComp;
		wR = (wR - dcR) * outComp;

		// Cap abrupt mode-switch/rectifier discontinuities without adding state bytes
		constexpr float kMaxOutStep = 0.45f;
		lpL += std::clamp(toneAlpha * (wL - lpL), -kMaxOutStep, kMaxOutStep);
		lpR += std::clamp(toneAlpha * (wR - lpR), -kMaxOutStep, kMaxOutStep);

		const float outL = clampFinite(dryL * (1.0f - wet) + lpL * wet);
		const float outR = clampFinite(dryR * (1.0f - wet) + lpR * wet);

		interleavedLR[i * 2] = static_cast<int32_t>(outL * kQ31Scale);
		interleavedLR[i * 2 + 1] = static_cast<int32_t>(outR * kQ31Scale);
	}

	st.lpL = clampFinite(lpL, -2.0f, 2.0f);
	st.lpR = clampFinite(lpR, -2.0f, 2.0f);
	st.stateL = clampFinite(sL, -2.0f, 2.0f);
	st.stateR = clampFinite(sR, -2.0f, 2.0f);
	st.dcL = clampFinite(dcL, -2.0f, 2.0f);
	st.dcR = clampFinite(dcR, -2.0f, 2.0f);
	st.env = clampFinite(env, 0.0f, 2.0f);
}

} // namespace deluge::dsp::satfuzz
