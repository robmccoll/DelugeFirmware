/*
 * Electronic / Studio-inspired ModFX suite for Deluge custom firmware:
 *   1. VOCODER     - 12-band analysis/synthesis vocoder (L/R split, self-formant, robot carrier)
 *   2. PITCH_SHIFT - Stereo Micro-Pitch / Dual Harmonizer (Eventide-style dual-grain)
 *   3. ENSEMBLE    - 3-phase 120-deg Solina/Juno BBD string ensemble
 *   4. GLUE_EQ     - Pultec-style Low/Air Tilt EQ + rhythmic ducking pumper
 *   5. GLITCH_STUT - Slice freeze/repeat with Reverse, Half-Speed, and Pitch-Drop modes
 * Zero heap/SDRAM allocation (callers pass an existing circular buffer when needed).
 */
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace deluge::dsp::electronic {

constexpr float kSR = 44100.0f;
constexpr float kTwoPi = 6.28318530718f;
constexpr float kInvQ31 = 1.0f / 2147483648.0f;
constexpr float kQ31Scale = 2147483647.0f;

inline float clampF(float x, float lo = -0.999f, float hi = 0.999f) {
	if (!std::isfinite(x)) return 0.0f;
	return std::clamp(x, lo, hi);
}

inline float softLimit(float x) {
	if (!std::isfinite(x)) return 0.0f;
	constexpr float kKnee = 0.75f;
	constexpr float kHead = 0.23f;
	const float a = std::abs(x);
	if (a <= kKnee) return x;
	const float y = kKnee + kHead * std::tanh((a - kKnee) / kHead);
	return (x >= 0.0f) ? y : -y;
}

// =====================================================================
// 1. 12-Band Analysis/Synthesis Vocoder
// =====================================================================
struct VocoderState {
	static constexpr int kBands = 12;
	// 2-pole SVF states (lp, bp) for modulator & carrier per band
	float modLp[kBands]{};
	float modBp[kBands]{};
	float carLp[kBands]{};
	float carBp[kBands]{};
	float env[kBands]{};
	float carrierPhase{0.0f};
};

inline void processVocoder(int32_t* interleavedLR, int32_t numFrames, VocoderState& st, float offsetNorm,
                           float depthNorm, float fbkNorm, float rateNorm) {
	if (!interleavedLR || numFrames <= 0) return;

	const float off = clampF(offsetNorm, 0.0f, 1.0f);
	const float wet = clampF(depthNorm, 0.0f, 1.0f);
	const float resNorm = clampF(fbkNorm, 0.0f, 1.0f);
	const float rate = clampF(rateNorm, 0.0f, 1.0f);

	// Mode: 0 = L/R Split (L=mod, R=car), 1 = Self-Formant, 2 = Internal Robot Carrier
	const int mode = (off < 0.35f) ? 0 : ((off < 0.70f) ? 1 : 2);
	const float q = std::clamp(0.45f - 0.31f * resNorm, 0.14f, 0.50f);
	// Compensate SVF bandpass peak (~1/q) on both modulator envelope and carrier band.
	const float qRatio = q / 0.45f;
	const float modGain = qRatio;
	const float carGain = std::sqrt(qRatio);
	const float formantShift = std::exp2((rate - 0.5f) * 2.0f); // 0.5x .. 2.0x
	const float robotHz = 65.0f * std::exp2(rate * 2.5f);       // ~65 Hz .. ~367 Hz

	// Log-spaced speech/synth bands from ~140 Hz to ~6800 Hz
	static constexpr float kBandHz[VocoderState::kBands] = {
	    140.0f, 210.0f, 310.0f, 450.0f, 650.0f, 920.0f, 1300.0f, 1850.0f, 2600.0f, 3600.0f, 5000.0f, 6800.0f};

	float fMod[VocoderState::kBands];
	float fCar[VocoderState::kBands];
	for (int b = 0; b < VocoderState::kBands; b++) {
		fMod[b] = std::clamp(kTwoPi * kBandHz[b] / kSR, 0.01f, 0.90f);
		fCar[b] = std::clamp(kTwoPi * kBandHz[b] * formantShift / kSR, 0.01f, 0.90f);
	}

	for (int32_t i = 0; i < numFrames; i++) {
		const float dryL = static_cast<float>(interleavedLR[i * 2]) * kInvQ31;
		const float dryR = static_cast<float>(interleavedLR[i * 2 + 1]) * kInvQ31;

		float modIn = 0.0f;
		float carIn = 0.0f;
		if (mode == 0) {
			modIn = dryL;
			carIn = dryR;
		}
		else if (mode == 1) {
			modIn = 0.5f * (dryL + dryR);
			carIn = modIn;
		}
		else {
			modIn = 0.5f * (dryL + dryR);
			st.carrierPhase += robotHz / kSR;
			if (st.carrierPhase >= 1.0f) st.carrierPhase -= 1.0f;
			// Soft saw + pulse robot carrier
			carIn = (2.0f * st.carrierPhase - 1.0f) * 0.65f + ((st.carrierPhase < 0.25f) ? 0.35f : -0.35f);
		}

		float sumL = 0.0f;
		float sumR = 0.0f;
		for (int b = 0; b < VocoderState::kBands; b++) {
			// Analysis SVF bandpass
			const float hpM = modIn - st.modLp[b] - q * st.modBp[b];
			st.modBp[b] = clampF(st.modBp[b] + fMod[b] * hpM, -4.0f, 4.0f);
			st.modLp[b] = clampF(st.modLp[b] + fMod[b] * st.modBp[b], -4.0f, 4.0f);

			const float absM = std::abs(st.modBp[b]) * modGain;
			const float envCoeff = (absM > st.env[b]) ? 0.045f : 0.0025f;
			st.env[b] += envCoeff * (absM - st.env[b]);

			// Synthesis SVF bandpass
			const float hpC = carIn - st.carLp[b] - q * st.carBp[b];
			st.carBp[b] = clampF(st.carBp[b] + fCar[b] * hpC, -4.0f, 4.0f);
			st.carLp[b] = clampF(st.carLp[b] + fCar[b] * st.carBp[b], -4.0f, 4.0f);

			// Compress modulator envelope to avoid input^2 loudness swings on quiet/hot signals
			const float envComp = st.env[b] / (0.14f + st.env[b] * 1.6f);
			const float bandOut = st.carBp[b] * carGain * envComp * 1.15f;
			// Slight alternating stereo spread across bands
			const float panR = (b & 1) ? 0.72f : 0.28f;
			sumL += bandOut * (1.0f - panR);
			sumR += bandOut * panR;
		}

		const float vL = std::tanh(sumL * 1.4f);
		const float vR = std::tanh(sumR * 1.4f);
		interleavedLR[i * 2] = static_cast<int32_t>(clampF(dryL * (1.0f - wet) + vL * wet) * kQ31Scale);
		interleavedLR[i * 2 + 1] = static_cast<int32_t>(clampF(dryR * (1.0f - wet) + vR * wet) * kQ31Scale);
	}
}

// =====================================================================
// 2. Stereo Micro-Pitch / Dual Harmonizer
// =====================================================================
struct PitchShiftState {
	float grainPhaseL{0.0f};
	float grainPhaseR{0.0f};
	int32_t writePos{0};
	float fbL{0.0f};
	float fbR{0.0f};
};

inline void processPitchShift(int32_t* interleavedLR, int32_t numFrames, float* ringL, float* ringR, int32_t ringSize,
                              PitchShiftState& st, float offsetNorm, float depthNorm, float fbkNorm, float rateNorm) {
	if (!interleavedLR || numFrames <= 0 || !ringL || !ringR || ringSize < 256) return;

	const float off = clampF(offsetNorm, 0.0f, 1.0f);
	const float wet = clampF(depthNorm, 0.0f, 1.0f);
	const float fb = clampF(fbkNorm, 0.0f, 1.0f) * 0.70f;
	const float detune = (clampF(rateNorm, 0.0f, 1.0f) - 0.5f) * 0.04f; // subtle ±35 cents

	// Interval mode from offset
	float ratioL = 1.005f;
	float ratioR = 0.995f;
	if (off < 0.20f) {
		// Micro-pitch wide (classic Eventide +-9 cents)
		ratioL = 1.0052f + detune * 0.3f;
		ratioR = 0.9948f - detune * 0.3f;
	}
	else if (off < 0.40f) {
		// -12st octave down ghost double
		ratioL = 0.5f + detune;
		ratioR = 0.5f - detune;
	}
	else if (off < 0.60f) {
		// +7st fifth shimmer
		ratioL = 1.4983f + detune;
		ratioR = 1.4983f - detune;
	}
	else if (off < 0.80f) {
		// +12st octave up shimmer
		ratioL = 2.0f + detune;
		ratioR = 2.0f - detune;
	}
	else {
		// Dual -12st / +12st organ harmony
		ratioL = 0.5f + detune;
		ratioR = 2.0f - detune;
	}

	const int32_t winLen = std::min<int32_t>(ringSize / 2, 2048);
	const float fWinLen = static_cast<float>(winLen);
	const float stepL = (1.0f - ratioL) / fWinLen;
	const float stepR = (1.0f - ratioR) / fWinLen;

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

		ringL[st.writePos] = clampF(dryL + st.fbL * fb, -1.5f, 1.5f);
		ringR[st.writePos] = clampF(dryR + st.fbR * fb, -1.5f, 1.5f);

		auto grainRead = [&](const float* buf, float p) -> float {
			float pB = p + 0.5f;
			if (pB >= 1.0f) pB -= 1.0f;
			// Triangle crossfade window
			const float wA = 1.0f - std::abs(2.0f * p - 1.0f);
			const float wB = 1.0f - wA;
			const float dA = 8.0f + p * fWinLen;
			const float dB = 8.0f + pB * fWinLen;
			return readTap(buf, dA) * wA + readTap(buf, dB) * wB;
		};

		const float pL = grainRead(ringL, st.grainPhaseL);
		const float pR = grainRead(ringR, st.grainPhaseR);

		st.fbL = pL;
		st.fbR = pR;

		st.grainPhaseL += stepL;
		if (st.grainPhaseL >= 1.0f) st.grainPhaseL -= 1.0f;
		if (st.grainPhaseL < 0.0f) st.grainPhaseL += 1.0f;

		st.grainPhaseR += stepR;
		if (st.grainPhaseR >= 1.0f) st.grainPhaseR -= 1.0f;
		if (st.grainPhaseR < 0.0f) st.grainPhaseR += 1.0f;

		st.writePos = (st.writePos + 1) % ringSize;

		interleavedLR[i * 2] = static_cast<int32_t>(softLimit(dryL * (1.0f - wet) + pL * wet) * kQ31Scale);
		interleavedLR[i * 2 + 1] = static_cast<int32_t>(softLimit(dryR * (1.0f - wet) + pR * wet) * kQ31Scale);
	}
}

