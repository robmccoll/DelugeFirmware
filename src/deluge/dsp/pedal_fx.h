/*
 * Guitar-Pedal-Inspired ModFX suite for Deluge custom firmware:
 *   1. TREMOLO - Optical / Stereo Auto-Pan / Brownface Harmonic Tremolo
 *   2. FREEZE  - EHX Freeze / Plus-Pedal infinite crossfaded sustain pad
 *                (reuses existing SharedPool paged SDRAM or diffused modFXBuffer fallback)
 *   3. WHAMMY  - DigiTech Whammy expression-pedal pitch bender
 *                (slewed treadle sweep, -2/-1/+1/+2 oct & Harmony modes, dual Hann grains)
 * Zero extra static heap/SDRAM allocation.
 */
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include "dsp/tape_stop_fx.h"

namespace deluge::dsp::pedal {

constexpr float kTwoPi = 6.28318530718f;
constexpr float kInvQ31 = 1.0f / 2147483648.0f;
constexpr float kQ31 = 2147483647.0f;
constexpr float kSR = 44100.0f;

inline int32_t clampQ31(float x) {
	if (!std::isfinite(x)) {
		return 0;
	}
	return static_cast<int32_t>(std::clamp(x, -0.99999f, 0.99999f) * kQ31);
}

// ============================================================================
// 1. TREMOLO (Optical / Stereo Auto-Pan / Harmonic Tremolo)
// ============================================================================
struct TremoloState {
	float phase{0.0f};
	float lpL{0.0f}, lpR{0.0f};
	float smoothLfo{0.5f};
};

inline void processTremolo(int32_t* interleavedLR, int32_t numFrames, TremoloState& st, float offsetNorm,
                           float depthNorm, float fbkNorm, float rateNorm) {
	if (!interleavedLR || numFrames <= 0) {
		return;
	}
	const float depth = std::clamp(std::isfinite(depthNorm) ? depthNorm : 0.0f, 0.0f, 1.0f);
	const float modePos = std::clamp(std::isfinite(offsetNorm) ? offsetNorm : 0.0f, 0.0f, 1.0f);
	const float shape = std::clamp(std::isfinite(fbkNorm) ? fbkNorm : 0.25f, 0.0f, 1.0f);
	const float r = std::clamp(std::isfinite(rateNorm) ? rateNorm : 0.35f, 0.0f, 1.0f);

	// 0.5 Hz to 14 Hz exponential rate
	const float hz = 0.5f * std::pow(28.0f, r);
	const float phaseInc = hz / kSR;

	// Crossover for Harmonic Tremolo (250 Hz .. 1200 Hz)
	const float fc = 250.0f + shape * 950.0f;
	const float g = 1.0f - std::exp(-kTwoPi * fc / kSR);

	// Mode weights: 0..0.35 Optical, 0.35..0.65 Auto-Pan, 0.65..1.0 Harmonic
	const bool isHarm = (modePos >= 0.65f);
	const bool isPan = (modePos >= 0.35f && modePos < 0.65f);

	// Asymmetric optical bulb slew (faster bright, slightly softer dark)
	const float atk = 0.015f;
	const float rel = 0.006f;

	for (int32_t i = 0; i < numFrames; i++) {
		st.phase += phaseInc;
		if (st.phase >= 1.0f) {
			st.phase -= 1.0f;
		}
		const float s0 = 0.5f + 0.5f * std::sin(kTwoPi * st.phase);
		// Waveshape skew: smoothly bends sine toward rounded chop
		const float chopExp = 1.0f + shape * 2.5f;
		const float shaped = (s0 >= 0.5f) ? (1.0f - 0.5f * std::pow(2.0f * (1.0f - s0), chopExp))
		                                  : (0.5f * std::pow(2.0f * s0, chopExp));
		const float coeff = (shaped > st.smoothLfo) ? atk : rel;
		st.smoothLfo += coeff * (shaped - st.smoothLfo);

		const float inL = static_cast<float>(interleavedLR[i * 2]) * kInvQ31;
		const float inR = static_cast<float>(interleavedLR[i * 2 + 1]) * kInvQ31;
		float outL = inL;
		float outR = inR;

		if (isHarm) {
			// Split low/high and modulate 180 deg out of phase (Brownface / Monument)
			st.lpL += g * (inL - st.lpL);
			st.lpR += g * (inR - st.lpR);
			const float loL = st.lpL;
			const float hiL = inL - st.lpL;
			const float loR = st.lpR;
			const float hiR = inR - st.lpR;

			const float gainLo = (1.0f - depth) + depth * st.smoothLfo;
			const float gainHi = (1.0f - depth) + depth * (1.0f - st.smoothLfo);
			outL = loL * gainLo + hiL * gainHi;
			outR = loR * gainLo + hiR * gainHi;
		}
		else if (isPan) {
			// Stereo Auto-Pan (anti-phase L/R)
			const float gainL = (1.0f - depth) + depth * st.smoothLfo;
			const float gainR = (1.0f - depth) + depth * (1.0f - st.smoothLfo);
			outL = inL * gainL;
			outR = inR * gainR;
		}
		else {
			// Optical Tremolo (mono photocell gain)
			const float gain = (1.0f - depth) + depth * st.smoothLfo;
			outL = inL * gain;
			outR = inR * gain;
		}

		interleavedLR[i * 2] = clampQ31(outL);
		interleavedLR[i * 2 + 1] = clampQ31(outR);
	}
}

// ============================================================================
// 2. FREEZE (EHX Freeze / Gamechanger Plus infinite crossfaded sustain pad)
// ============================================================================
struct FreezeState {
	bool frozen{false};
	bool capturing{false};
	int32_t writePos{0};
	int32_t captureLen{0};
	float readPosA{0.0f};
	float readPosB{0.0f};
	float wetMix{0.0f};
	float toneLpL{0.0f}, toneLpR{0.0f};
	// Fallback tiny diffuser state if pool not yet allocated
	int32_t fbWrite{0};
	bool allocRequested{false};
	bool usePool{false};
};

inline void processFreeze(int32_t* interleavedLR, int32_t numFrames, FreezeState& st,
                          deluge::dsp::tapestop::SharedPool& pool, void* ownerToken, float* ringL, float* ringR,
                          int32_t ringSize, float offsetNorm, float depthNorm, float fbkNorm, float rateNorm,
                          void (*requestAlloc)(), void (*requestFree)()) {
	if (!interleavedLR || numFrames <= 0) {
		return;
	}
	const bool latchCmd = (offsetNorm >= 0.5f);
	const float wetTarget = std::clamp(std::isfinite(depthNorm) ? depthNorm : 0.8f, 0.0f, 1.0f);
	const float toneNorm = std::clamp(std::isfinite(fbkNorm) ? fbkNorm : 0.65f, 0.0f, 1.0f);
	const float fadeNorm = std::clamp(std::isfinite(rateNorm) ? rateNorm : 0.4f, 0.0f, 1.0f);

	// 1-pole gentle warm high-cut on frozen pad (1.2 kHz .. 16 kHz)
	const float toneFc = 1200.0f * std::pow(13.3f, toneNorm);
	const float toneG = 1.0f - std::exp(-kTwoPi * toneFc / kSR);
	// Smooth crossfade speed for wet pad in/out
	const float envRate = 0.0005f + (1.0f - fadeNorm) * 0.008f;

	// Use up to 16384 frames (~371 ms stereo 16-bit = 4 pages = 64 KB) when pool is ready
	constexpr int32_t kMaxFreezeFrames = 16384;

	if (latchCmd && !st.frozen && !st.capturing) {
		// Claim single-owner pool asynchronously off audio thread if available
		if (pool.owner.load(std::memory_order_acquire) != ownerToken) {
			pool.pendingOwner.store(ownerToken, std::memory_order_release);
			pool.owner.store(ownerToken, std::memory_order_release);
			if (!pool.ready.load(std::memory_order_acquire) && !st.allocRequested && requestAlloc) {
				st.allocRequested = true;
				requestAlloc();
			}
		}
		st.capturing = true;
		st.frozen = false;
		st.writePos = 0;
		st.captureLen = 0;
		st.usePool = pool.ready.load(std::memory_order_acquire) && pool.owner.load(std::memory_order_acquire) == ownerToken;
	}
	else if (!latchCmd && (st.frozen || st.capturing)) {
		st.frozen = false;
		st.capturing = false;
		st.allocRequested = false;
		st.usePool = false;
		if (pool.owner.load(std::memory_order_acquire) == ownerToken) {
			pool.owner.store(nullptr, std::memory_order_release);
			pool.pendingOwner.store(nullptr, std::memory_order_release);
			if (requestFree) {
				requestFree();
			}
		}
	}

	const bool hasPool = st.usePool && pool.ready.load(std::memory_order_acquire) && pool.owner.load(std::memory_order_acquire) == ownerToken;
	auto writeSample = [&](int32_t idx, float L, float R) {
		if (hasPool) {
			constexpr int32_t kFramesPerPage = static_cast<int32_t>(deluge::dsp::tapestop::kPageBytes / 4);
			const int32_t page = idx / kFramesPerPage;
			const int32_t frameInPage = idx % kFramesPerPage;
			if (page >= 0 && page < static_cast<int32_t>(deluge::dsp::tapestop::kNumPages) && pool.pages[page]) {
				int16_t* dst = pool.pages[page] + frameInPage * 2;
				dst[0] = static_cast<int16_t>(std::clamp(L, -0.9999f, 0.9999f) * 32767.0f);
				dst[1] = static_cast<int16_t>(std::clamp(R, -0.9999f, 0.9999f) * 32767.0f);
			}
		}
		else if (ringL && ringR && ringSize > 0) {
			const int32_t rIdx = idx % ringSize;
			ringL[rIdx] = L;
			ringR[rIdx] = R;
		}
	};

	auto readSample = [&](int32_t idx, float& L, float& R) {
		if (hasPool) {
			constexpr int32_t kFramesPerPage = static_cast<int32_t>(deluge::dsp::tapestop::kPageBytes / 4);
			const int32_t page = idx / kFramesPerPage;
			const int32_t frameInPage = idx % kFramesPerPage;
			if (page >= 0 && page < static_cast<int32_t>(deluge::dsp::tapestop::kNumPages) && pool.pages[page]) {
				const int16_t* src = pool.pages[page] + frameInPage * 2;
				L = static_cast<float>(src[0]) * (1.0f / 32768.0f);
				R = static_cast<float>(src[1]) * (1.0f / 32768.0f);
				return;
			}
		}
		else if (ringL && ringR && ringSize > 0) {
			const int32_t rIdx = idx % ringSize;
			L = ringL[rIdx];
			R = ringR[rIdx];
			return;
		}
		L = 0.0f;
		R = 0.0f;
	};

	const int32_t targetCap = hasPool ? kMaxFreezeFrames : std::max<int32_t>(128, ringSize);

	for (int32_t i = 0; i < numFrames; i++) {
		const float inL = static_cast<float>(interleavedLR[i * 2]) * kInvQ31;
		const float inR = static_cast<float>(interleavedLR[i * 2 + 1]) * kInvQ31;

		if (st.capturing) {
			writeSample(st.writePos, inL, inR);
			st.writePos++;
			st.captureLen = st.writePos;
			if (st.writePos >= targetCap) {
				st.capturing = false;
				st.frozen = true;
				st.readPosA = 0.0f;
				st.readPosB = static_cast<float>(st.captureLen) * 0.5f;
			}
		}

		float padL = 0.0f;
		float padR = 0.0f;
		if (st.frozen && st.captureLen >= 64) {
			const float fLen = static_cast<float>(st.captureLen);
			st.readPosA += 1.0f;
			st.readPosB += 1.0f;
			if (st.readPosA >= fLen) {
				st.readPosA -= fLen;
			}
			if (st.readPosB >= fLen) {
				st.readPosB -= fLen;
			}
			// Dual 50%-offset Hann crossfade for seamless, click-free infinite drone
			const float pA = st.readPosA / fLen;
			const float pB = st.readPosB / fLen;
			const float wA = 0.5f - 0.5f * std::cos(kTwoPi * pA);
			const float wB = 0.5f - 0.5f * std::cos(kTwoPi * pB);

			float aL = 0.0f, aR = 0.0f, bL = 0.0f, bR = 0.0f;
			readSample(static_cast<int32_t>(st.readPosA), aL, aR);
			readSample(static_cast<int32_t>(st.readPosB), bL, bR);

			padL = aL * wA + bL * wB;
			padR = aR * wA + bR * wB;

			st.toneLpL += toneG * (padL - st.toneLpL);
			st.toneLpR += toneG * (padR - st.toneLpR);
			padL = st.toneLpL;
			padR = st.toneLpR;
		}
		else if (!st.capturing && !st.frozen) {
			if (st.wetMix > 0.0005f) {
				// Smoothly fade the last filtered drone output without reading a released pool
				st.toneLpL *= 0.998f;
				st.toneLpR *= 0.998f;
				padL = st.toneLpL;
				padR = st.toneLpR;
			}
			if (ringL && ringR && ringSize > 0) {
				// Keep fallback ring warm while unlatched
				ringL[st.fbWrite] = inL;
				ringR[st.fbWrite] = inR;
				st.fbWrite = (st.fbWrite + 1) % ringSize;
			}
		}

		const float targetWet = (st.frozen) ? wetTarget : 0.0f;
		st.wetMix += envRate * (targetWet - st.wetMix);

		// Play dry signal freely ON TOP of the frozen drone pad!
		const float outL = inL + padL * st.wetMix;
		const float outR = inR + padR * st.wetMix;
		interleavedLR[i * 2] = clampQ31(outL);
		interleavedLR[i * 2 + 1] = clampQ31(outR);
	}
}

// ============================================================================
// 3. WHAMMY (DigiTech Whammy IV/DT expression-pedal pitch bender)
// ============================================================================
struct WhammyState {
	int32_t writePos{0};
	float phase{0.0f};
	float curRatio{1.0f};
	float aaLpL{0.0f}, aaLpR{0.0f};
};

inline void processWhammy(int32_t* interleavedLR, int32_t numFrames, float* ringL, float* ringR, int32_t ringSize,
                          WhammyState& st, float offsetNorm, float depthNorm, float fbkNorm, float rateNorm) {
	if (!interleavedLR || numFrames <= 0 || !ringL || !ringR || ringSize < 64) {
		return;
	}
	const float pedal = std::clamp(std::isfinite(offsetNorm) ? offsetNorm : 0.0f, 0.0f, 1.0f);
	const float mix = std::clamp(std::isfinite(depthNorm) ? depthNorm : 1.0f, 0.0f, 1.0f);
	const float modeSel = std::clamp(std::isfinite(fbkNorm) ? fbkNorm : 0.4f, 0.0f, 1.0f);
	const float glideNorm = std::clamp(std::isfinite(rateNorm) ? rateNorm : 0.15f, 0.0f, 1.0f);

	// 6 classic Whammy modes via Feedback knob
	float semiStart = 0.0f;
	float semiEnd = 12.0f;
	bool harmonyBlend = false;
	if (modeSel < 0.16f) {
		semiStart = 0.0f;
		semiEnd = -24.0f; // Dive Bomb (-2 oct)
	}
	else if (modeSel < 0.33f) {
		semiStart = 0.0f;
		semiEnd = -12.0f; // Sub Drop (-1 oct)
	}
	else if (modeSel < 0.50f) {
		semiStart = 0.0f;
		semiEnd = 12.0f; // Classic Up (+1 oct)
	}
	else if (modeSel < 0.66f) {
		semiStart = 0.0f;
		semiEnd = 24.0f; // Scream Up (+2 oct)
	}
	else if (modeSel < 0.83f) {
		semiStart = -12.0f;
		semiEnd = 0.0f; // Harmony (-1 oct / dry)
		harmonyBlend = true;
	}
	else {
		semiStart = 12.0f;
		semiEnd = 24.0f; // Harmony (+1 / +2 oct / dry)
		harmonyBlend = true;
	}

	const float targetSemis = semiStart + pedal * (semiEnd - semiStart);
	const float targetRatio = std::pow(2.0f, targetSemis / 12.0f);
	// Treadle slew: instant snappy jump -> slow dramatic dive
	const float slewCoeff = 0.0004f + (1.0f - glideNorm) * 0.04f;

	// Grain window fits inside ringSize (leave safety margin for interpolation)
	const float winLen = static_cast<float>(ringSize - 8);
	// Gentle anti-alias rolloff when shifting upward so +2 oct sings smoothly
	const float aaG = (targetRatio > 1.5f) ? 0.42f : ((targetRatio > 1.15f) ? 0.62f : 0.92f);

	auto readLin = [&](const float* buf, float delay) -> float {
		float rPos = static_cast<float>(st.writePos) - delay;
		while (rPos < 0.0f) {
			rPos += static_cast<float>(ringSize);
		}
		while (rPos >= static_cast<float>(ringSize)) {
			rPos -= static_cast<float>(ringSize);
		}
		const int32_t i0 = static_cast<int32_t>(rPos);
		const int32_t i1 = (i0 + 1 >= ringSize) ? 0 : (i0 + 1);
		const float frac = rPos - static_cast<float>(i0);
		return buf[i0] + frac * (buf[i1] - buf[i0]);
	};

	for (int32_t i = 0; i < numFrames; i++) {
		const float inL = static_cast<float>(interleavedLR[i * 2]) * kInvQ31;
		const float inR = static_cast<float>(interleavedLR[i * 2 + 1]) * kInvQ31;

		ringL[st.writePos] = inL;
		ringR[st.writePos] = inR;

		st.curRatio += slewCoeff * (targetRatio - st.curRatio);
		// Sawtooth phase increment for dual Hann-windowed delay heads
		const float rateDiff = 1.0f - st.curRatio;
		st.phase += rateDiff / winLen;
		while (st.phase >= 1.0f) {
			st.phase -= 1.0f;
		}
		while (st.phase < 0.0f) {
			st.phase += 1.0f;
		}

		const float phA = st.phase;
		const float phB = (phA >= 0.5f) ? (phA - 0.5f) : (phA + 0.5f);
		const float wA = 0.5f - 0.5f * std::cos(kTwoPi * phA);
		const float wB = 0.5f - 0.5f * std::cos(kTwoPi * phB);

		const float dA = 2.0f + phA * winLen;
		const float dB = 2.0f + phB * winLen;

		float wetL = readLin(ringL, dA) * wA + readLin(ringL, dB) * wB;
		float wetR = readLin(ringR, dA) * wA + readLin(ringR, dB) * wB;

		st.aaLpL += aaG * (wetL - st.aaLpL);
		st.aaLpR += aaG * (wetR - st.aaLpR);
		wetL = st.aaLpL;
		wetR = st.aaLpR;

		float outL = 0.0f;
		float outR = 0.0f;
		if (harmonyBlend) {
			outL = inL * (1.0f - 0.5f * mix) + wetL * (0.75f * mix);
			outR = inR * (1.0f - 0.5f * mix) + wetR * (0.75f * mix);
		}
		else {
			outL = inL * (1.0f - mix) + wetL * mix;
			outR = inR * (1.0f - mix) + wetR * mix;
		}

		auto sLim = [](float x) -> float {
			if (!std::isfinite(x)) return 0.0f;
			const float a = std::abs(x);
			if (a <= 0.75f) return x;
			const float y = 0.75f + 0.23f * std::tanh((a - 0.75f) / 0.23f);
			return (x >= 0.0f) ? y : -y;
		};
		interleavedLR[i * 2] = clampQ31(sLim(outL));
		interleavedLR[i * 2 + 1] = clampQ31(sLim(outR));

		st.writePos++;
		if (st.writePos >= ringSize) {
			st.writePos = 0;
		}
	}
}

} // namespace deluge::dsp::pedal
