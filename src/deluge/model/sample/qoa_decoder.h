/*
 * Copyright © 2024 Synthstrom Audible Limited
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

#include <cstdint>

class Cluster;
class Sample;

namespace deluge::model::sample {

constexpr uint32_t kQoaMagic = 0x716f6166U; // "qoaf"
constexpr uint32_t kQoaMinFilesize = 16;
constexpr uint32_t kQoaMaxChannels = 2;
constexpr uint32_t kQoaSliceLen = 20;
constexpr uint32_t kQoaSlicesPerFrame = 256;
constexpr uint32_t kQoaFrameLen = kQoaSlicesPerFrame * kQoaSliceLen; // 5120 samples per channel
constexpr uint32_t kQoaLmsLen = 4;
constexpr uint32_t kQoaFileHeaderSize = 8;
constexpr uint32_t kQoaFrameHeaderSize = 8;
constexpr uint32_t kQoaCheckpointInterval = 32; // Every 32 slices (8 checkpoints per 256-slice frame)
constexpr uint32_t kQoaNumCheckpoints = kQoaSlicesPerFrame / kQoaCheckpointInterval;

constexpr uint32_t qoaFrameSizeBytes(uint8_t numChannels) {
	return kQoaFrameHeaderSize + (kQoaLmsLen * 4U * numChannels) + (kQoaSlicesPerFrame * 8U * numChannels);
}

struct QoaHeaderInfo {
	uint32_t totalSamples;
	uint32_t sampleRate;
	uint8_t numChannels;
};

/// Parses the 16-byte QOA file header + first frame header.
/// Returns true if valid and supported (1 or 2 channels, non-zero samples and sampleRate).
bool parseQoaHeader(const uint8_t* bytes, uint32_t size, QoaHeaderInfo& outInfo);

/// Decodes a single 64-bit QOA slice (up to 20 samples) for one channel using NEON on ARM.
void qoaDecodeSliceChannel(uint64_t slice, int32_t history[kQoaLmsLen], int32_t weights[kQoaLmsLen],
                           int16_t* __restrict__ outSamples, uint32_t numSamples, int32_t outStride);

struct QoaLmsCheckpoint {
	int16_t history[kQoaMaxChannels][kQoaLmsLen];
	int16_t weights[kQoaMaxChannels][kQoaLmsLen];
};

/// Compact per-reader QOA streaming decoder state (~440 bytes).
/// Decodes one 20-sample slice at a time on demand, using ARM NEON for LMS prediction/update.
/// For reverse playback, caches 8 LMS checkpoints per frame to avoid O(N^2) frame re-decodes.
struct QoaStreamState {
	uint32_t currentSamplePos{0};
	uint32_t sliceStartSample{0};
	uint8_t sliceLen{0};
	bool lmsValid{false};

	int32_t revFrameIndex{-1};
	uint8_t revCheckpointsValid{0};

	int32_t history[kQoaMaxChannels][kQoaLmsLen]{};
	int32_t weights[kQoaMaxChannels][kQoaLmsLen]{};

	/// Decoded 16-bit interleaved PCM for the current slice (max 20 samples x 2 channels = 80 bytes).
	int16_t slicePcm[kQoaSliceLen * kQoaMaxChannels]{};

	/// Checkpoints at slices 0, 32, 64, ..., 224 for fast reverse seeking within a frame.
	QoaLmsCheckpoint revCheckpoints[kQoaNumCheckpoints]{};

	void reset() {
		currentSamplePos = 0;
		sliceStartSample = 0;
		sliceLen = 0;
		lmsValid = false;
		revFrameIndex = -1;
		revCheckpointsValid = 0;
	}

	/// Ensures `slicePcm` contains `targetSample`. Returns false if a required SD cluster is not loaded.
	bool ensureSliceForSample(Sample* sample, uint32_t targetSample, int8_t playDirection, Cluster* clusters[2],
	                          int32_t finalClusterIndex, int32_t priorityRating);

	/// Reads a single decoded sample at `targetSample` into `outL` (and `outR` if stereo).
	/// Returns false if a required SD cluster is not loaded.
	bool getSample(Sample* sample, uint8_t numChannels, uint32_t targetSample, int8_t playDirection,
	               Cluster* clusters[2], int32_t finalClusterIndex, int32_t priorityRating, int16_t& outL,
	               int16_t& outR) {
		if (targetSample < sliceStartSample || targetSample >= sliceStartSample + sliceLen) {
			if (!ensureSliceForSample(sample, targetSample, playDirection, clusters, finalClusterIndex,
			                          priorityRating)) {
				return false;
			}
		}
		uint32_t idx = (targetSample - sliceStartSample) * numChannels;
		outL = slicePcm[idx];
		outR = (numChannels == 2) ? slicePcm[idx + 1] : outL;
		return true;
	}

	/// Fast inline read for currentSamplePos, advancing currentSamplePos by playDirection.
	bool readNextSample(Sample* sample, uint8_t numChannels, int8_t playDirection, Cluster* clusters[2],
	                    int32_t finalClusterIndex, int32_t priorityRating, int16_t& outL, int16_t& outR) {
		uint32_t s = currentSamplePos;
		if (!getSample(sample, numChannels, s, playDirection, clusters, finalClusterIndex, priorityRating, outL,
		               outR)) {
			return false;
		}
		currentSamplePos = static_cast<uint32_t>(static_cast<int32_t>(s) + playDirection);
		return true;
	}
};

/// Decodes a range of QOA samples from clusters on `sample` (for waveform/percCache/crossfade/pitch).
/// Stops and returns the number of samples actually decoded if a cluster is not loaded.
uint32_t qoaDecodeSampleRange(Sample* sample, uint32_t startSample, uint32_t numSamples, int16_t* outInterleaved,
                              bool loadClustersImmediately = false);

} // namespace deluge::model::sample
