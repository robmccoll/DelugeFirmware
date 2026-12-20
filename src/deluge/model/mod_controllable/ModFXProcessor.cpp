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
#include "OSLikeStuff/scheduler_api.h"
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

inline float fastSinRad(float x) {
	constexpr float kInvTwoPi = 0.15915494309189535f;
	constexpr float kTwoPi = 6.2831853071795865f;
	constexpr float kPi = 3.1415926535897932f;
	x -= kTwoPi * std::floor((x + kPi) * kInvTwoPi);
	constexpr float B = 1.2732395447351628f;  // 4 / pi
	constexpr float C = -0.4052847345693511f; // -4 / pi^2
	float y = B * x + C * x * std::abs(x);
	return 0.225f * (y * std::abs(y) - y) + y;
}

inline float fastTanh(float x) {
	float xc = std::clamp(x, -3.0f, 3.0f);
	float x2 = xc * xc;
	return xc * (27.0f + x2) / (27.0f + 9.0f * x2);
}

inline float unpatchedToUnit(int32_t v) {
	return std::clamp((static_cast<float>(v) + 2147483648.0f) / 4294967296.0f, 0.0f, 1.0f);
}

inline float customDepthToUnit(int32_t modFXDepth) {
	// Exact unmodulated GLOBAL_MOD_FX_DEPTH range: getFinalParameterValueLinear(526133494, [-2^29..+2^29]) = [0..1,052,266,988]
	return std::clamp(static_cast<float>(modFXDepth) * (1.0f / 1052266988.0f), 0.0f, 1.0f);
}

inline float customRateToUnit(int32_t modFXRate) {
	// Exact unmodulated GLOBAL_MOD_FX_RATE range: getFinalParameterValueExp(121739, [-2^29..+2^29]) ≈ [475 .. 31,165,184]
	if (modFXRate <= 475) {
		return 0.0f;
	}
	constexpr float kLogMin = 8.893f;       // log2(475.54)
	constexpr float kInvLogSpan = 1.0f / 16.0f;
	return std::clamp((std::log2(static_cast<float>(modFXRate)) - kLogMin) * kInvLogSpan, 0.0f, 1.0f);
}

inline float rateToHz(int32_t modFXRate, float minHz, float maxHz) {
	return minHz + customRateToUnit(modFXRate) * (maxHz - minHz);
}
} // namespace