// =====================================================================
// 3. 3-Phase 120-Degree Solina / Juno BBD String Ensemble
// =====================================================================
struct EnsembleState {
	float slowPhase{0.0f};
	float fastPhase{0.0f};
	int32_t writePos{0};
	float lpL{0.0f};
	float lpR{0.0f};
};

inline void processEnsemble(int32_t* interleavedLR, int32_t numFrames, float* ringL, float* ringR, int32_t ringSize,
                            EnsembleState& st, float offsetNorm, float depthNorm, float fbkNorm, float rateNorm) {
	if (!interleavedLR || numFrames <= 0 || !ringL || !ringR || ringSize < 512) return;

	const float width = clampF(offsetNorm, 0.0f, 1.0f);
	const float depth = clampF(depthNorm, 0.0f, 1.0f);
	const float warmth = clampF(fbkNorm, 0.0f, 1.0f);
	const float rate = clampF(rateNorm, 0.0f, 1.0f);

	const float slowHz = 0.25f + rate * 1.15f;
	const float fastHz = 4.5f + rate * 2.5f;
	const float slowDepth = (25.0f + 95.0f * depth);
	const float fastDepth = (6.0f + 24.0f * depth);
	const float baseDelay = 240.0f;
	const float lpAlpha = std::clamp(1.0f - warmth * 0.78f, 0.16f, 1.0f);
	const float wet = std::clamp(0.20f + 0.75f * depth, 0.0f, 0.95f);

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

		ringL[st.writePos] = dryL;
		ringR[st.writePos] = dryR;

		const float s0 = std::sin(st.slowPhase * kTwoPi);
		const float s1 = std::sin((st.slowPhase + 0.333333f) * kTwoPi);
		const float s2 = std::sin((st.slowPhase + 0.666667f) * kTwoPi);
		const float f0 = std::sin(st.fastPhase * kTwoPi);
		const float f1 = std::sin((st.fastPhase + 0.333333f) * kTwoPi);
		const float f2 = std::sin((st.fastPhase + 0.666667f) * kTwoPi);

		const float d0 = baseDelay + s0 * slowDepth + f0 * fastDepth;
		const float d1 = baseDelay + s1 * slowDepth + f1 * fastDepth;
		const float d2 = baseDelay + s2 * slowDepth + f2 * fastDepth;

		const float tapL0 = readTap(ringL, d0);
		const float tapL1 = readTap(ringL, d1);
		const float tapL2 = readTap(ringL, d2);
		const float tapR0 = readTap(ringR, d0);
		const float tapR1 = readTap(ringR, d1);
		const float tapR2 = readTap(ringR, d2);

		// Pan the 3 taps symmetrically across stereo field by width
		const float mixL = (tapL0 * (0.5f + 0.4f * width) + tapL1 * 0.35f + tapL2 * (0.5f - 0.4f * width)) * 0.72f;
		const float mixR = (tapR0 * (0.5f - 0.4f * width) + tapR1 * 0.35f + tapR2 * (0.5f + 0.4f * width)) * 0.72f;

		st.lpL += lpAlpha * (mixL - st.lpL);
		st.lpR += lpAlpha * (mixR - st.lpR);

		st.slowPhase += slowHz / kSR;
		if (st.slowPhase >= 1.0f) st.slowPhase -= 1.0f;
		st.fastPhase += fastHz / kSR;
		if (st.fastPhase >= 1.0f) st.fastPhase -= 1.0f;

		st.writePos = (st.writePos + 1) % ringSize;

		interleavedLR[i * 2] = static_cast<int32_t>(clampF(dryL * (1.0f - wet) + st.lpL * wet) * kQ31Scale);
		interleavedLR[i * 2 + 1] = static_cast<int32_t>(clampF(dryR * (1.0f - wet) + st.lpR * wet) * kQ31Scale);
	}
}

