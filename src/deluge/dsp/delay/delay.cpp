#include <cmath>
/*
 * Copyright © 2015-2023 Synthstrom Audible Limited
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

#include "dsp/delay/delay.h"
#include "definitions_cxx.hpp"
#include "dsp/delay/delay_buffer.h"
#include "dsp/stereo_sample.h"
#include "io/debug/log.h"
#include "memory/general_memory_allocator.h"
#include "model/sync.h"
#include "processing/engines/audio_engine.h"
#include <cstdlib>
#include <ranges>

extern int32_t spareRenderingBuffer[][SSI_TX_BUFFER_NUM_SAMPLES];

void Delay::informWhetherActive(bool newActive, int32_t userDelayRate) {

	bool previouslyActive = isActive();

	if (previouslyActive != newActive) {
		if (!newActive) {
			discardBuffers();
			return;
		}

setupSecondaryBuffer:
		Error result = secondaryBuffer.init(userDelayRate);
		if (result != Error::NONE) {
			return;
		}
		prepareToBeginWriting();
		postLPFL = 0;
		postLPFR = 0;
		return;
	}

	// Or if no change...

	// If it already was active...
	if (previouslyActive) {
		// If no writing has happened yet to this Delay, check that the buffer is the right size.
		// The delay time might have changed since it was set up, and we could be better off making a new buffer,
		// which is easily done now, before anything's been written
		if (!primaryBuffer.isActive() && secondaryBuffer.isActive()
		    && sizeLeftUntilBufferSwap == getAmountToWriteBeforeReadingBegins()) {

			auto [idealBufferSize, clamped] = DelayBuffer::getIdealBufferSizeFromRate(userDelayRate);

			if (idealBufferSize != secondaryBuffer.size()) {

				D_PRINTLN("new secondary buffer before writing starts");

				// Ditch that secondary buffer, make a new one
				secondaryBuffer.discard();
				goto setupSecondaryBuffer;
			}
		}
	}
}

void Delay::copySecondaryToPrimary() {
	primaryBuffer.discard();
	primaryBuffer = secondaryBuffer; // Does actual copying
	secondaryBuffer.invalidate();    // Make sure this doesn't try to get "deallocated" later
}

void Delay::copyPrimaryToSecondary() {
	secondaryBuffer.discard();
	secondaryBuffer = primaryBuffer; // Does actual copying
	primaryBuffer.invalidate();      // Make sure this doesn't try to get "deallocated" later
}

void Delay::prepareToBeginWriting() {
	sizeLeftUntilBufferSwap = getAmountToWriteBeforeReadingBegins(); // If you change this, make sure you
}

// Set the rate and feedback in the workingState before calling this
void Delay::setupWorkingState(Delay::State& workingState, uint32_t timePerInternalTickInverse, bool anySoundComingIn) {

	// Set some stuff up that we need before we make some decisions
	// BUG: we want to be able to reduce the 256 to 1, but for some reason, the
	// patching engine spits out 112 even when this should be 0...
	bool mightDoDelay = (workingState.delayFeedbackAmount >= 256 && (anySoundComingIn || repeatsUntilAbandon));

	if (mightDoDelay) {

		if (syncLevel != 0) {

			workingState.userDelayRate =
			    multiply_32x32_rshift32_rounded(workingState.userDelayRate, timePerInternalTickInverse);

			int64_t adjustedRate = workingState.userDelayRate;
			if (syncType == SYNC_TYPE_EVEN) {} // Do nothing
			else if (syncType == SYNC_TYPE_TRIPLET) {
				adjustedRate = adjustedRate * 3 / 2;
			}
			else if (syncType == SYNC_TYPE_DOTTED) {
				adjustedRate = adjustedRate * 2 / 3;
			}
			// Clamp after the sync-type adjustment so the final shift cannot overflow.
			int32_t limit = 2147483647 >> (syncLevel + 5);
			workingState.userDelayRate = static_cast<int32_t>(std::min<int64_t>(adjustedRate, limit));
			workingState.userDelayRate <<= (syncLevel + 5);
		}
	}

	// Tell it to allocate memory if that hasn't already happened
	informWhetherActive(mightDoDelay, workingState.userDelayRate);
	workingState.doDelay = isActive(); // Check that ram actually is allocated

	if (workingState.doDelay) {
		// If feedback has changed, or sound is coming in, reassess how long to leave the delay sounding for
		if (anySoundComingIn || workingState.delayFeedbackAmount != prevFeedback) {
			setTimeToAbandon(workingState);
			prevFeedback = workingState.delayFeedbackAmount;
		}
	}
}

void Delay::setTimeToAbandon(const Delay::State& workingState) {

	if (!workingState.doDelay) {
		repeatsUntilAbandon = 0;
	}
	else if (workingState.delayFeedbackAmount < 33554432) {
		repeatsUntilAbandon = 1;
	}
	else if (workingState.delayFeedbackAmount <= 100663296) {
		repeatsUntilAbandon = 2;
	}
	else if (workingState.delayFeedbackAmount <= 218103808) {
		repeatsUntilAbandon = 3;
	}
	else if (workingState.delayFeedbackAmount < 318767104) {
		repeatsUntilAbandon = 4;
	}
	else if (workingState.delayFeedbackAmount < 352321536) {
		repeatsUntilAbandon = 5;
	}
	else if (workingState.delayFeedbackAmount < 452984832) {
		repeatsUntilAbandon = 6;
	}
	else if (workingState.delayFeedbackAmount < 520093696) {
		repeatsUntilAbandon = 9;
	}
	else if (workingState.delayFeedbackAmount < 637534208) {
		repeatsUntilAbandon = 12;
	}
	else if (workingState.delayFeedbackAmount < 704643072) {
		repeatsUntilAbandon = 13;
	}
	else if (workingState.delayFeedbackAmount < 771751936) {
		repeatsUntilAbandon = 18;
	}
	else if (workingState.delayFeedbackAmount < 838860800) {
		repeatsUntilAbandon = 24;
	}
	else if (workingState.delayFeedbackAmount < 939524096) {
		repeatsUntilAbandon = 40;
	}
	else if (workingState.delayFeedbackAmount < 1040187392) {
		repeatsUntilAbandon = 110;
	}
	else {
		repeatsUntilAbandon = 255;
	}

	// if (!getRandom255()) D_PRINTLN(workingState.delayFeedbackAmount);
}

void Delay::hasWrapped() {
	if (repeatsUntilAbandon == 255) {
		return;
	}

	repeatsUntilAbandon--;
	if (!repeatsUntilAbandon) {
		// D_PRINTLN("discarding");
		discardBuffers();
	}
}

void Delay::discardBuffers() {
	primaryBuffer.discard();
	secondaryBuffer.discard();
	prevFeedback = 0;
	repeatsUntilAbandon = 0;
}

void Delay::initializeSecondaryBuffer(int32_t newNativeRate, bool makeNativeRatePreciseRelativeToOtherBuffer) {
	Error result = secondaryBuffer.init(newNativeRate, primaryBuffer.size());
	if (result != Error::NONE) {
		return;
	}
	D_PRINTLN("new buffer, size:  %d", secondaryBuffer.size());

	// 2 different options here for different scenarios. I can't very clearly remember how to describe the
	// difference
	if (makeNativeRatePreciseRelativeToOtherBuffer) {
		// D_PRINTLN("making precise");
		primaryBuffer.makeNativeRatePreciseRelativeToOtherBuffer(secondaryBuffer);
	}
	else {
		primaryBuffer.makeNativeRatePrecise();
		secondaryBuffer.makeNativeRatePrecise();
	}
	sizeLeftUntilBufferSwap = secondaryBuffer.size() + 5;
}

void Delay::process(std::span<StereoSample> buffer, const State& delayWorkingState) {
	if (!delayWorkingState.doDelay) {
		return;
	}

	if (delayWorkingState.userDelayRate != userRateLastTime) {
		userRateLastTime = delayWorkingState.userDelayRate;
		countCyclesWithoutChange = 0;
	}
	else {
		countCyclesWithoutChange += buffer.size();
	}

	// If just a single buffer is being used for reading and writing, we can consider making a 2nd buffer
	if (!secondaryBuffer.isActive()) {

		// If resampling previously recorded as happening, or just about to be recorded as happening
		if (primaryBuffer.resampling() || delayWorkingState.userDelayRate != primaryBuffer.nativeRate()) {

			// If delay speed has settled for a split second...
			if (countCyclesWithoutChange >= (kSampleRate >> 3)) {
				// D_PRINTLN("settling");
				initializeSecondaryBuffer(delayWorkingState.userDelayRate, true);
			}

			// If spinning at double native rate, there's no real need to be using such a big buffer, so make a new
			// (smaller) buffer at our new rate
			else if (delayWorkingState.userDelayRate >= (primaryBuffer.nativeRate() << 1)) {
				initializeSecondaryBuffer(delayWorkingState.userDelayRate, false);
			}

			// If spinning below native rate, the quality's going to be suffering, so make a new buffer whose native
			// rate is half our current rate (double the quality)
			else if (delayWorkingState.userDelayRate < primaryBuffer.nativeRate() >> 1) {
				initializeSecondaryBuffer(delayWorkingState.userDelayRate >> 1, false);
			}
		}
	}

	// Figure some stuff out for the primary buffer
	primaryBuffer.setupForRender(delayWorkingState.userDelayRate);

	// Figure some stuff out for the secondary buffer - only if it's active
	if (secondaryBuffer.isActive()) {
		secondaryBuffer.setupForRender(delayWorkingState.userDelayRate);
	}

	bool wrapped = false;

	std::span<StereoSample> working_buffer{reinterpret_cast<StereoSample*>(spareRenderingBuffer[0]), buffer.size()};

	GeneralMemoryAllocator::get().checkStack("delay");

	StereoSample* primaryBufferOldPos;
	uint32_t primaryBufferOldLongPos;
	uint8_t primaryBufferOldLastShortPos;

	// If nothing to read yet, easy
	if (!primaryBuffer.isActive()) {
		std::fill(working_buffer.begin(), working_buffer.end(), StereoSample{0, 0});
	}

	// Or...
	else {

		primaryBufferOldPos = &primaryBuffer.current();
		primaryBufferOldLongPos = primaryBuffer.longPos;
		primaryBufferOldLastShortPos = primaryBuffer.lastShortPos;

		// Native read
		if (primaryBuffer.isNative()) {
			for (StereoSample& sample : working_buffer) {
				wrapped = primaryBuffer.clearAndMoveOn() || wrapped;
				sample = primaryBuffer.current();
			}
		}

		// Or, resampling read
		else {

			for (StereoSample& sample : working_buffer) {
				// Move forward, and clear buffer as we go
				int32_t primaryStrength2 = primaryBuffer.advance([&] {
					wrapped = primaryBuffer.clearAndMoveOn() || wrapped; //<
				});

				int32_t primaryStrength1 = 65536 - primaryStrength2;

				StereoSample* nextPos = &primaryBuffer.current() + 1;
				if (nextPos == primaryBuffer.end()) {
					nextPos = primaryBuffer.begin();
				}
				StereoSample fromDelay1 = primaryBuffer.current();
				StereoSample fromDelay2 = *nextPos;

				sample.l = (multiply_32x32_rshift32(fromDelay1.l, primaryStrength1 << 14)
				            + multiply_32x32_rshift32(fromDelay2.l, primaryStrength2 << 14))
				           << 2;
				sample.r = (multiply_32x32_rshift32(fromDelay1.r, primaryStrength1 << 14)
				            + multiply_32x32_rshift32(fromDelay2.r, primaryStrength2 << 14))
				           << 2;
			}
		}
	}

	if (tapeMode != DelayTapeMode::OFF && primaryBuffer.isActive()) {
		processTapeHeads(working_buffer, primaryBufferOldPos);
	}

	if (analog) {

		ir_processor.process(working_buffer);

		// Reduce headroom, since this sounds ok with analog sim. The saturation amount is fixed for the whole
		// buffer, so pick the tanh once rather than switching on it for every sample
		auto saturate = [&]<typename TanH>(TanH tanH) {
			for (StereoSample& sample : working_buffer) {
				sample.l = tanH(multiply_32x32_rshift32(sample.l, delayWorkingState.delayFeedbackAmount)) << 2;
				sample.r = tanH(multiply_32x32_rshift32(sample.r, delayWorkingState.delayFeedbackAmount)) << 2;
			}
		};
		switch (delayWorkingState.analog_saturation) {
		case 8:
			saturate([](int32_t input) { return getTanH<8>(input); });
			break;
		case 5:
			saturate([](int32_t input) { return getTanH<5>(input); });
			break;
		default:
			saturate([&](int32_t input) { return getTanHUnknown(input, delayWorkingState.analog_saturation); });
			break;
		}
	}

	else {
		for (StereoSample& sample : working_buffer) {
			// Leave more headroom, because making it clip sounds bad with pure digital
			sample.l = signed_saturate<32 - 3>(multiply_32x32_rshift32(sample.l, delayWorkingState.delayFeedbackAmount))
			           << 2;
			sample.r = signed_saturate<32 - 3>(multiply_32x32_rshift32(sample.r, delayWorkingState.delayFeedbackAmount))
			           << 2;
		}
	}

	// HPF on delay output, to stop it "farting out". Corner frequency is somewhere around 40Hz after many
	// repetitions
	for (StereoSample& sample : working_buffer) {
		int32_t distanceToGoL = sample.l - postLPFL;
		postLPFL += distanceToGoL >> 11;
		sample.l -= postLPFL;

		int32_t distanceToGoR = sample.r - postLPFR;
		postLPFR += distanceToGoR >> 11;
		sample.r -= postLPFR;
	}

	// Go through what we grabbed, sending it to the audio output buffer, and also preparing it to be fed back
	// into the delay
	const size_t n_zip = std::min(working_buffer.size(), buffer.size());
	for (size_t i_zip = 0; i_zip < n_zip; ++i_zip) {
		auto& input = working_buffer[i_zip];
		auto& output = buffer[i_zip];
		StereoSample current = input;

		// Feedback calculation, and combination with input
		if (pingPong && AudioEngine::renderInStereo) {
			input.l = current.r;
			input.r = ((output.l + output.r) >> 1) + current.l;
		}
		else {
			input += output;
		}

		// Output
		output += current;
	}

	// And actually feedback being applied back into the actual delay primary buffer...
	if (primaryBuffer.isActive()) {

		// Native
		if (primaryBuffer.isNative()) {
			StereoSample* writePos = primaryBufferOldPos - delaySpaceBetweenReadAndWrite;
			if (writePos < primaryBuffer.begin()) {
				writePos += primaryBuffer.sizeIncludingExtra;
			}

			for (StereoSample sample : working_buffer) {
				primaryBuffer.writeNativeAndMoveOn(sample, &writePos);
			}
		}

		// Resampling
		else {
			primaryBuffer.setCurrent(primaryBufferOldPos);
			primaryBuffer.longPos = primaryBufferOldLongPos;
			primaryBuffer.lastShortPos = primaryBufferOldLastShortPos;

			for (StereoSample sample : working_buffer) {
				// Move forward
				int32_t primaryStrength2 = primaryBuffer.advance([&] {
					primaryBuffer.moveOn(); //<
				});
				int32_t primaryStrength1 = 65536 - primaryStrength2;

				primaryBuffer.writeResampled(sample, primaryStrength1, primaryStrength2);
			}
		}
	}

	// And secondary buffer
	// If secondary buffer active, we need to tick it along and write to it too
	if (secondaryBuffer.isActive()) {

		// We want to disregard whatever the primary buffer told us, and just use the secondary one now
		wrapped = false;

		// Native
		if (secondaryBuffer.isNative()) {
			for (StereoSample sample : working_buffer) {
				wrapped = secondaryBuffer.clearAndMoveOn() || wrapped;
				sizeLeftUntilBufferSwap--;

				// Write to secondary buffer
				secondaryBuffer.writeNative(sample);
			};
		}

		// Resampled
		else {

			for (StereoSample sample : working_buffer) {
				// Move forward, and clear buffer as we go
				int32_t secondaryStrength2 = secondaryBuffer.advance([&] {
					wrapped = secondaryBuffer.clearAndMoveOn() || wrapped; //<
					sizeLeftUntilBufferSwap--;
				});

				int32_t secondaryStrength1 = 65536 - secondaryStrength2;

				// Write to secondary buffer
				secondaryBuffer.writeResampled(sample, secondaryStrength1, secondaryStrength2);
			}
		}

		if (sizeLeftUntilBufferSwap < 0) {
			copySecondaryToPrimary();
		}
	}

	if (wrapped) {
		hasWrapped();
	}
}

void Delay::processTapeHeads(std::span<StereoSample> working_buffer, StereoSample* primaryOldPos) {
	StereoSample* begin = primaryBuffer.begin();
	StereoSample* end = primaryBuffer.end();
	int32_t bufSize = static_cast<int32_t>(end - begin);
	if (!begin || bufSize < 16 || !primaryOldPos) {
		return;
	}

	auto readInterp = [&](float idxF, float& outL, float& outR) {
		float nF = static_cast<float>(bufSize);
		while (idxF < 0.0f) {
			idxF += nF;
		}
		while (idxF >= nF) {
			idxF -= nF;
		}
		int32_t i0 = static_cast<int32_t>(idxF);
		if (i0 >= bufSize) {
			i0 -= bufSize;
		}
		int32_t i1 = i0 + 1;
		if (i1 >= bufSize) {
			i1 = 0;
		}
		float frac = idxF - static_cast<float>(i0);
		outL = static_cast<float>(begin[i0].l) + frac * (static_cast<float>(begin[i1].l) - static_cast<float>(begin[i0].l));
		outR = static_cast<float>(begin[i0].r) + frac * (static_cast<float>(begin[i1].r) - static_cast<float>(begin[i0].r));
	};

	// Wow (~0.55 Hz) + flutter (~5.3 Hz) phase increments at 44.1 kHz
	constexpr float kWowInc = 2.0f * 3.14159265f * 0.55f / 44100.0f;
	constexpr float kFlutterInc = 2.0f * 3.14159265f * 5.3f / 44100.0f;
	// ~3.8 kHz 1-pole tape head darkening at 44.1 kHz
	constexpr float kTapeLpCoeff = 0.42f;
	constexpr float kInvQ31 = 1.0f / 2147483648.0f;

	int32_t baseW = static_cast<int32_t>(primaryOldPos - begin);
	if (baseW < 0 || baseW >= bufSize) {
		baseW = 0;
	}

	bool doFwd = (tapeMode == DelayTapeMode::SPACE_ECHO || tapeMode == DelayTapeMode::FWD_REV);
	bool doRev = (tapeMode == DelayTapeMode::REVERSE || tapeMode == DelayTapeMode::FWD_REV);
	float halfBuf = static_cast<float>(bufSize) * 0.5f;

	for (size_t i = 0; i < working_buffer.size(); i++) {
		int32_t wIdx = (baseW + static_cast<int32_t>(i)) % bufSize;
		float wobble = std::sin(tapeWowPhase) * 14.0f + std::sin(tapeFlutterPhase) * 2.5f;

		float sumL = 0.0f;
		float sumR = 0.0f;

		if (doFwd) {
			// RE-201 Space Echo uneven 3-head ratios across primaryBuffer
			float l1, r1, l2, r2, l3, r3;
			readInterp(static_cast<float>(wIdx) - 0.34f * static_cast<float>(bufSize) + wobble, l1, r1);
			readInterp(static_cast<float>(wIdx) - 0.67f * static_cast<float>(bufSize) + wobble * 1.3f, l2, r2);
			readInterp(static_cast<float>(wIdx) - 0.99f * static_cast<float>(bufSize) + wobble * 1.6f, l3, r3);
			sumL += (0.45f * l1 + 0.35f * l2 + 0.50f * l3) * kInvQ31;
			sumR += (0.45f * r1 + 0.35f * r2 + 0.50f * r3) * kInvQ31;
		}

		if (doRev) {
			// True -1x dual-grain reverse playback with click-free triangle crossfade
			// dA = (2 * reversePhase) % bufSize moves at +2 relative to write head => read moves at -1x
			uint32_t dA = (reversePhase * 2u) % static_cast<uint32_t>(bufSize);
			uint32_t dB = (dA + static_cast<uint32_t>(bufSize / 2)) % static_cast<uint32_t>(bufSize);
			float winA = 1.0f - std::abs((static_cast<float>(dA) / halfBuf) - 1.0f);
			float winB = 1.0f - winA;

			float la, ra, lb, rb;
			readInterp(static_cast<float>(wIdx) - static_cast<float>(dA) + wobble * 0.5f, la, ra);
			readInterp(static_cast<float>(wIdx) - static_cast<float>(dB) + wobble * 0.5f, lb, rb);
			float revL = (la * winA + lb * winB) * kInvQ31;
			float revR = (ra * winA + rb * winB) * kInvQ31;
			if (doFwd) {
				sumL = sumL * 0.65f + revL * 0.65f;
				sumR = sumR * 0.65f + revR * 0.65f;
			}
			else {
				sumL = revL;
				sumR = revR;
			}
			reversePhase = (reversePhase + 1u) % static_cast<uint32_t>(bufSize);
		}

		// Subtle tape darkening + soft saturation
		tapeLpL += kTapeLpCoeff * (sumL - tapeLpL);
		tapeLpR += kTapeLpCoeff * (sumR - tapeLpR);
		float satL = tapeLpL / (1.0f + 0.5f * std::abs(tapeLpL));
		float satR = tapeLpR / (1.0f + 0.5f * std::abs(tapeLpR));

		working_buffer[i].l = static_cast<q31_t>(std::clamp(satL * 2147483000.0f, -2147483000.0f, 2147483000.0f));
		working_buffer[i].r = static_cast<q31_t>(std::clamp(satR * 2147483000.0f, -2147483000.0f, 2147483000.0f));

		tapeWowPhase += kWowInc;
		if (tapeWowPhase >= 6.2831853f) {
			tapeWowPhase -= 6.2831853f;
		}
		tapeFlutterPhase += kFlutterInc;
		if (tapeFlutterPhase >= 6.2831853f) {
			tapeFlutterPhase -= 6.2831853f;
		}
	}
}
