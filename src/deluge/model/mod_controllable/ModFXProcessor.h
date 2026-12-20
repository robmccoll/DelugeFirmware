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
#pragma once

#include "definitions_cxx.hpp"
#include "dsp/saturation_fuzz.h"
#include "dsp/electronic_fx.h"
#include "dsp/ambient_fx.h"
#include "dsp/west_coast_fx.h"
#include "dsp/dubstep_fx.h"
#include "dsp/tape_stop_fx.h"
#include "dsp/pedal_fx.h"
#include "dsp/stereo_sample.h"
#include "modulation/lfo.h"
#include "util/containers.h"
#include <cstdint>
#include <span>

class ModFXProcessor {

	void setupChorus(const ModFXType& modFXType, int32_t modFXDepth, int32_t* postFXVolume,
	                 UnpatchedParamSet* unpatchedParams, LFOType& modFXLFOWaveType, int32_t& modFXDelayOffset,
	                 int32_t& thisModFXDelayDepth) const;

	/// flanger, phaser, warble - generally any modulated delay tap based effect with feedback
	void setupModFXWFeedback(const ModFXType& modFXType, int32_t modFXDepth, int32_t* postFXVolume,
	                         UnpatchedParamSet* unpatchedParams, LFOType& modFXLFOWaveType, int32_t& modFXDelayOffset,
	                         int32_t& thisModFXDelayDepth, int32_t& feedback) const;
	// not grain!
	template <ModFXType modFXType>
	void processModFXBuffer(std::span<StereoSample> buffer, int32_t modFXRate, int32_t modFXDepth,
	                        LFOType& modFXLFOWaveType, int32_t modFXDelayOffset, int32_t thisModFXDelayDepth,
	                        int32_t feedback, bool stereo);

	template <ModFXType modFXType>
	std::pair<int32_t, int32_t> processModLFOs(int32_t modFXRate, LFOType modFXLFOWaveType);

	template <ModFXType modFXType, bool stereo>
	StereoSample processOneModFXSample(StereoSample sample, int32_t modFXDelayOffset, int32_t thisModFXDelayDepth,
	                                   int32_t feedback, int32_t lfoOutput, int32_t lfo2Output);
	StereoSample processOnePhaserSample(StereoSample sample, int32_t modFXDepth, int32_t feedback, int32_t lfoOutput);

	void processTape(std::span<StereoSample> buffer, int32_t modFXRate, int32_t modFXDepth,
	                 UnpatchedParamSet* unpatchedParams);
	void processVinyl(std::span<StereoSample> buffer, int32_t modFXRate, int32_t modFXDepth,
	                  UnpatchedParamSet* unpatchedParams);
	void processWidener(std::span<StereoSample> buffer, int32_t modFXRate, int32_t modFXDepth,
	                    UnpatchedParamSet* unpatchedParams);
	void processAutoWah(std::span<StereoSample> buffer, int32_t modFXRate, int32_t modFXDepth,
	                    UnpatchedParamSet* unpatchedParams);
	void processTransient(std::span<StereoSample> buffer, int32_t modFXRate, int32_t modFXDepth,
	                      UnpatchedParamSet* unpatchedParams);
	void processLofiCrush(std::span<StereoSample> buffer, int32_t modFXRate, int32_t modFXDepth,
	                      UnpatchedParamSet* unpatchedParams);
	void processRotary(std::span<StereoSample> buffer, int32_t modFXRate, int32_t modFXDepth,
	                   UnpatchedParamSet* unpatchedParams);
	void processSatFuzz(std::span<StereoSample> buffer, int32_t modFXRate, int32_t modFXDepth,
	                    UnpatchedParamSet* unpatchedParams);
	void processElectronicFX(ModFXType type, std::span<StereoSample> buffer, int32_t modFXRate, int32_t modFXDepth,
	                       UnpatchedParamSet* unpatchedParams);
	void processAmbientFX(ModFXType type, std::span<StereoSample> buffer, int32_t modFXRate, int32_t modFXDepth,
	                    UnpatchedParamSet* unpatchedParams);
	void processWestCoastFX(ModFXType type, std::span<StereoSample> buffer, int32_t modFXRate, int32_t modFXDepth,
	                        UnpatchedParamSet* unpatchedParams);
	void processDubstepFX(ModFXType type, std::span<StereoSample> buffer, int32_t modFXRate, int32_t modFXDepth,
	                      UnpatchedParamSet* unpatchedParams);
	void processTapeStopFX(std::span<StereoSample> buffer, int32_t modFXRate, int32_t modFXDepth,
	                       UnpatchedParamSet* unpatchedParams);
	void processPedalFX(ModFXType type, std::span<StereoSample> buffer, int32_t modFXRate, int32_t modFXDepth,
	                    UnpatchedParamSet* unpatchedParams);