// =====================================================================
// 4. Pultec-Style Low/Air Tilt EQ + Tempo-Synced Pumper
// =====================================================================
struct GlueEQState {
	float lowLpL{0.0f};
	float lowLpR{0.0f};
	float airLpL{0.0f};
	float airLpR{0.0f};
	float pumpPhase{0.0f};
	float curLowGain{1.0f};
	float curAirGain{1.0f};
	float curDrive{1.0f};
	bool init{false};
};

inline void processGlueEQ(int32_t* interleavedLR, int32_t numFrames, GlueEQState& st, float offsetNorm,
                          float depthNorm, float fbkNorm, float rateNorm) {
	if (!interleavedLR || numFrames <= 0) return;

	const float tilt = (clampF(offsetNorm, 0.0f, 1.0f) - 0.5f) * 2.0f; // -1 warm low .. +1 airy high
	const float pumpDepth = clampF(depthNorm, 0.0f, 1.0f);
	const float glue = clampF(fbkNorm, 0.0f, 1.0f);
	const float pumpHz = 0.5f + clampF(rateNorm, 0.0f, 1.0f) * 5.5f;

	const float lowGain = std::clamp(1.0f - tilt * 0.72f + glue * 0.35f, 0.25f, 2.2f);
	const float airGain = std::clamp(1.0f + tilt * 0.95f + glue * 0.30f, 0.25f, 2.5f);
	const float drive = 1.0f + glue * 1.65f;

	constexpr float kLowAlpha = 0.055f; // ~400 Hz musical low-mid weight split
	constexpr float kAirAlpha = 0.25f;  // ~2.0 kHz presence & air sheen split
	constexpr float kSmooth = 0.004f;   // ~5.6 ms de-click smoothing
	if (!st.init) {
		st.curLowGain = lowGain;
		st.curAirGain = airGain;
		st.curDrive = drive;
		st.init = true;
	}

	for (int32_t i = 0; i < numFrames; i++) {
		const float inL = static_cast<float>(interleavedLR[i * 2]) * kInvQ31;
		const float inR = static_cast<float>(interleavedLR[i * 2 + 1]) * kInvQ31;

		st.curLowGain += kSmooth * (lowGain - st.curLowGain);
		st.curAirGain += kSmooth * (airGain - st.curAirGain);
		st.curDrive += kSmooth * (drive - st.curDrive);

		st.lowLpL += kLowAlpha * (inL - st.lowLpL);
		st.lowLpR += kLowAlpha * (inR - st.lowLpR);
		st.airLpL += kAirAlpha * (inL - st.airLpL);
		st.airLpR += kAirAlpha * (inR - st.airLpR);

		const float lowL = st.lowLpL;
		const float lowR = st.lowLpR;
		const float highL = inL - st.airLpL;
		const float highR = inR - st.airLpR;
		const float midL = inL - lowL - highL;
		const float midR = inR - lowR - highR;

		const float driveComp = 1.0f / (1.0f + (st.curDrive - 1.0f) * 0.72f);
		const float eqL = std::tanh((lowL * st.curLowGain + midL + highL * st.curAirGain) * st.curDrive) * driveComp;
		const float eqR = std::tanh((lowR * st.curLowGain + midR + highR * st.curAirGain) * st.curDrive) * driveComp;

		// Exponential sidechain-style pump curve with smooth 2% beat-wrap attack (no click)
		const float p = st.pumpPhase;
		const float atk = (p < 0.02f) ? (p * 50.0f) : 1.0f;
		const float duck = 1.0f - pumpDepth * 0.88f * atk * std::exp(-p * 5.0f);

		st.pumpPhase += pumpHz / kSR;
		if (st.pumpPhase >= 1.0f) st.pumpPhase -= 1.0f;

		interleavedLR[i * 2] = static_cast<int32_t>(clampF(eqL * duck) * kQ31Scale);
		interleavedLR[i * 2 + 1] = static_cast<int32_t>(clampF(eqR * duck) * kQ31Scale);
	}
}