/// NOT GRAIN! - this only does the comb filter based mod fx
int32_t ModFXProcessor::getEffOffset(UnpatchedParamSet* unpatchedParams) const {
	if (useAbsoluteParams_) {
		return curModFXOffsetMod;
	}
	int64_t v = static_cast<int64_t>(unpatchedParams->getValue(deluge::modulation::params::UNPATCHED_MOD_FX_OFFSET)) + curModFXOffsetMod;
	return static_cast<int32_t>(std::clamp<int64_t>(v, -2147483648LL, 2147483647LL));
}
int32_t ModFXProcessor::getEffFeedback(UnpatchedParamSet* unpatchedParams) const {
	if (useAbsoluteParams_) {
		return curModFXFeedbackMod;
	}
	int64_t v = static_cast<int64_t>(unpatchedParams->getValue(deluge::modulation::params::UNPATCHED_MOD_FX_FEEDBACK)) + curModFXFeedbackMod;
	return static_cast<int32_t>(std::clamp<int64_t>(v, -2147483648LL, 2147483647LL));
}
void ModFXProcessor::processModFX(std::span<StereoSample> buffer, const ModFXType& modFXType, int32_t modFXRate,
                                  int32_t modFXDepth, int32_t* postFXVolume, UnpatchedParamSet* unpatchedParams,
                                  bool anySoundComingIn, int32_t modFXOffsetMod, int32_t modFXFeedbackMod, bool useAbsoluteParams) {
	curModFXOffsetMod = modFXOffsetMod;
	curModFXFeedbackMod = modFXFeedbackMod;
	useAbsoluteParams_ = useAbsoluteParams;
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
		if (modFXType == ModFXType::AUTOWAH) {
			processAutoWah(buffer, modFXRate, modFXDepth, unpatchedParams);
			return;
		}
		if (modFXType == ModFXType::TRANSIENT) {
			processTransient(buffer, modFXRate, modFXDepth, unpatchedParams);
			return;
		}
		if (modFXType == ModFXType::LOFI_CRUSH) {
			processLofiCrush(buffer, modFXRate, modFXDepth, unpatchedParams);
			return;
		}
		if (modFXType == ModFXType::ROTARY) {
			processRotary(buffer, modFXRate, modFXDepth, unpatchedParams);
			return;
		}
		if (modFXType == ModFXType::SAT_FUZZ) {
			processSatFuzz(buffer, modFXRate, modFXDepth, unpatchedParams);
			return;
		}
		if (modFXType == ModFXType::VOCODER || modFXType == ModFXType::PITCH_SHIFT
		    || modFXType == ModFXType::ENSEMBLE || modFXType == ModFXType::GLUE_EQ
		    || modFXType == ModFXType::GLITCH_STUT) {
			processElectronicFX(modFXType, buffer, modFXRate, modFXDepth, unpatchedParams);
			return;
		}
		if (modFXType == ModFXType::DRIFT || modFXType == ModFXType::BLOOM || modFXType == ModFXType::CAB_SIM) {
			processAmbientFX(modFXType, buffer, modFXRate, modFXDepth, unpatchedParams);
			return;
		}
		if (modFXType == ModFXType::LPG || modFXType == ModFXType::SPECTRAL || modFXType == ModFXType::FREQ_SHIFT) {
			processWestCoastFX(modFXType, buffer, modFXRate, modFXDepth, unpatchedParams);
			return;
		}
		if (modFXType == ModFXType::OTT || modFXType == ModFXType::DISPERSER || modFXType == ModFXType::VOWEL_COMB) {
			processDubstepFX(modFXType, buffer, modFXRate, modFXDepth, unpatchedParams);
			return;
		}
		if (modFXType == ModFXType::TAPE_STOP) {
			processTapeStopFX(buffer, modFXRate, modFXDepth, unpatchedParams);
			return;
		}
		if (modFXType == ModFXType::TREMOLO || modFXType == ModFXType::FREEZE || modFXType == ModFXType::WHAMMY) {
			processPedalFX(modFXType, buffer, modFXRate, modFXDepth, unpatchedParams);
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
		case ModFXType::AUTOWAH:
		case ModFXType::TRANSIENT:
		case ModFXType::LOFI_CRUSH:
		case ModFXType::ROTARY:
		case ModFXType::SAT_FUZZ:
		case ModFXType::VOCODER:
		case ModFXType::PITCH_SHIFT:
		case ModFXType::ENSEMBLE:
		case ModFXType::GLUE_EQ:
		case ModFXType::GLITCH_STUT:
		case ModFXType::DRIFT:
		case ModFXType::BLOOM:
		case ModFXType::CAB_SIM:
		case ModFXType::LPG:
		case ModFXType::SPECTRAL:
		case ModFXType::FREQ_SHIFT:
		case ModFXType::OTT:
		case ModFXType::DISPERSER:
		case ModFXType::VOWEL_COMB:
		case ModFXType::TAPE_STOP:
		case ModFXType::TREMOLO:
		case ModFXType::FREEZE:
		case ModFXType::WHAMMY:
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
	    (getEffOffset(unpatchedParams) >> 1) + 1073741824);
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
	int32_t a = getEffFeedback(unpatchedParams) >> 1;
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
		    kFlangerOffset, (getEffOffset(unpatchedParams)));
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
	float depth = customDepthToUnit(modFXDepth);
	// Rate -> wow 0.35..2.8 Hz, flutter 7.37x wow
	float wowHz = rateToHz(modFXRate, 0.35f, 2.8f);
	float flutterHz = wowHz * 7.37f;
	float wowInc = kTwoPi * wowHz / static_cast<float>(kSampleRate);
	float flutterInc = kTwoPi * flutterHz / static_cast<float>(kSampleRate);

	// Feedback param -> asymmetric tape saturation drive (1.0x .. 5.5x)
	float satParam = unpatchedToUnit(getEffFeedback(unpatchedParams));
	float drive = 1.0f + satParam * 4.5f;
	float bias = 0.08f + satParam * 0.22f; // asymmetry for 2nd-harmonic tape warmth
	float biasOffset = fastTanh(bias);
	float invDriveNorm = 1.0f / (1.0f + satParam * 1.4f);

	// Offset param -> tape tone / HF damping + bias-coupled roll-off from saturation drive
	float toneParam = unpatchedToUnit(getEffOffset(unpatchedParams));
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
		float wowL = fastSinRad(tapeWowPhase);
		float wowR = fastSinRad(tapeWowPhase + 0.22f);
		float flutL = fastSinRad(tapeFlutterPhase) * 0.7f + fastSinRad(tapeFlutterPhase * 1.618f) * 0.3f;
		float flutR = fastSinRad(tapeFlutterPhase + 0.45f) * 0.7f + fastSinRad(tapeFlutterPhase * 1.618f + 0.31f) * 0.3f;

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
	float crackleLevel = customDepthToUnit(modFXDepth);
	// Rate -> Turntable warp speed (0.45 .. 1.8 Hz) + crackle density multiplier
	float warpHz = rateToHz(modFXRate, 0.45f, 1.8f);
	float warpInc = kTwoPi * warpHz / static_cast<float>(kSampleRate);
	// Feedback -> Hiss / surface noise level
	float hissLevel = unpatchedToUnit(getEffFeedback(unpatchedParams));
	// Offset -> Warp depth & wear (HF roll-off)
	float wearParam = unpatchedToUnit(getEffOffset(unpatchedParams));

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
		float warpMod = fastSinRad(vinylWarpPhase);
		float sag = (wearParam > 0.65f) ? std::max(0.0f, fastSinRad(vinylWarpPhase * 0.25f) - 0.72f) * (wearParam - 0.65f) * 380.0f : 0.0f;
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

	float width = customDepthToUnit(modFXDepth);
	float lfoHz = rateToHz(modFXRate, 0.15f, 1.5f);
	float lfoInc = kTwoPi * lfoHz / static_cast<float>(kSampleRate);
	float delayParam = unpatchedToUnit(getEffFeedback(unpatchedParams));
	float baseDelay = 22.0f + delayParam * 770.0f;
	float xoverParam = unpatchedToUnit(getEffOffset(unpatchedParams));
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

		float d = std::clamp(baseDelay + fastSinRad(widenerLfoPhase) * (width * 18.0f), 2.0f,
		                     static_cast<float>(kModFXBufferSize - 3));
		int32_t dInt = static_cast<int32_t>(d);
		float frac = d - static_cast<float>(dInt);
		uint16_t idx0 = (modFXBufferWriteIndex - dInt) & kModFXBufferIndexMask;
		uint16_t idx1 = (modFXBufferWriteIndex - dInt - 1) & kModFXBufferIndexMask;
		float delayedR = (static_cast<float>(modFXBuffer[idx0].r)
		                  + frac * static_cast<float>(modFXBuffer[idx1].r - modFXBuffer[idx0].r))
		                 * kBusNorm;
		widenerDelayedBassLp += xoverCoeff * (delayedR - widenerDelayedBassLp);
		float delayedHighR = delayedR - widenerDelayedBassLp;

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