	uint32_t nextRand() {
		fxRng ^= fxRng << 13;
		fxRng ^= fxRng >> 17;
		fxRng ^= fxRng << 5;
		return fxRng;
	}

public:
	ModFXProcessor() {
		// Mod FX
		ModFXProcessor::modFXBuffer = nullptr;
		ModFXProcessor::modFXBufferWriteIndex = 0;
		memset(allpassMemory, 0, sizeof(allpassMemory));
	}
	~ModFXProcessor() {
		// Free the mod fx memory
		if (modFXBuffer) {
			delugeDealloc(modFXBuffer);
		}
	}
	// Phaser
	StereoSample phaserMemory{0, 0};
	StereoSample allpassMemory[kNumAllpassFiltersPhaser];
	StereoSample* modFXBuffer{nullptr};
	uint16_t modFXBufferWriteIndex{0};
	LFO modFXLFO;
	LFO modFXLFOStereo;

	// Tape & Vinyl state
	float tapeWowPhase{0.0f};
	float tapeFlutterPhase{0.0f};
	float tapeLpL{0.0f};
	float tapeLpR{0.0f};
	float tapeBumpLpL{0.0f};
	float tapeBumpLpR{0.0f};
	float tapeDcHpL{0.0f};
	float tapeDcHpR{0.0f};
	float widenerBassLp{0.0f};
	float widenerDelayedBassLp{0.0f};
	float widenerLfoPhase{0.0f};
	// AutoWah SVF + Envelope state
	float wahEnv{0.0f};
	float wahLpL{0.0f};
	float wahBpL{0.0f};
	float wahLpR{0.0f};
	float wahBpR{0.0f};
	// Transient Shaper fast/slow envelopes
	float transFastL{0.0f};
	float transSlowL{0.0f};
	float transFastR{0.0f};
	float transSlowR{0.0f};
	// LoFi Crush sample-and-hold + emphasis state
	float lofiPreLpL{0.0f};
	float lofiPreLpR{0.0f};
	float lofiHoldL{0.0f};
	float lofiHoldR{0.0f};
	float lofiPhase{0.0f};
	float lofiPostLpL{0.0f};
	float lofiPostLpR{0.0f};
	float vinylWarpPhase{0.0f};
	float vinylHissLpL{0.0f};
	float vinylHissLpR{0.0f};
	float vinylCrackleEnvL{0.0f};
	float vinylCrackleEnvR{0.0f};
	float vinylPopEnv{0.0f};
	float vinylPopBody{0.0f};
	float vinylPopBodyPrev{0.0f};
	float vinylToneLpL{0.0f};
	float vinylToneLpR{0.0f};
	// Rotary Speaker (Leslie) state
	float rotaryHornPhase{0.0f};
	float rotaryDrumPhase{0.0f};
	float rotaryHornSpeedHz{0.8f};
	float rotaryDrumSpeedHz{0.7f};
	float rotaryCrossLp{0.0f};
	float rotaryHornRearLpL{0.0f};
	float rotaryHornRearLpR{0.0f};
	deluge::dsp::satfuzz::SatFuzzState satFuzzState{};
	deluge::dsp::electronic::VocoderState vocoderState{};
	deluge::dsp::electronic::PitchShiftState pitchShiftState{};
	deluge::dsp::electronic::EnsembleState ensembleState{};
	deluge::dsp::electronic::GlueEQState glueEQState{};
	deluge::dsp::electronic::GlitchState glitchState{};
	deluge::dsp::ambient::DriftState driftState{};
	deluge::dsp::ambient::BloomState bloomState{};
	deluge::dsp::ambient::CabSimState cabSimState{};
	deluge::dsp::westcoast::LpgState lpgState{};
	deluge::dsp::westcoast::SpectralState spectralState{};
	deluge::dsp::westcoast::FreqShiftState freqShiftState{};
	deluge::dsp::dubstep::OttState ottState{};
	deluge::dsp::dubstep::DisperserState disperserState{};
	deluge::dsp::dubstep::VowelCombState vowelCombState{};
	deluge::dsp::tapestop::TapeStopState tapeStopState{};
	deluge::dsp::pedal::TremoloState tremoloState{};
	deluge::dsp::pedal::FreezeState freezeState{};
	deluge::dsp::pedal::WhammyState whammyState{};
	uint32_t fxRng{0x12345678u};
	int32_t curModFXOffsetMod{0};
	int32_t curModFXFeedbackMod{0};
	bool useAbsoluteParams_{false};
	int32_t getEffOffset(UnpatchedParamSet* unpatchedParams) const;
	int32_t getEffFeedback(UnpatchedParamSet* unpatchedParams) const;

	void processModFX(std::span<StereoSample> buffer, const ModFXType& modFXType, int32_t modFXRate, int32_t modFXDepth,
	                  int32_t* postFXVolume, UnpatchedParamSet* unpatchedParams, bool anySoundComingIn, int32_t modFXOffsetMod = 0, int32_t modFXFeedbackMod = 0, bool useAbsoluteParams = false);
	void resetMemory();
	void setupBuffer();
	void disableBuffer();
	void tickLFO(int32_t numSamples, int32_t phaseIncrement) {
		// Do Mod FX
		modFXLFO.tick(numSamples, phaseIncrement);
	}
};
// helper functions for the mod fx types
namespace modfx {
deluge::vector<std::string_view> getModNames();

const char* getParamName(ModFXType type, ModFXParam param, bool shortName = false);

const char* modFXToString(ModFXType type);
} // namespace modfx
