/*
 * Copyright © 2026 Synthstrom Audible Limited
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
#include <cstdint>

namespace deluge::dsp {

struct KarplusState {
	static constexpr uint16_t kMaxDelaySamples = 2048;
	static constexpr uint16_t kDelayMask = kMaxDelaySamples - 1;
	int16_t delayLine[kMaxDelaySamples]{};
	uint16_t writeIdx{0};
	int32_t lpState{0};

	void excite(uint8_t velocity, uint32_t seed);
};

struct ModalState {
	static constexpr int kNumModes = 6;
	float x[kNumModes]{};
	float y[kNumModes]{};

	void excite(uint8_t velocity, uint32_t seed);
};

struct GranularState {
	static constexpr uint16_t kSourceLen = 1024;
	static constexpr uint16_t kSourceMask = kSourceLen - 1;
	static constexpr int kNumGrains = 4;
	int16_t source[kSourceLen]{};
	float grainPos[kNumGrains]{};
	float grainPhase[kNumGrains]{};
	uint32_t rng{0x9E3779B9u};

	void init(uint8_t velocity, uint32_t seed);
};

/// Fast interpolated 256-entry sine lookup returning q31_t in [-2^31, 2^31-1]
int32_t lookupSineQ31(uint32_t phase);

void renderKarplusStrong(KarplusState* state, int32_t amplitude, int32_t* bufferStart, int32_t numSamples,
                         uint32_t phaseIncrement, uint32_t pulseWidth, int32_t waveIndex, bool applyAmplitude,
                         int32_t amplitudeIncrement);

void renderSuperSaw(uint32_t* extraPhases, uint32_t* startPhase, int32_t amplitude, int32_t* bufferStart,
                    int32_t numSamples, uint32_t phaseIncrement, uint32_t pulseWidth, int32_t waveIndex,
                    bool applyAmplitude, int32_t amplitudeIncrement);

void renderMorphOsc(uint32_t* startPhase, int32_t amplitude, int32_t* bufferStart, int32_t numSamples,
                    uint32_t phaseIncrement, uint32_t pulseWidth, int32_t waveIndex, bool applyAmplitude,
                    int32_t amplitudeIncrement);

void renderFormantOsc(uint32_t* startPhase, int32_t amplitude, int32_t* bufferStart, int32_t numSamples,
                      uint32_t phaseIncrement, uint32_t pulseWidth, int32_t waveIndex, bool applyAmplitude,
                      int32_t amplitudeIncrement);

void renderAdditiveOsc(uint32_t* startPhase, int32_t amplitude, int32_t* bufferStart, int32_t numSamples,
                       uint32_t phaseIncrement, uint32_t pulseWidth, int32_t waveIndex, bool applyAmplitude,
                       int32_t amplitudeIncrement);

void renderPhaseDistortion(uint32_t* startPhase, int32_t amplitude, int32_t* bufferStart, int32_t numSamples,
                           uint32_t phaseIncrement, uint32_t pulseWidth, int32_t waveIndex, bool applyAmplitude,
                           int32_t amplitudeIncrement);

void renderWavefolder(uint32_t* startPhase, int32_t amplitude, int32_t* bufferStart, int32_t numSamples,
                      uint32_t phaseIncrement, uint32_t pulseWidth, int32_t waveIndex, bool applyAmplitude,
                      int32_t amplitudeIncrement);

void renderModalOsc(ModalState* state, int32_t amplitude, int32_t* bufferStart, int32_t numSamples,
                    uint32_t phaseIncrement, uint32_t pulseWidth, int32_t waveIndex, bool applyAmplitude,
                    int32_t amplitudeIncrement);

void renderGranularOsc(GranularState* state, int32_t amplitude, int32_t* bufferStart, int32_t numSamples,
                       uint32_t phaseIncrement, uint32_t pulseWidth, int32_t waveIndex, bool applyAmplitude,
                       int32_t amplitudeIncrement);

} // namespace deluge::dsp