void ModFXProcessor::processAutoWah(std::span<StereoSample> buffer, int32_t modFXRate, int32_t modFXDepth,
                                    UnpatchedParamSet* unpatchedParams) {
	// Depth -> envelope sweep amount
	float sens = customDepthToUnit(modFXDepth);
	// Rate -> envelope attack/release speed
	float speed = rateToHz(modFXRate, 0.0f, 1.0f);
	float attCoeff = 0.008f + speed * 0.045f;
	float relCoeff = 0.0005f + speed * 0.0045f;
	// Feedback -> resonance (Q)
	float resParam = unpatchedToUnit(getEffFeedback(unpatchedParams));
	float damp = 0.65f - resParam * 0.52f; // 0.65 (gentle) .. 0.13 (squelchy)
	// Offset -> base center cutoff (160 Hz .. 2200 Hz)
	float baseParam = unpatchedToUnit(getEffOffset(unpatchedParams));
	float baseHz = 160.0f * std::pow(13.75f, baseParam);

	for (StereoSample& sample : buffer) {
		float inL = static_cast<float>(sample.l) * kBusNorm;
		float inR = static_cast<float>(sample.r) * kBusNorm;

		float level = std::max(std::abs(inL), std::abs(inR));
		wahEnv += ((level > wahEnv) ? attCoeff : relCoeff) * (level - wahEnv);

		float fc = std::clamp(baseHz * (1.0f + wahEnv * sens * 14.0f), 120.0f, 11000.0f);
		float f = 2.0f * fastSinRad(3.14159265f * fc / static_cast<float>(kSampleRate));

		// 2-pass Chamberlin SVF (bandpass + warm lowpass blend)
		float hpL = inL - wahLpL - damp * wahBpL;
		wahBpL += f * hpL;
		wahLpL += f * wahBpL;

		float hpR = inR - wahLpR - damp * wahBpR;
		wahBpR += f * hpR;
		wahLpR += f * wahBpR;

		float outL = wahBpL * 0.72f + wahLpL * 0.35f;
		float outR = wahBpR * 0.72f + wahLpR * 0.35f;

		sample.l = static_cast<q31_t>(std::clamp(outL * kBusScale, -2147483000.0f, 2147483000.0f));
		sample.r = static_cast<q31_t>(std::clamp(outR * kBusScale, -2147483000.0f, 2147483000.0f));
	}
}

void ModFXProcessor::processTransient(std::span<StereoSample> buffer, int32_t modFXRate, int32_t modFXDepth,
                                      UnpatchedParamSet* unpatchedParams) {
	// Depth -> attack punch (+0..+12 dB equivalent)
	float punch = customDepthToUnit(modFXDepth);
	// Feedback -> sustain trim/boost (-0.8 .. +1.2)
	float sustParam = unpatchedToUnit(getEffFeedback(unpatchedParams));
	float sustainAmt = (sustParam - 0.5f) * 2.0f;
	// Rate -> slow release speed
	float relSpeed = rateToHz(modFXRate, 0.0f, 1.0f);
	// Offset -> detector sensitivity
	float sensParam = unpatchedToUnit(getEffOffset(unpatchedParams));
	float sensScale = 1.5f + sensParam * 5.0f;

	constexpr float kFastAtt = 0.025f;
	constexpr float kFastRel = 0.004f;
	float kSlowAtt = 0.0012f;
	float kSlowRel = 0.00018f + relSpeed * 0.0008f;

	for (StereoSample& sample : buffer) {
		float inL = static_cast<float>(sample.l) * kBusNorm;
		float inR = static_cast<float>(sample.r) * kBusNorm;
		float aL = std::abs(inL);
		float aR = std::abs(inR);

		transFastL += ((aL > transFastL) ? kFastAtt : kFastRel) * (aL - transFastL);
		transSlowL += ((aL > transSlowL) ? kSlowAtt : kSlowRel) * (aL - transSlowL);
		transFastR += ((aR > transFastR) ? kFastAtt : kFastRel) * (aR - transFastR);
		transSlowR += ((aR > transSlowR) ? kSlowAtt : kSlowRel) * (aR - transSlowR);

		auto calcGain = [&](float fast, float slow) -> float {
			float diff = (fast - slow) * sensScale;
			float attBoost = std::max(0.0f, diff) * (punch * 2.8f);
			float tailMod = (diff < 0.0f) ? (std::min(0.6f, -diff) * sustainAmt * 1.6f) : 0.0f;
			return std::clamp(1.0f + attBoost + tailMod, 0.2f, 3.2f);
		};

		float outL = fastTanh(inL * calcGain(transFastL, transSlowL));
		float outR = fastTanh(inR * calcGain(transFastR, transSlowR));

		sample.l = static_cast<q31_t>(std::clamp(outL * kBusScale, -2147483000.0f, 2147483000.0f));
		sample.r = static_cast<q31_t>(std::clamp(outR * kBusScale, -2147483000.0f, 2147483000.0f));
	}
}