// =====================================================================
// 5. Buffer-Slice Glitch Stutter (Repeat / Reverse / Half-Speed / Drop)
// =====================================================================
struct GlitchState {
	int32_t writePos{0};
	int32_t freezeStart{0};
	float playPos{0.0f};
	float dropSpeed{1.0f};
	float env{0.0f};
	int32_t filledFrames{0};
	bool frozen{false};
};

inline void processGlitch(int32_t* interleavedLR, int32_t numFrames, float* ringL, float* ringR, int32_t ringSize,
                          GlitchState& st, float offsetNorm, float depthNorm, float fbkNorm, float rateNorm) {
	if (!interleavedLR || numFrames <= 0 || !ringL || !ringR || ringSize < 512) return;

	const float off = clampF(offsetNorm, 0.0f, 1.0f);
	const bool active = depthNorm > 0.12f;
	const float wet = clampF(fbkNorm, 0.0f, 1.0f);
	const float rate = clampF(rateNorm, 0.0f, 1.0f);

	// Mode: 0 = Forward repeat, 1 = Reverse slice, 2 = Half-speed, 3 = Pitch-drop
	const int mode = (off < 0.25f) ? 0 : ((off < 0.50f) ? 1 : ((off < 0.75f) ? 2 : 3));
	const int32_t minSlice = 64;
	const int32_t maxSlice = std::max<int32_t>(minSlice, ringSize - 16);
	const int32_t sliceLen =
	    std::clamp<int32_t>(static_cast<int32_t>(minSlice + (1.0f - rate) * (maxSlice - minSlice)), minSlice, maxSlice);

	if (active && !st.frozen && st.env <= 0.001f && st.filledFrames >= sliceLen) {
		st.frozen = true;
		st.freezeStart = (st.writePos - sliceLen + ringSize) % ringSize;
		st.playPos = (mode == 1) ? static_cast<float>(sliceLen - 1) : 0.0f;
		st.dropSpeed = 1.0f;
	}
	else if (!active && st.frozen) {
		st.frozen = false;
	}

	auto readAt = [&](const float* buf, float offsetFromStart) -> float {
		float idx = static_cast<float>(st.freezeStart) + offsetFromStart;
		while (idx < 0.0f) idx += static_cast<float>(ringSize);
		while (idx >= static_cast<float>(ringSize)) idx -= static_cast<float>(ringSize);
		int32_t i0 = static_cast<int32_t>(idx);
		int32_t i1 = (i0 + 1) % ringSize;
		float frac = idx - static_cast<float>(i0);
		return buf[i0] + (buf[i1] - buf[i0]) * frac;
	};

	constexpr float kFadeStep = 1.0f / 176.0f; // ~4 ms de-click crossfade at 44.1 kHz
	for (int32_t i = 0; i < numFrames; i++) {
		const float dryL = static_cast<float>(interleavedLR[i * 2]) * kInvQ31;
		const float dryR = static_cast<float>(interleavedLR[i * 2 + 1]) * kInvQ31;

		const float targetEnv = st.frozen ? 1.0f : 0.0f;
		if (st.env < targetEnv) {
			st.env = std::min(targetEnv, st.env + kFadeStep);
		}
		else if (st.env > targetEnv) {
			st.env = std::max(targetEnv, st.env - kFadeStep);
		}

		if (!st.frozen) {
			ringL[st.writePos] = dryL;
			ringR[st.writePos] = dryR;
			st.writePos = (st.writePos + 1) % ringSize;
			if (st.filledFrames < ringSize) {
				st.filledFrames++;
			}
			if (active && st.env <= 0.001f && st.filledFrames >= sliceLen) {
				st.frozen = true;
				st.freezeStart = (st.writePos - sliceLen + ringSize) % ringSize;
				st.playPos = (mode == 1) ? static_cast<float>(sliceLen - 1) : 0.0f;
				st.dropSpeed = 1.0f;
			}
		}
		if (st.env > 0.0001f) {
			const float fLen = static_cast<float>(sliceLen);
			// Short 32-sample (~0.7 ms) edge taper eliminates hard slice-loop wrap clicks
			const float kEdge = std::min(32.0f, fLen * 0.125f);
			float loopWin = 1.0f;
			if (st.playPos < kEdge) {
				loopWin = st.playPos / kEdge;
			}
			else if (st.playPos > fLen - kEdge) {
				loopWin = (fLen - st.playPos) / kEdge;
			}
			loopWin = std::clamp(loopWin, 0.0f, 1.0f);
			const float gL = readAt(ringL, st.playPos) * loopWin;
			const float gR = readAt(ringR, st.playPos) * loopWin;

			if (mode == 0) {
				st.playPos += 1.0f;
				if (st.playPos >= fLen) st.playPos -= fLen;
			}
			else if (mode == 1) {
				st.playPos -= 1.0f;
				if (st.playPos < 0.0f) st.playPos += fLen;
			}
			else if (mode == 2) {
				st.playPos += 0.5f;
				if (st.playPos >= fLen) st.playPos -= fLen;
			}
			else {
				st.playPos += st.dropSpeed;
				st.dropSpeed = std::max(0.18f, st.dropSpeed * 0.99982f);
				if (st.playPos >= fLen) {
					st.playPos -= fLen;
					st.dropSpeed = 1.0f;
				}
			}

			const float mix = wet * st.env;
			interleavedLR[i * 2] = static_cast<int32_t>(clampF(dryL * (1.0f - mix) + gL * mix) * kQ31Scale);
			interleavedLR[i * 2 + 1] = static_cast<int32_t>(clampF(dryR * (1.0f - mix) + gR * mix) * kQ31Scale);
		}
	}
}

} // namespace deluge::dsp::electronic
