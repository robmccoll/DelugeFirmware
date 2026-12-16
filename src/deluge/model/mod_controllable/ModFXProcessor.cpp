/*
 * Copyright © 2024 Mark Adams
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

#include "ModFXProcessor.h"
#include "definitions_cxx.hpp"
#include "mem_functions.h"
#include "memory/general_memory_allocator.h"
#include "modulation/params/param_set.h"
#include "processing/engines/audio_engine.h"
#include "util/comparison.h"
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace {
constexpr float kTwoPi = 6.2831853071795864769f;
// Deluge internal audio bus nominal peak-to-peak scale (~2^23 .. 2^25 depending on headroom)
constexpr float kBusNorm = 1.0f / 8388608.0f;
constexpr float kBusScale = 8388608.0f;

inline float fastTanh(float x) {
	float xc = std::clamp(x, -3.0f, 3.0f);
	float x2 = xc * xc;
	return xc * (27.0f + x2) / (27.0f + 9.0f * x2);
}

inline float unpatchedToUnit(int32_t v) {
	return std::clamp((static_cast<float>(v) + 2147483648.0f) / 4294967296.0f, 0.0f, 1.0f);
}

inline float rateToHz(int32_t modFXRate, float minHz, float maxHz) {
	// modFXRate is exponential phase increment (roughly 10^4 .. 10^8); map log-like or clamped ratio
	float r = std::clamp(static_cast<float>(modFXRate) / 6000000.0f, 0.0f, 1.0f);
	return minHz + r * (maxHz - minHz);
}
} // namespace

/// NOT GRAIN! - this only does the comb filter based mod fx
void ModFXProcessor::processModFX(std::span<StereoSample> buffer, const ModFXType& modFXType, int32_t modFXRate,
                                  int32_t modFXDepth, int32_t* postFXVolume, UnpatchedParamSet* unpatchedParams,
                                  bool anySoundComingIn) {
	// if nothing rendered into the clip then we can just return
	if (anySoundComingIn == false)
		return;
	if (modFXType != ModFXType::NONE) {

		if (modFXType == ModFXType::TAPE) {
			processTape(buffer, modFXRate, modFXDepth, unpatchedParams);
			return;
		}
		if (modFXType == ModFXType::VINYL) {
			processVinyl(buffer, modFXRate, modFXDepth, unpatchedParams);
			return;
		}
		if (modFXType == ModFXType::WIDENER) {
			processWidener(buffer, modFXRate, modFXDepth, unpatchedParams);
			return;
		}

		LFOType modFXLFOWaveType{};
		int32_t modFXDelayOffset{};
		int32_t thisModFXDelayDepth{};
		int32_t feedback{};

		if (modFXType == ModFXType::FLANGER || modFXType == ModFXType::PHASER || modFXType == ModFXType::WARBLE) {

			setupModFXWFeedback(modFXType, modFXDepth, postFXVolume, unpatchedParams, modFXLFOWaveType,
			                    modFXDelayOffset, thisModFXDelayDepth, feedback);
		}
		else if (modFXType == ModFXType::CHORUS || modFXType == ModFXType::CHORUS_STEREO
		         || modFXType == ModFXType::DIMENSION) {
			setupChorus(modFXType, modFXDepth, postFXVolume, unpatchedParams, modFXLFOWaveType, modFXDelayOffset,
			            thisModFXDelayDepth);
		}

		switch (modFXType) {

		case ModFXType::NONE:
			break;
		case ModFXType::FLANGER:
			processModFXBuffer<ModFXType::FLANGER>(buffer, modFXRate, modFXDepth, modFXLFOWaveType, modFXDelayOffset,
			                                       thisModFXDelayDepth, feedback, AudioEngine::renderInStereo);
			break;
		case ModFXType::CHORUS:
			processModFXBuffer<ModFXType::CHORUS>(buffer, modFXRate, modFXDepth, modFXLFOWaveType, modFXDelayOffset,
			                                      thisModFXDelayDepth, feedback, AudioEngine::renderInStereo);
			break;
		case ModFXType::PHASER:
			processModFXBuffer<ModFXType::PHASER>(buffer, modFXRate, modFXDepth, modFXLFOWaveType, modFXDelayOffset,
			                                      thisModFXDelayDepth, feedback, AudioEngine::renderInStereo);
			break;
		case ModFXType::CHORUS_STEREO:
			processModFXBuffer<ModFXType::CHORUS_STEREO>(buffer, modFXRate, modFXDepth, modFXLFOWaveType,
			                                             modFXDelayOffset, thisModFXDelayDepth, feedback,
			                                             AudioEngine::renderInStereo);
			break;
		case ModFXType::WARBLE:
			processModFXBuffer<ModFXType::WARBLE>(buffer, modFXRate, modFXDepth, modFXLFOWaveType, modFXDelayOffset,
			                                      thisModFXDelayDepth, feedback, AudioEngine::renderInStereo);
			break;
		case ModFXType::GRAIN:
		case ModFXType::TAPE:
		case ModFXType::VINYL:
		case ModFXType::WIDENER:
			break;
		case ModFXType::DIMENSION:
			processModFXBuffer<ModFXType::DIMENSION>(buffer, modFXRate, modFXDepth, modFXLFOWaveType, modFXDelayOffset,
			                                         thisModFXDelayDepth, feedback, AudioEngine::renderInStereo);
			break;
		}
	}
}
void ModFXProcessor::setupChorus(const ModFXType& modFXType, int32_t modFXDepth, int32_t* postFXVolume,
                                 UnpatchedParamSet* unpatchedParams, LFOType& modFXLFOWaveType,
                                 int32_t& modFXDelayOffset, int32_t& thisModFXDelayDepth) const {
	modFXDelayOffset = multiply_32x32_rshift32(
	    kModFXMaxDelay,
	    (unpatchedParams->getValue(deluge::modulation::params::UNPATCHED_MOD_FX_OFFSET) >> 1) + 1073741824);
	thisModFXDelayDepth = multiply_32x32_rshift32(modFXDelayOffset, modFXDepth) << 2;
	if (modFXType == ModFXType::DIMENSION) {
		modFXLFOWaveType = LFOType::TRIANGLE;
	}
	else {
		modFXLFOWaveType = LFOType::SINE;
	}

	*postFXVolume = multiply_32x32_rshift32(*postFXVolume, 1518500250) << 1; // Divide by sqrt(2)
}
void ModFXProcessor::setupModFXWFeedback(const ModFXType& modFXType, int32_t modFXDepth, int32_t* postFXVolume,
                                         UnpatchedParamSet* unpatchedParams, LFOType& modFXLFOWaveType,
                                         int32_t& modFXDelayOffset, int32_t& thisModFXDelayDepth,
                                         int32_t& feedback) const {
	int32_t a = unpatchedParams->getValue(deluge::modulation::params::UNPATCHED_MOD_FX_FEEDBACK) >> 1;
	int32_t b = 2147483647 - ((a + 1073741824) >> 2) * 3;
	int32_t c = multiply_32x32_rshift32(b, b);
	int32_t d = multiply_32x32_rshift32(b, c);

	feedback = 2147483648 - (d << 2);

	// Adjust volume for flanger feedback
	int32_t squared = multiply_32x32_rshift32(feedback, feedback) << 1;
	int32_t squared2 = multiply_32x32_rshift32(squared, squared) << 1;
	squared2 = multiply_32x32_rshift32(squared2, squared) << 1;
	squared2 = (multiply_32x32_rshift32(squared2, squared2) >> 4)
	           * 23; // 22 // Make bigger to have more of a volume cut happen at high resonance
	//*postFXVolume = (multiply_32x32_rshift32(*postFXVolume, 2147483647 - squared2) >> 1) * 3;
	*postFXVolume = multiply_32x32_rshift32(*postFXVolume, 2147483647 - squared2);

	if (modFXType == ModFXType::FLANGER) {
		*postFXVolume <<= 1;
		modFXDelayOffset = kFlangerOffset;
		thisModFXDelayDepth = kFlangerAmplitude;
		modFXLFOWaveType = LFOType::TRIANGLE;
	}
	else if (modFXType == ModFXType::WARBLE) {
		*postFXVolume <<= 1;
		modFXDelayOffset = kFlangerOffset;
		modFXDelayOffset += multiply_32x32_rshift32(
		    kFlangerOffset, (unpatchedParams->getValue(deluge::modulation::params::UNPATCHED_MOD_FX_OFFSET)));
		thisModFXDelayDepth = multiply_32x32_rshift32(modFXDelayOffset, modFXDepth) << 1;
		modFXLFOWaveType = LFOType::WARBLER;
	}

	else { // Phaser
		modFXLFOWaveType = LFOType::SINE;
	}
}
template <ModFXType modFXType>
void ModFXProcessor::processModFXBuffer(std::span<StereoSample> buffer, int32_t modFXRate, int32_t modFXDepth,
                                        LFOType& modFXLFOWaveType, int32_t modFXDelayOffset,
                                        int32_t thisModFXDelayDepth, int32_t feedback, bool stereo) {
	if constexpr (modFXType == ModFXType::PHASER) {
		for (StereoSample& sample : buffer) {
			int32_t lfo = modFXLFO.render(1, modFXLFOWaveType, modFXRate);
			sample = processOnePhaserSample(sample, modFXDepth, feedback, lfo);
		}
		return;
	}

	for (StereoSample& sample : buffer) {
		auto [lfo1, lfo2] = processModLFOs<modFXType>(modFXRate, modFXLFOWaveType);
		sample = stereo ? processOneModFXSample<modFXType, true>(sample, modFXDelayOffset, thisModFXDelayDepth,
		                                                         feedback, lfo1, lfo2)
		                : processOneModFXSample<modFXType, false>(sample, modFXDelayOffset, thisModFXDelayDepth,
		                                                          feedback, lfo1, -lfo1);
	}
}

template <ModFXType modFXType>
std::pair<int32_t, int32_t> ModFXProcessor::processModLFOs(int32_t modFXRate, LFOType modFXLFOWaveType) {
	int32_t lfo1 = modFXLFO.render(1, modFXLFOWaveType, modFXRate);
	int32_t lfo2 = 0;
	// anymore and they get audibly out of sync, this just sounds wobblier
	constexpr q31_t width = 0.97 * ONE_Q31;
	if constexpr (modFXType == ModFXType::WARBLE) {
		// this needs a second lfo because it's a random process - we can't flip it to make a second sample but
		// these will always be different anyway

		lfo2 = modFXLFOStereo.render(1, modFXLFOWaveType, multiply_32x32_rshift32(modFXRate, width) << 1);
	}
	else {
		lfo2 = -lfo1;
	}
	return {lfo1, lfo2};
}

template <ModFXType modFXType, bool stereo>
StereoSample ModFXProcessor::processOneModFXSample(StereoSample sample, int32_t modFXDelayOffset,
                                                   int32_t thisModFXDelayDepth, int32_t feedback, int32_t lfoOutput,
                                                   int32_t lfo2Output) {
	int32_t delayTime = multiply_32x32_rshift32(lfoOutput, thisModFXDelayDepth) + modFXDelayOffset;

	int32_t strength2 = (delayTime & 65535) << 15;
	int32_t strength1 = (65535 << 15) - strength2;
	int32_t sample1Pos = modFXBufferWriteIndex - ((delayTime) >> 16);

	int32_t scaledValue1L =
	    multiply_32x32_rshift32_rounded(modFXBuffer[sample1Pos & kModFXBufferIndexMask].l, strength1);
	int32_t scaledValue2L =
	    multiply_32x32_rshift32_rounded(modFXBuffer[(sample1Pos - 1) & kModFXBufferIndexMask].l, strength2);
	int32_t modFXOutputL = scaledValue1L + scaledValue2L;

	if constexpr (stereo || modFXType == ModFXType::DIMENSION || modFXType == ModFXType::WARBLE) {
		delayTime = multiply_32x32_rshift32(lfo2Output, thisModFXDelayDepth) + modFXDelayOffset;
		strength2 = (delayTime & 65535) << 15;
		strength1 = (65535 << 15) - strength2;
		sample1Pos = modFXBufferWriteIndex - ((delayTime) >> 16);
	}

	int32_t scaledValue1R =
	    multiply_32x32_rshift32_rounded(modFXBuffer[sample1Pos & kModFXBufferIndexMask].r, strength1);
	int32_t scaledValue2R =
	    multiply_32x32_rshift32_rounded(modFXBuffer[(sample1Pos - 1) & kModFXBufferIndexMask].r, strength2);
	int32_t modFXOutputR = scaledValue1R + scaledValue2R;

	// feedback also controls the mix? Weird but ok, I guess it makes it work on one knob
	if constexpr (modFXType == ModFXType::FLANGER) {
		modFXOutputL = multiply_32x32_rshift32_rounded(modFXOutputL, feedback) << 2;
		modFXBuffer[modFXBufferWriteIndex].l = modFXOutputL + sample.l; // Feedback
		modFXOutputR = multiply_32x32_rshift32_rounded(modFXOutputR, feedback) << 2;
		modFXBuffer[modFXBufferWriteIndex].r = modFXOutputR + sample.r; // Feedback
	}
	else if constexpr (modFXType == ModFXType::WARBLE) {
		auto fback = multiply_32x32_rshift32_rounded(modFXOutputL, feedback);
		modFXBuffer[modFXBufferWriteIndex].l = fback + sample.l; // Feedback
		fback = multiply_32x32_rshift32_rounded(modFXOutputR, feedback);
		modFXBuffer[modFXBufferWriteIndex].r = fback + sample.r; // Feedback

		modFXOutputL <<= 1;
		modFXOutputR <<= 1;
	}
	else { // Chorus, Dimension
		modFXOutputL <<= 1;
		modFXBuffer[modFXBufferWriteIndex].l = sample.l; // Feedback
		modFXOutputR <<= 1;
		modFXBuffer[modFXBufferWriteIndex].r = sample.r; // Feedback
	}

	if constexpr (modFXType == ModFXType::DIMENSION || modFXType == ModFXType::WARBLE) {
		sample.l = modFXOutputL << 1;
		sample.r = modFXOutputR << 1;
	}
	else {
		sample.l += modFXOutputL;
		sample.r += modFXOutputR;
	}

	modFXBufferWriteIndex = (modFXBufferWriteIndex + 1) & kModFXBufferIndexMask;
	return sample;
}

StereoSample ModFXProcessor::processOnePhaserSample(StereoSample sample, int32_t modFXDepth, int32_t feedback,
                                                    int32_t lfoOutput) { // "1" is sorta represented by 1073741824 here
	int32_t _a1 =
	    1073741824 - multiply_32x32_rshift32_rounded((((uint32_t)lfoOutput + (uint32_t)2147483648) >> 1), modFXDepth);

	phaserMemory.l = sample.l + (multiply_32x32_rshift32_rounded(phaserMemory.l, feedback) << 1);
	phaserMemory.r = sample.r + (multiply_32x32_rshift32_rounded(phaserMemory.r, feedback) << 1);

	// Do the allpass filters
	for (auto& sample : allpassMemory) {
		StereoSample whatWasInput = phaserMemory;

		phaserMemory.l = (multiply_32x32_rshift32_rounded(phaserMemory.l, -_a1) << 2) + sample.l;
		sample.l = (multiply_32x32_rshift32_rounded(phaserMemory.l, _a1) << 2) + whatWasInput.l;

		phaserMemory.r = (multiply_32x32_rshift32_rounded(phaserMemory.r, -_a1) << 2) + sample.r;
		sample.r = (multiply_32x32_rshift32_rounded(phaserMemory.r, _a1) << 2) + whatWasInput.r;
	}

	sample.l += phaserMemory.l;
	sample.r += phaserMemory.r;

	return sample;
}

void ModFXProcessor::processTape(std::span<StereoSample> buffer, int32_t modFXRate, int32_t modFXDepth,
                                 UnpatchedParamSet* unpatchedParams) {
	if (!modFXBuffer) {
		setupBuffer();
		if (!modFXBuffer) {
			return;
		}
	}

	// Depth (0..1) -> variable wow & flutter pitch excursion
	float depth = std::clamp(static_cast<float>(modFXDepth) / static_cast<float>(ONE_Q31), 0.0f, 1.0f);
	// Rate -> wow 0.35..2.8 Hz, flutter 7.37x wow
	float wowHz = rateToHz(modFXRate, 0.35f, 2.8f);
	float flutterHz = wowHz * 7.37f;
	float wowInc = kTwoPi * wowHz / static_cast<float>(kSampleRate);
	float flutterInc = kTwoPi * flutterHz / static_cast<float>(kSampleRate);

	// Feedback param -> asymmetric tape saturation drive (1.0x .. 5.5x)
	float satParam = unpatchedToUnit(unpatchedParams->getValue(deluge::modulation::params::UNPATCHED_MOD_FX_FEEDBACK));
	float drive = 1.0f + satParam * 4.5f;
	float bias = 0.08f + satParam * 0.22f; // asymmetry for 2nd-harmonic tape warmth
	float biasOffset = fastTanh(bias);
	float invDriveNorm = 1.0f / std::max(0.5f, fastTanh(drive * 0.85f));

	// Offset param -> tape tone / HF damping + bias-coupled roll-off from saturation drive
	float toneParam = unpatchedToUnit(unpatchedParams->getValue(deluge::modulation::params::UNPATCHED_MOD_FX_OFFSET));
	float cutoffHz = 16000.0f * std::pow(0.125f, toneParam) * (1.0f - satParam * 0.42f);
	float lpCoeff = 1.0f - std::exp(-kTwoPi * std::max(800.0f, cutoffHz) / static_cast<float>(kSampleRate));
	// Head-bump (~75 Hz shelf) & subsonic DC-block (~22 Hz)
	constexpr float kBumpCoeff = 0.0106f;
	constexpr float kDcCoeff = 0.0031f;
	float bumpGain = 0.16f + satParam * 0.14f;

	// Subtle tape hiss scaled with saturation
	float hissAmp = satParam * 0.0025f;

	constexpr float kCenterDelay = 200.0f;
	float wowExcursion = depth * 120.0f;
	float flutterExcursion = depth * 18.0f;

	for (StereoSample& sample : buffer) {
		// Write dry sample into circular delay buffer
		modFXBuffer[modFXBufferWriteIndex] = sample;

		// Dual-oscillator wow + flutter with slight stereo azimuth offset
		float wowL = std::sin(tapeWowPhase);
		float wowR = std::sin(tapeWowPhase + 0.22f);
		float flutL = std::sin(tapeFlutterPhase) * 0.7f + std::sin(tapeFlutterPhase * 1.618f) * 0.3f;
		float flutR = std::sin(tapeFlutterPhase + 0.45f) * 0.7f + std::sin(tapeFlutterPhase * 1.618f + 0.31f) * 0.3f;

		float delayL = std::clamp(kCenterDelay + wowL * wowExcursion + flutL * flutterExcursion, 2.0f,
		                          static_cast<float>(kModFXBufferSize - 3));
		float delayR = std::clamp(kCenterDelay + wowR * wowExcursion + flutR * flutterExcursion, 2.0f,
		                          static_cast<float>(kModFXBufferSize - 3));

		auto readInterp = [&](float d, bool right) -> float {
			int32_t dInt = static_cast<int32_t>(d);
			float frac = d - static_cast<float>(dInt);
			uint16_t idx0 = (modFXBufferWriteIndex - dInt) & kModFXBufferIndexMask;
			uint16_t idx1 = (modFXBufferWriteIndex - dInt - 1) & kModFXBufferIndexMask;
			float s0 = static_cast<float>(right ? modFXBuffer[idx0].r : modFXBuffer[idx0].l);
			float s1 = static_cast<float>(right ? modFXBuffer[idx1].r : modFXBuffer[idx1].l);
			return (s0 + frac * (s1 - s0)) * kBusNorm;
		};

		float inL = readInterp(delayL, false);
		float inR = readInterp(delayR, true);

		// Add subtle tape hiss before saturation
		float nL = (static_cast<float>(static_cast<int32_t>(nextRand())) / 2147483648.0f) * hissAmp;
		float nR = (static_cast<float>(static_cast<int32_t>(nextRand())) / 2147483648.0f) * hissAmp;

		// Asymmetric tape saturation
		float satL = (satParam > 0.005f) ? (fastTanh((inL + nL) * drive + bias) - biasOffset) * invDriveNorm : (inL + nL);
		float satR = (satParam > 0.005f) ? (fastTanh((inR + nR) * drive + bias) - biasOffset) * invDriveNorm : (inR + nR);

		// Tape head HF roll-off + 75 Hz head-bump
		tapeLpL += lpCoeff * (satL - tapeLpL);
		tapeLpR += lpCoeff * (satR - tapeLpR);
		tapeDcHpL += kDcCoeff * (tapeLpL - tapeDcHpL);
		tapeDcHpR += kDcCoeff * (tapeLpR - tapeDcHpR);
		float cleanL = tapeLpL - tapeDcHpL;
		float cleanR = tapeLpR - tapeDcHpR;
		tapeBumpLpL += kBumpCoeff * (cleanL - tapeBumpLpL);
		tapeBumpLpR += kBumpCoeff * (cleanR - tapeBumpLpR);
		float outL = cleanL + tapeBumpLpL * bumpGain;
		float outR = cleanR + tapeBumpLpR * bumpGain;

		sample.l = static_cast<q31_t>(std::clamp(outL * kBusScale, -2147483000.0f, 2147483000.0f));
		sample.r = static_cast<q31_t>(std::clamp(outR * kBusScale, -2147483000.0f, 2147483000.0f));

		tapeWowPhase += wowInc;
		if (tapeWowPhase >= kTwoPi) {
			tapeWowPhase -= kTwoPi;
		}
		tapeFlutterPhase += flutterInc;
		if (tapeFlutterPhase >= kTwoPi) {
			tapeFlutterPhase -= kTwoPi;
		}
		modFXBufferWriteIndex = (modFXBufferWriteIndex + 1) & kModFXBufferIndexMask;
	}
}

void ModFXProcessor::processVinyl(std::span<StereoSample> buffer, int32_t modFXRate, int32_t modFXDepth,
                                  UnpatchedParamSet* unpatchedParams) {
	if (!modFXBuffer) {
		setupBuffer();
		if (!modFXBuffer) {
			return;
		}
	}

	// Depth -> Crackle & Pop density/level
	float crackleLevel = std::clamp(static_cast<float>(modFXDepth) / static_cast<float>(ONE_Q31), 0.0f, 1.0f);
	// Rate -> Turntable warp speed (0.45 .. 1.8 Hz) + crackle density multiplier
	float warpHz = rateToHz(modFXRate, 0.45f, 1.8f);
	float warpInc = kTwoPi * warpHz / static_cast<float>(kSampleRate);
	// Feedback -> Hiss / surface noise level
	float hissLevel = unpatchedToUnit(unpatchedParams->getValue(deluge::modulation::params::UNPATCHED_MOD_FX_FEEDBACK));
	// Offset -> Warp depth & wear (HF roll-off)
	float wearParam = unpatchedToUnit(unpatchedParams->getValue(deluge::modulation::params::UNPATCHED_MOD_FX_OFFSET));

	float warpExcursion = wearParam * 45.0f;
	float toneCutoffHz = 17500.0f * std::pow(0.16f, wearParam);
	float toneLpCoeff = 1.0f - std::exp(-kTwoPi * toneCutoffHz / static_cast<float>(kSampleRate));

	// Hiss 1-pole warmth filter (~3.8 kHz)
	constexpr float hissLpCoeff = 0.42f;
	// Crackle trigger probability per sample (~3..22 crackles/sec)
	uint32_t crackleProb = static_cast<uint32_t>(crackleLevel * (400000.0f + warpHz * 250000.0f));
	// Pop trigger probability per sample (~0.3..1.8 pops/sec)
	uint32_t popProb = static_cast<uint32_t>(crackleLevel * 110000.0f);

	constexpr float kCenterDelay = 80.0f;

	for (StereoSample& sample : buffer) {
		modFXBuffer[modFXBufferWriteIndex] = sample;

		// Turntable off-center pitch warp + periodic belt-sag dip at high wear
		float warpMod = std::sin(vinylWarpPhase);
		float sag = (wearParam > 0.65f) ? std::max(0.0f, std::sin(vinylWarpPhase * 0.25f) - 0.72f) * (wearParam - 0.65f) * 380.0f : 0.0f;
		float delay = std::clamp(kCenterDelay + warpMod * warpExcursion + sag, 2.0f,
		                         static_cast<float>(kModFXBufferSize - 3));
		int32_t dInt = static_cast<int32_t>(delay);
		float frac = delay - static_cast<float>(dInt);
		uint16_t idx0 = (modFXBufferWriteIndex - dInt) & kModFXBufferIndexMask;
		uint16_t idx1 = (modFXBufferWriteIndex - dInt - 1) & kModFXBufferIndexMask;

		float inL = (static_cast<float>(modFXBuffer[idx0].l)
		             + frac * static_cast<float>(modFXBuffer[idx1].l - modFXBuffer[idx0].l))
		            * kBusNorm;
		float inR = (static_cast<float>(modFXBuffer[idx0].r)
		             + frac * static_cast<float>(modFXBuffer[idx1].r - modFXBuffer[idx0].r))
		            * kBusNorm;

		// Wear HF damping
		vinylToneLpL += toneLpCoeff * (inL - vinylToneLpL);
		vinylToneLpR += toneLpCoeff * (inR - vinylToneLpR);

		// Surface hiss (warmed white noise)
		float wL = static_cast<float>(static_cast<int32_t>(nextRand())) / 2147483648.0f;
		float wR = static_cast<float>(static_cast<int32_t>(nextRand())) / 2147483648.0f;
		vinylHissLpL += hissLpCoeff * (wL - vinylHissLpL);
		vinylHissLpR += hissLpCoeff * (wR - vinylHissLpR);
		float hissAmp = hissLevel * 0.035f;

		// Micro-crackle impulses
		uint32_t rCrackle = nextRand();
		if (rCrackle < crackleProb) {
			float amp = (static_cast<float>(nextRand() & 0xFFFFu) / 65535.0f) * 0.14f * crackleLevel;
			if (nextRand() & 1u) {
				vinylCrackleEnvL += (nextRand() & 2u) ? amp : -amp;
			}
			else {
				vinylCrackleEnvR += (nextRand() & 2u) ? amp : -amp;
			}
		}
		vinylCrackleEnvL *= 0.88f;
		vinylCrackleEnvR *= 0.88f;

		// Larger vinyl pops (click + short low-mid body thump)
		uint32_t rPop = nextRand();
		if (rPop < popProb) {
			float sign = (nextRand() & 1u) ? 1.0f : -1.0f;
			float amp = (0.18f + 0.25f * (static_cast<float>(nextRand() & 0xFFFFu) / 65535.0f)) * crackleLevel;
			vinylPopEnv += sign * amp;
			vinylPopBody += sign * amp * 0.35f;
		}
		vinylPopEnv *= 0.94f;
		// Damped 2-pole resonance for pop thump
		float nextBody = 1.94f * vinylPopBody - 0.96f * vinylPopBodyPrev;
		vinylPopBodyPrev = vinylPopBody;
		vinylPopBody = nextBody;
		float popOut = vinylPopEnv + vinylPopBody * 0.5f;

		float crackleL = vinylCrackleEnvL + vinylCrackleEnvR * 0.25f;
		float crackleR = vinylCrackleEnvR + vinylCrackleEnvL * 0.25f;
		float outL = vinylToneLpL + vinylHissLpL * hissAmp + crackleL + popOut;
		float outR = vinylToneLpR + vinylHissLpR * hissAmp + crackleR + popOut * 0.82f;

		sample.l = static_cast<q31_t>(std::clamp(outL * kBusScale, -2147483000.0f, 2147483000.0f));
		sample.r = static_cast<q31_t>(std::clamp(outR * kBusScale, -2147483000.0f, 2147483000.0f));

		vinylWarpPhase += warpInc;
		if (vinylWarpPhase >= kTwoPi) {
			vinylWarpPhase -= kTwoPi;
		}
		modFXBufferWriteIndex = (modFXBufferWriteIndex + 1) & kModFXBufferIndexMask;
	}
}

void ModFXProcessor::processWidener(std::span<StereoSample> buffer, int32_t modFXRate, int32_t modFXDepth,
                                    UnpatchedParamSet* unpatchedParams) {
	if (!modFXBuffer) {
		setupBuffer();
		if (!modFXBuffer) {
			return;
		}
	}

	float width = std::clamp(static_cast<float>(modFXDepth) / static_cast<float>(ONE_Q31), 0.0f, 1.0f);
	float lfoHz = rateToHz(modFXRate, 0.15f, 1.5f);
	float lfoInc = kTwoPi * lfoHz / static_cast<float>(kSampleRate);
	float delayParam = unpatchedToUnit(unpatchedParams->getValue(deluge::modulation::params::UNPATCHED_MOD_FX_FEEDBACK));
	float baseDelay = 22.0f + delayParam * 770.0f;
	float xoverParam = unpatchedToUnit(unpatchedParams->getValue(deluge::modulation::params::UNPATCHED_MOD_FX_OFFSET));
	float xoverHz = 80.0f + xoverParam * 220.0f;
	float xoverCoeff = 1.0f - std::exp(-kTwoPi * xoverHz / static_cast<float>(kSampleRate));

	float sideGain = 1.0f + width * 1.15f;
	float haasWet = width * 0.45f;

	for (StereoSample& sample : buffer) {
		modFXBuffer[modFXBufferWriteIndex] = sample;

		float inL = static_cast<float>(sample.l) * kBusNorm;
		float inR = static_cast<float>(sample.r) * kBusNorm;

		float mid = 0.5f * (inL + inR);
		float side = 0.5f * (inL - inR);
		widenerBassLp += xoverCoeff * (mid - widenerBassLp);
		float midHigh = mid - widenerBassLp;

		float d = std::clamp(baseDelay + std::sin(widenerLfoPhase) * (width * 18.0f), 2.0f,
		                     static_cast<float>(kModFXBufferSize - 3));
		int32_t dInt = static_cast<int32_t>(d);
		float frac = d - static_cast<float>(dInt);
		uint16_t idx0 = (modFXBufferWriteIndex - dInt) & kModFXBufferIndexMask;
		uint16_t idx1 = (modFXBufferWriteIndex - dInt - 1) & kModFXBufferIndexMask;
		float delayedR = (static_cast<float>(modFXBuffer[idx0].r)
		                  + frac * static_cast<float>(modFXBuffer[idx1].r - modFXBuffer[idx0].r))
		                 * kBusNorm;
		float delayedHighR = delayedR - widenerBassLp;

		float wideSide = side * sideGain;
		float outL = widenerBassLp + midHigh + wideSide;
		float outR = widenerBassLp + (midHigh * (1.0f - haasWet) + delayedHighR * haasWet) - wideSide;

		sample.l = static_cast<q31_t>(std::clamp(outL * kBusScale, -2147483000.0f, 2147483000.0f));
		sample.r = static_cast<q31_t>(std::clamp(outR * kBusScale, -2147483000.0f, 2147483000.0f));

		widenerLfoPhase += lfoInc;
		if (widenerLfoPhase >= kTwoPi) {
			widenerLfoPhase -= kTwoPi;
		}
		modFXBufferWriteIndex = (modFXBufferWriteIndex + 1) & kModFXBufferIndexMask;
	}
}

void ModFXProcessor::resetMemory() {
	if (modFXBuffer) {
		memset(modFXBuffer, 0, kModFXBufferSize * sizeof(StereoSample));
	}

	else {
		memset(allpassMemory, 0, sizeof(allpassMemory));
		memset(&phaserMemory, 0, sizeof(phaserMemory));
	}
	tapeLpL = tapeLpR = 0.0f;
	tapeBumpLpL = tapeBumpLpR = 0.0f;
	tapeDcHpL = tapeDcHpR = 0.0f;
	widenerBassLp = 0.0f;
	vinylHissLpL = vinylHissLpR = 0.0f;
	vinylCrackleEnvL = vinylCrackleEnvR = 0.0f;
	vinylPopEnv = vinylPopBody = vinylPopBodyPrev = 0.0f;
	vinylToneLpL = vinylToneLpR = 0.0f;
}

void ModFXProcessor::setupBuffer() {
	if (!modFXBuffer) {
		modFXBuffer = (StereoSample*)delugeAlloc(kModFXBufferSize * sizeof(StereoSample));
		if (modFXBuffer) {
			memset(modFXBuffer, 0, kModFXBufferSize * sizeof(StereoSample));
		}
	}
}
void ModFXProcessor::disableBuffer() {
	if (modFXBuffer) {
		delugeDealloc(modFXBuffer);
		modFXBuffer = nullptr;
	}
}