void ModFXProcessor::processLofiCrush(std::span<StereoSample> buffer, int32_t modFXRate, int32_t modFXDepth,
                                      UnpatchedParamSet* unpatchedParams) {
	// Depth -> companded bit reduction (16-bit down to 4-bit)
	float crush = customDepthToUnit(modFXDepth);
	// Rate -> sample-rate reduction (44.1 kHz down to ~1.8 kHz)
	float srrParam = rateToHz(modFXRate, 0.0f, 1.0f);
	float stepRate = 1.0f - srrParam * 0.955f; // phase increment per sample in (0.045 .. 1.0]
	// Feedback -> clock jitter amount
	float jitterAmt = unpatchedToUnit(getEffFeedback(unpatchedParams));
	// Offset -> SP-1200 / S950 analog pre/post warmth LP
	float warmth = unpatchedToUnit(getEffOffset(unpatchedParams));

	float levels = std::pow(2.0f, 15.0f - crush * 11.5f); // ~32768 down to ~11 levels
	float invLevels = 1.0f / levels;
	float preCoeff = 1.0f - std::exp(-kTwoPi * (16000.0f - warmth * 11500.0f) / static_cast<float>(kSampleRate));
	float postCoeff = 1.0f - std::exp(-kTwoPi * (14000.0f - warmth * 10500.0f) / static_cast<float>(kSampleRate));

	for (StereoSample& sample : buffer) {
		float inL = static_cast<float>(sample.l) * kBusNorm;
		float inR = static_cast<float>(sample.r) * kBusNorm;

		lofiPreLpL += preCoeff * (inL - lofiPreLpL);
		lofiPreLpR += preCoeff * (inR - lofiPreLpR);

		float jitter = (static_cast<float>(static_cast<int32_t>(nextRand())) / 2147483648.0f) * jitterAmt * 0.35f;
		lofiPhase += std::max(0.02f, stepRate * (1.0f + jitter));
		if (lofiPhase >= 1.0f) {
			lofiPhase -= 1.0f;
			// Fast rational mu-law-like companding quantizer (zero log/exp calls)
			auto quant = [&](float x) -> float {
				float xc = std::clamp(x, -1.0f, 1.0f);
				float sgn = (xc < 0.0f) ? -1.0f : 1.0f;
				float ax = std::abs(xc);
				float comp = (ax * 13.0f) / (1.0f + 12.0f * ax);
				float q = std::round(comp * levels) * invLevels;
				return sgn * (q / (13.0f - 12.0f * q));
			};
			lofiHoldL = quant(lofiPreLpL);
			lofiHoldR = quant(lofiPreLpR);
		}

		lofiPostLpL += postCoeff * (lofiHoldL - lofiPostLpL);
		lofiPostLpR += postCoeff * (lofiHoldR - lofiPostLpR);

		sample.l = static_cast<q31_t>(std::clamp(lofiPostLpL * kBusScale, -2147483000.0f, 2147483000.0f));
		sample.r = static_cast<q31_t>(std::clamp(lofiPostLpR * kBusScale, -2147483000.0f, 2147483000.0f));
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
	widenerBassLp = widenerDelayedBassLp = 0.0f;
	wahEnv = wahLpL = wahBpL = wahLpR = wahBpR = 0.0f;
	transFastL = transSlowL = transFastR = transSlowR = 0.0f;
	lofiPreLpL = lofiPreLpR = lofiHoldL = lofiHoldR = lofiPhase = lofiPostLpL = lofiPostLpR = 0.0f;
	vinylHissLpL = vinylHissLpR = 0.0f;
	vinylCrackleEnvL = vinylCrackleEnvR = 0.0f;
	vinylPopEnv = vinylPopBody = vinylPopBodyPrev = 0.0f;
	vinylToneLpL = vinylToneLpR = 0.0f;
	rotaryCrossLp = rotaryHornRearLpL = rotaryHornRearLpR = 0.0f;
	satFuzzState = {};
	vocoderState = {};
	pitchShiftState = {};
	ensembleState = {};
	glueEQState = {};
	glitchState = {};
	bloomState = {};
	driftState = {};
	cabSimState = {};
	lpgState = {};
	spectralState = {};
	freqShiftState = {};
	ottState = {};
	disperserState = {};
	vowelCombState = {};
	tapeStopState = {};
	tremoloState = {};
	freezeState = {};
	whammyState = {};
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

void ModFXProcessor::processRotary(std::span<StereoSample> buffer, int32_t modFXRate, int32_t modFXDepth,
                                   UnpatchedParamSet* unpatchedParams) {
	if (!modFXBuffer) {
		setupBuffer();
		if (!modFXBuffer) {
			return;
		}
	}

	float depth = customDepthToUnit(modFXDepth);
	float micWidth = unpatchedToUnit(getEffOffset(unpatchedParams));
	float driveNorm = unpatchedToUnit(getEffFeedback(unpatchedParams));
	float drive = 1.0f + driveNorm * 3.0f;

	// Rate knob: < 0.05 = Brake (0 Hz); otherwise smooth blend Slow (Chorale) <-> Fast (Tremolo)
	float rateNorm = std::clamp((rateToHz(modFXRate, 0.0f, 1.0f)), 0.0f, 1.0f);
	float targetHornHz = 0.0f;
	float targetDrumHz = 0.0f;
	if (rateNorm >= 0.05f) {
		float t = (rateNorm - 0.05f) / 0.95f;
		targetHornHz = 0.8f + t * 6.0f; // 0.8 Hz chorale -> 6.8 Hz tremolo
		targetDrumHz = 0.7f + t * 5.2f; // 0.7 Hz chorale -> 5.9 Hz tremolo
	}

	// Asymmetric rotor inertia (light horn accelerates/decelerates faster than heavy drum)
	float blockDt = static_cast<float>(buffer.size()) / static_cast<float>(kSampleRate);
	float hornTau = (targetHornHz > rotaryHornSpeedHz) ? 0.8f : 1.0f;
	float drumTau = (targetDrumHz > rotaryDrumSpeedHz) ? 2.5f : 3.2f;
	float hornAlpha = std::clamp(blockDt / hornTau, 0.0f, 1.0f);
	float drumAlpha = std::clamp(blockDt / drumTau, 0.0f, 1.0f);
	rotaryHornSpeedHz += hornAlpha * (targetHornHz - rotaryHornSpeedHz);
	rotaryDrumSpeedHz += drumAlpha * (targetDrumHz - rotaryDrumSpeedHz);

	float hornInc = kTwoPi * rotaryHornSpeedHz / static_cast<float>(kSampleRate);
	float drumInc = kTwoPi * rotaryDrumSpeedHz / static_cast<float>(kSampleRate);

	// ~800 Hz 1-pole crossover coefficient at 44.1 kHz
	constexpr float kCrossCoeff = 0.1078f;
	// Stereo mic spacing: 0 (narrow) .. pi (180 deg wide stereo)
	float micAngle = micWidth * 3.14159265f;
	float hornSwing = 38.0f * depth; // ~0.86 ms Doppler swing
	float drumSwing = 18.0f * depth; // ~0.41 ms Doppler swing
	float maxDelay = static_cast<float>(kModFXBufferSize - 3);

	auto readTap = [&](float delaySamples, bool isHorn) -> float {
		float d = std::clamp(delaySamples, 2.0f, maxDelay);
		int32_t dInt = static_cast<int32_t>(d);
		float frac = d - static_cast<float>(dInt);
		uint16_t idx0 = (modFXBufferWriteIndex - dInt) & kModFXBufferIndexMask;
		uint16_t idx1 = (modFXBufferWriteIndex - dInt - 1) & kModFXBufferIndexMask;
		int32_t s0 = isHorn ? modFXBuffer[idx0].r : modFXBuffer[idx0].l;
		int32_t s1 = isHorn ? modFXBuffer[idx1].r : modFXBuffer[idx1].l;
		return (static_cast<float>(s0) + frac * static_cast<float>(s1 - s0)) * kBusNorm;
	};

	for (StereoSample& sample : buffer) {
		float inL = static_cast<float>(sample.l) * kBusNorm;
		float inR = static_cast<float>(sample.r) * kBusNorm;

		// Mono-sum into Leslie cabinet + soft-clip preamp drive
		float mono = 0.5f * (inL + inR) * drive;
		float driven = mono / (1.0f + std::abs(mono));

		// 800 Hz crossover: .l = drum (LP), .r = horn (HP)
		rotaryCrossLp += kCrossCoeff * (driven - rotaryCrossLp);
		float drum = rotaryCrossLp;
		float horn = driven - rotaryCrossLp;

		modFXBuffer[modFXBufferWriteIndex].l =
		    static_cast<q31_t>(std::clamp(drum * kBusScale, -2147483000.0f, 2147483000.0f));
		modFXBuffer[modFXBufferWriteIndex].r =
		    static_cast<q31_t>(std::clamp(horn * kBusScale, -2147483000.0f, 2147483000.0f));

		// Horn Doppler taps + directional AM + rear-lobe darkening
		float hSinL = fastSinRad(rotaryHornPhase);
		float hCosL = fastSinRad(rotaryHornPhase + 1.5707963f);
		float hAngleR = rotaryHornPhase + micAngle;
		float hSinR = fastSinRad(hAngleR);
		float hCosR = fastSinRad(hAngleR + 1.5707963f);

		float hornL = readTap(78.0f + hSinL * hornSwing, true);
		float hornR = readTap(78.0f + hSinR * hornSwing, true);

		float frontL = 0.5f + 0.5f * hCosL;
		float frontR = 0.5f + 0.5f * hCosR;
		// Slight rear-lobe darkening when horn points away from mic
		rotaryHornRearLpL += (0.18f + 0.62f * frontL) * (hornL - rotaryHornRearLpL);
		rotaryHornRearLpR += (0.18f + 0.62f * frontR) * (hornR - rotaryHornRearLpR);
		float hAmL = 1.0f - 0.55f * depth * (1.0f - frontL);
		float hAmR = 1.0f - 0.55f * depth * (1.0f - frontR);
		float hOutL = rotaryHornRearLpL * hAmL;
		float hOutR = rotaryHornRearLpR * hAmR;

		// Drum Doppler taps + gentler directional AM
		float dSinL = fastSinRad(rotaryDrumPhase);
		float dCosL = fastSinRad(rotaryDrumPhase + 1.5707963f);
		float dAngleR = rotaryDrumPhase + micAngle;
		float dSinR = fastSinRad(dAngleR);
		float dCosR = fastSinRad(dAngleR + 1.5707963f);

		float drumL = readTap(52.0f + dSinL * drumSwing, false);
		float drumR = readTap(52.0f + dSinR * drumSwing, false);
		float dAmL = 1.0f - 0.35f * depth * (0.5f - 0.5f * dCosL);
		float dAmR = 1.0f - 0.35f * depth * (0.5f - 0.5f * dCosR);
		float dOutL = drumL * dAmL;
		float dOutR = drumR * dAmR;

		float wetL = (hOutL + dOutL) * 1.15f;
		float wetR = (hOutR + dOutR) * 1.15f;
		float outL = inL * (1.0f - depth) + wetL * depth;
		float outR = inR * (1.0f - depth) + wetR * depth;

		sample.l = static_cast<q31_t>(std::clamp(outL * kBusScale, -2147483000.0f, 2147483000.0f));
		sample.r = static_cast<q31_t>(std::clamp(outR * kBusScale, -2147483000.0f, 2147483000.0f));

		rotaryHornPhase += hornInc;
		if (rotaryHornPhase >= kTwoPi) {
			rotaryHornPhase -= kTwoPi;
		}
		rotaryDrumPhase += drumInc;
		if (rotaryDrumPhase >= kTwoPi) {
			rotaryDrumPhase -= kTwoPi;
		}
		modFXBufferWriteIndex = (modFXBufferWriteIndex + 1) & kModFXBufferIndexMask;
	}
}

void ModFXProcessor::processSatFuzz(std::span<StereoSample> buffer, int32_t modFXRate, int32_t modFXDepth,
                                    UnpatchedParamSet* unpatchedParams) {
	if (buffer.empty()) {
		return;
	}
	const float offsetNorm = unpatchedToUnit(getEffOffset(unpatchedParams));
	const float fbkNorm = unpatchedToUnit(getEffFeedback(unpatchedParams));
	const float depthNorm = customDepthToUnit(modFXDepth);
	const float rateNorm = std::clamp(rateToHz(modFXRate, 0.0f, 1.0f), 0.0f, 1.0f);

	deluge::dsp::satfuzz::processStereo(reinterpret_cast<int32_t*>(buffer.data()), static_cast<int32_t>(buffer.size()),
	                                    satFuzzState, offsetNorm, depthNorm, fbkNorm, rateNorm);
}

void ModFXProcessor::processElectronicFX(ModFXType type, std::span<StereoSample> buffer, int32_t modFXRate,
                                       int32_t modFXDepth, UnpatchedParamSet* unpatchedParams) {
	if (buffer.empty()) {
		return;
	}
	const float offsetNorm = unpatchedToUnit(getEffOffset(unpatchedParams));
	const float fbkNorm = unpatchedToUnit(getEffFeedback(unpatchedParams));
	const float depthNorm = customDepthToUnit(modFXDepth);
	const float rateNorm = std::clamp(rateToHz(modFXRate, 0.0f, 1.0f), 0.0f, 1.0f);
	auto* data = reinterpret_cast<int32_t*>(buffer.data());
	const int32_t frames = static_cast<int32_t>(buffer.size());

	if (type == ModFXType::VOCODER) {
		deluge::dsp::electronic::processVocoder(data, frames, vocoderState, offsetNorm, depthNorm, fbkNorm, rateNorm);
		return;
	}
	if (type == ModFXType::GLUE_EQ) {
		deluge::dsp::electronic::processGlueEQ(data, frames, glueEQState, offsetNorm, depthNorm, fbkNorm, rateNorm);
		return;
	}
	if (!modFXBuffer) {
		setupBuffer();
		if (!modFXBuffer) {
			return;
		}
	}
	float* ringL = reinterpret_cast<float*>(modFXBuffer);
	float* ringR = ringL + kModFXBufferSize;
	if (type == ModFXType::PITCH_SHIFT) {
		deluge::dsp::electronic::processPitchShift(data, frames, ringL, ringR, kModFXBufferSize, pitchShiftState,
		                                         offsetNorm, depthNorm, fbkNorm, rateNorm);
	}
	else if (type == ModFXType::ENSEMBLE) {
		deluge::dsp::electronic::processEnsemble(data, frames, ringL, ringR, kModFXBufferSize, ensembleState,
		                                       offsetNorm, depthNorm, fbkNorm, rateNorm);
	}
	else {
		deluge::dsp::electronic::processGlitch(data, frames, ringL, ringR, kModFXBufferSize, glitchState, offsetNorm,
		                                     depthNorm, fbkNorm, rateNorm);
	}
}

void ModFXProcessor::processAmbientFX(ModFXType type, std::span<StereoSample> buffer, int32_t modFXRate,
                                    int32_t modFXDepth, UnpatchedParamSet* unpatchedParams) {
	if (buffer.empty()) {
		return;
	}
	const float offsetNorm = unpatchedToUnit(getEffOffset(unpatchedParams));
	const float fbkNorm = unpatchedToUnit(getEffFeedback(unpatchedParams));
	const float depthNorm = customDepthToUnit(modFXDepth);
	const float rateNorm = std::clamp(rateToHz(modFXRate, 0.0f, 1.0f), 0.0f, 1.0f);
	auto* data = reinterpret_cast<int32_t*>(buffer.data());
	const int32_t frames = static_cast<int32_t>(buffer.size());

	if (type == ModFXType::CAB_SIM) {
		deluge::dsp::ambient::processCabSim(data, frames, cabSimState, offsetNorm, depthNorm, fbkNorm, rateNorm);
		return;
	}
	if (!modFXBuffer) {
		setupBuffer();
		if (!modFXBuffer) {
			return;
		}
	}
	float* ringL = reinterpret_cast<float*>(modFXBuffer);
	float* ringR = ringL + kModFXBufferSize;
	if (type == ModFXType::DRIFT) {
		deluge::dsp::ambient::processDrift(data, frames, ringL, ringR, kModFXBufferSize, driftState, offsetNorm,
		                                 depthNorm, fbkNorm, rateNorm);
	}
	else {
		deluge::dsp::ambient::processBloom(data, frames, ringL, ringR, kModFXBufferSize, bloomState, offsetNorm,
		                                 depthNorm, fbkNorm, rateNorm);
	}
}

void ModFXProcessor::processWestCoastFX(ModFXType type, std::span<StereoSample> buffer, int32_t modFXRate,
                                        int32_t modFXDepth, UnpatchedParamSet* unpatchedParams) {
	if (buffer.empty()) {
		return;
	}
	const float offsetNorm = unpatchedToUnit(getEffOffset(unpatchedParams));
	const float fbkNorm = unpatchedToUnit(getEffFeedback(unpatchedParams));
	const float depthNorm = customDepthToUnit(modFXDepth);
	const float rateNorm = std::clamp(rateToHz(modFXRate, 0.0f, 1.0f), 0.0f, 1.0f);
	auto* data = reinterpret_cast<int32_t*>(buffer.data());
	const int32_t frames = static_cast<int32_t>(buffer.size());

	if (type == ModFXType::LPG) {
		deluge::dsp::westcoast::processLpg(data, frames, lpgState, offsetNorm, depthNorm, fbkNorm, rateNorm);
	}
	else if (type == ModFXType::SPECTRAL) {
		deluge::dsp::westcoast::processSpectral(data, frames, spectralState, offsetNorm, depthNorm, fbkNorm, rateNorm);
	}
	else {
		deluge::dsp::westcoast::processFreqShift(data, frames, freqShiftState, offsetNorm, depthNorm, fbkNorm, rateNorm);
	}
}

void ModFXProcessor::processDubstepFX(ModFXType type, std::span<StereoSample> buffer, int32_t modFXRate,
                                      int32_t modFXDepth, UnpatchedParamSet* unpatchedParams) {
	if (buffer.empty()) {
		return;
	}
	const float offsetNorm = unpatchedToUnit(getEffOffset(unpatchedParams));
	const float fbkNorm = unpatchedToUnit(getEffFeedback(unpatchedParams));
	const float depthNorm = customDepthToUnit(modFXDepth);
	const float rateNorm = std::clamp(rateToHz(modFXRate, 0.0f, 1.0f), 0.0f, 1.0f);
	auto* data = reinterpret_cast<int32_t*>(buffer.data());
	const int32_t frames = static_cast<int32_t>(buffer.size());

	if (type == ModFXType::OTT) {
		deluge::dsp::dubstep::processOtt(data, frames, ottState, offsetNorm, depthNorm, fbkNorm, rateNorm);
		return;
	}
	if (type == ModFXType::DISPERSER) {
		deluge::dsp::dubstep::processDisperser(data, frames, disperserState, offsetNorm, depthNorm, fbkNorm, rateNorm);
		return;
	}
	if (!modFXBuffer) {
		setupBuffer();
		if (!modFXBuffer) {
			return;
		}
	}
	float* ringL = reinterpret_cast<float*>(modFXBuffer);
	float* ringR = ringL + kModFXBufferSize;
	deluge::dsp::dubstep::processVowelComb(data, frames, ringL, ringR, kModFXBufferSize, vowelCombState, offsetNorm,
	                                       depthNorm, fbkNorm, rateNorm);
}

namespace {
deluge::dsp::tapestop::SharedPool gTapeStopPool{};

void tapeStopAllocTask() {
	gTapeStopPool.allocatePages([](std::size_t bytes) -> void* { return delugeAlloc(bytes); });
	if (gTapeStopPool.pendingOwner.load(std::memory_order_acquire) == nullptr
	    && gTapeStopPool.owner.load(std::memory_order_acquire) == nullptr) {
		gTapeStopPool.freeAllPages([](void* p) { delugeDealloc(p); });
	}
}

void tapeStopFreeTask() {
	if (gTapeStopPool.owner.load(std::memory_order_acquire) == nullptr
	    && gTapeStopPool.pendingOwner.load(std::memory_order_acquire) == nullptr) {
		gTapeStopPool.freeAllPages([](void* p) { delugeDealloc(p); });
	}
	else {
		gTapeStopPool.freePending.store(false, std::memory_order_release);
	}
}
} // namespace

void ModFXProcessor::processTapeStopFX(std::span<StereoSample> buffer, int32_t modFXRate, int32_t modFXDepth,
                                       UnpatchedParamSet* unpatchedParams) {
	if (buffer.empty()) {
		return;
	}
	const float offsetNorm = unpatchedToUnit(getEffOffset(unpatchedParams));
	const float fbkNorm = unpatchedToUnit(getEffFeedback(unpatchedParams));
	const float depthNorm = customDepthToUnit(modFXDepth);
	const float rateNorm = std::clamp(rateToHz(modFXRate, 0.0f, 1.0f), 0.0f, 1.0f);
	auto* data = reinterpret_cast<int32_t*>(buffer.data());
	const int32_t frames = static_cast<int32_t>(buffer.size());

	deluge::dsp::tapestop::processTapeStop(
	    data, frames, tapeStopState, gTapeStopPool, this, offsetNorm, depthNorm, fbkNorm, rateNorm,
	    []() { addOnceTask(tapeStopAllocTask, 10, 0.0, "tapeStopAlloc", RESOURCE_NONE); },
	    []() { addOnceTask(tapeStopFreeTask, 10, 0.0, "tapeStopFree", RESOURCE_NONE); });
}

void ModFXProcessor::processPedalFX(ModFXType type, std::span<StereoSample> buffer, int32_t modFXRate,
                                    int32_t modFXDepth, UnpatchedParamSet* unpatchedParams) {
	if (buffer.empty()) {
		return;
	}
	const float offsetNorm = unpatchedToUnit(getEffOffset(unpatchedParams));
	const float fbkNorm = unpatchedToUnit(getEffFeedback(unpatchedParams));
	const float depthNorm = customDepthToUnit(modFXDepth);
	const float rateNorm = std::clamp(rateToHz(modFXRate, 0.0f, 1.0f), 0.0f, 1.0f);
	auto* data = reinterpret_cast<int32_t*>(buffer.data());
	const int32_t frames = static_cast<int32_t>(buffer.size());

	if (type == ModFXType::TREMOLO) {
		deluge::dsp::pedal::processTremolo(data, frames, tremoloState, offsetNorm, depthNorm, fbkNorm, rateNorm);
		return;
	}
	if (!modFXBuffer) {
		setupBuffer();
		if (!modFXBuffer) {
			return;
		}
	}
	float* ringL = reinterpret_cast<float*>(modFXBuffer);
	float* ringR = ringL + kModFXBufferSize;
	if (type == ModFXType::FREEZE) {
		deluge::dsp::pedal::processFreeze(
		    data, frames, freezeState, gTapeStopPool, this, ringL, ringR, kModFXBufferSize, offsetNorm, depthNorm,
		    fbkNorm, rateNorm,
		    []() { addOnceTask(tapeStopAllocTask, 10, 0.0, "tapeStopAlloc", RESOURCE_NONE); },
		    []() { addOnceTask(tapeStopFreeTask, 10, 0.0, "tapeStopFree", RESOURCE_NONE); });
	}
	else if (type == ModFXType::WHAMMY) {
		deluge::dsp::pedal::processWhammy(data, frames, ringL, ringR, kModFXBufferSize, whammyState, offsetNorm,
		                                  depthNorm, fbkNorm, rateNorm);
	}
}
