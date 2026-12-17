#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif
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

#include "model/sample/qoa_decoder.h"
#include "arm_neon_shim.h"
#include "model/sample/sample.h"
#include "storage/audio/audio_file_manager.h"
#include "storage/cluster/cluster.h"
#include "util/fixedpoint.h"
#include <algorithm>
#include <cstring>

namespace deluge::model::sample {

namespace {

alignas(16) constexpr int16_t kQoaDequantTab[16][8] = {
    {1, -1, 3, -3, 5, -5, 7, -7},
    {5, -5, 18, -18, 32, -32, 49, -49},
    {16, -16, 53, -53, 95, -95, 147, -147},
    {34, -34, 113, -113, 203, -203, 315, -315},
    {63, -63, 210, -210, 378, -378, 588, -588},
    {104, -104, 345, -345, 621, -621, 966, -966},
    {158, -158, 528, -528, 950, -950, 1477, -1477},
    {228, -228, 760, -760, 1368, -1368, 2128, -2128},
    {316, -316, 1053, -1053, 1895, -1895, 2947, -2947},
    {422, -422, 1405, -1405, 2529, -2529, 3934, -3934},
    {548, -548, 1828, -1828, 3290, -3290, 5117, -5117},
    {696, -696, 2320, -2320, 4176, -4176, 6496, -6496},
    {868, -868, 2893, -2893, 5207, -5207, 8099, -8099},
    {1064, -1064, 3548, -3548, 6386, -6386, 9933, -9933},
    {1286, -1286, 4288, -4288, 7718, -7718, 12005, -12005},
    {1536, -1536, 5120, -5120, 9216, -9216, 14336, -14336},
};

inline uint64_t readBe64(const uint8_t* p) {
	uint64_t v;
	std::memcpy(&v, p, sizeof(v));
	return __builtin_bswap64(v);
}

inline uint32_t readBe32(const uint8_t* p) {
	uint32_t v;
	std::memcpy(&v, p, sizeof(v));
	return __builtin_bswap32(v);
}

inline uint16_t readBe16(const uint8_t* p) {
	return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | static_cast<uint16_t>(p[1]));
}

/// Finds a loaded cluster by index, preferring the reader's pinned `clusters[0..1]`.
/// Advances `clusters[0]` -> `clusters[1]` when reading into `clusters[1]`.
/// Also proactively enqueues the next cluster when crossing the 50% mark of `clusters[0]`.
Cluster* acquireClusterForRead(Sample* sample, uint32_t clusterIdx, uint32_t offsetInCluster, int8_t playDirection,
                               Cluster* clusters[2], int32_t finalClusterIndex, int32_t priorityRating) {
	if (clusterIdx >= static_cast<uint32_t>(sample->clusters.getNumElements())) {
		return nullptr;
	}

	Cluster* target = nullptr;

	if (clusters[0] && clusters[0]->clusterIndex == clusterIdx) {
		if (!clusters[0]->loaded) {
			return nullptr;
		}
		target = clusters[0];
	}
	else if (clusters[1] && clusters[1]->clusterIndex == clusterIdx) {
		if (!clusters[1]->loaded) {
			return nullptr;
		}
		// Advance clusters[0] -> clusters[1]
		if (clusters[0]) {
			audioFileManager.removeReasonFromCluster(*clusters[0], "Q001");
		}
		clusters[0] = clusters[1];
		clusters[1] = nullptr;
		target = clusters[0];
	}
	else {
		Cluster* c = sample->clusters.getElement(clusterIdx)->cluster;
		if (c && c->loaded) {
			target = c;
		}
		else {
			return nullptr;
		}
	}

	// Lazy lookahead: only enqueue clusters[1] once we enter the second half of clusters[0]
	// (each 32KB QOA cluster holds ~0.92s stereo / ~1.84s mono, so 16KB lookahead = ~0.46s stereo!).
	if (clusters[0] && clusters[0]->clusterIndex == clusterIdx && clusters[1] == nullptr) {
		if (playDirection == 1 && offsetInCluster >= (Cluster::size >> 1)) {
			int32_t nextIdx = static_cast<int32_t>(clusterIdx) + 1;
			if (nextIdx <= finalClusterIndex && nextIdx < sample->clusters.getNumElements()) {
				clusters[1] = sample->clusters.getElement(nextIdx)->getCluster(sample, nextIdx, CLUSTER_ENQUEUE,
				                                                               priorityRating);
			}
		}
		else if (playDirection == -1 && offsetInCluster <= (Cluster::size >> 1)) {
			int32_t nextIdx = static_cast<int32_t>(clusterIdx) - 1;
			if (nextIdx >= finalClusterIndex && nextIdx >= 0) {
				clusters[1] = sample->clusters.getElement(nextIdx)->getCluster(sample, nextIdx, CLUSTER_ENQUEUE,
				                                                               priorityRating);
			}
		}
	}

	return target;
}

bool readQoaBytes(Sample* sample, uint32_t fileOffset, uint8_t* dst, uint32_t len, int8_t playDirection,
                  Cluster* clusters[2], int32_t finalClusterIndex, int32_t priorityRating) {
	if (fileOffset + len > sample->qoaFileSizeBytes) {
		return false;
	}

	uint32_t clusterIdx = fileOffset >> Cluster::size_magnitude;
	uint32_t offsetInCluster = fileOffset & (Cluster::size - 1);

	Cluster* c = acquireClusterForRead(sample, clusterIdx, offsetInCluster, playDirection, clusters, finalClusterIndex,
	                                   priorityRating);
	if (!c) {
		return false;
	}

	if (offsetInCluster + len <= Cluster::size) {
		std::memcpy(dst, c->data + offsetInCluster, len);
		return true;
	}

	uint32_t firstPart = Cluster::size - offsetInCluster;
	std::memcpy(dst, c->data + offsetInCluster, firstPart);

	// Ensure next cluster is loaded for the remainder
	Cluster* nextC =
	    acquireClusterForRead(sample, clusterIdx + 1, 0, playDirection, clusters, finalClusterIndex, priorityRating);
	if (!nextC) {
		return false;
	}

	std::memcpy(dst + firstPart, nextC->data, len - firstPart);
	return true;
}

bool readQoaBytesDirect(Sample* sample, uint32_t fileOffset, uint8_t* dst, uint32_t len, bool loadImmediately) {
	if (fileOffset + len > sample->qoaFileSizeBytes) {
		return false;
	}

	uint32_t clusterIdx = fileOffset >> Cluster::size_magnitude;
	uint32_t offsetInCluster = fileOffset & (Cluster::size - 1);

	auto getLoaded = [&](uint32_t idx) -> Cluster* {
		if (idx >= static_cast<uint32_t>(sample->clusters.getNumElements())) {
			return nullptr;
		}
		if (loadImmediately) {
			return sample->clusters.getElement(idx)->getCluster(sample, idx, CLUSTER_LOAD_IMMEDIATELY);
		}
		Cluster* c = sample->clusters.getElement(idx)->cluster;
		return (c && c->loaded) ? c : nullptr;
	};

	Cluster* c = getLoaded(clusterIdx);
	if (!c) {
		return false;
	}

	if (offsetInCluster + len <= Cluster::size) {
		std::memcpy(dst, c->data + offsetInCluster, len);
		if (loadImmediately) {
			audioFileManager.removeReasonFromCluster(*c, "Q002");
		}
		return true;
	}

	uint32_t firstPart = Cluster::size - offsetInCluster;
	std::memcpy(dst, c->data + offsetInCluster, firstPart);
	if (loadImmediately) {
		audioFileManager.removeReasonFromCluster(*c, "Q003");
	}

	Cluster* nextC = getLoaded(clusterIdx + 1);
	if (!nextC) {
		return false;
	}
	std::memcpy(dst + firstPart, nextC->data, len - firstPart);
	if (loadImmediately) {
		audioFileManager.removeReasonFromCluster(*nextC, "Q004");
	}
	return true;
}

} // namespace

bool parseQoaHeader(const uint8_t* bytes, uint32_t size, QoaHeaderInfo& outInfo) {
	if (size < kQoaMinFilesize) {
		return false;
	}
	uint32_t magic = readBe32(bytes);
	if (magic != kQoaMagic) {
		return false;
	}

	uint32_t totalSamples = readBe32(bytes + 4);
	if (totalSamples == 0) {
		return false; // Streaming QOA (0 samples) is not supported
	}

	uint64_t frameHeader = readBe64(bytes + 8);
	uint8_t channels = static_cast<uint8_t>((frameHeader >> 56) & 0xffU);
	uint32_t sampleRate = static_cast<uint32_t>((frameHeader >> 32) & 0xffffffU);

	if (channels == 0 || channels > kQoaMaxChannels || sampleRate == 0) {
		return false;
	}

	outInfo.totalSamples = totalSamples;
	outInfo.sampleRate = sampleRate;
	outInfo.numChannels = channels;
	return true;
}

void qoaDecodeSliceChannel(uint64_t slice, int32_t history[kQoaLmsLen], int32_t weights[kQoaLmsLen],
                           int16_t* __restrict__ outSamples, uint32_t numSamples, int32_t outStride) {
	const uint32_t sf = static_cast<uint32_t>((slice >> 60) & 0xfU);
	slice <<= 4;
	const int16_t* __restrict__ dequantRow = kQoaDequantTab[sf];

#if defined(__ARM_NEON)
	int32x4_t vHist = vld1q_s32(history);
	int32x4_t vWeights = vld1q_s32(weights);
	const int32x4_t vZero = vdupq_n_s32(0);

	for (uint32_t i = 0; i < numSamples; i++) {
		int32x4_t prod = vmulq_s32(vWeights, vHist);
		int32x2_t sum2 = vpadd_s32(vget_low_s32(prod), vget_high_s32(prod));
		int32_t predicted = vget_lane_s32(vpadd_s32(sum2, sum2), 0) >> 13;

		uint32_t quantized = static_cast<uint32_t>((slice >> 61) & 0x7U);
		slice <<= 3;
		int32_t dequantized = dequantRow[quantized];
		int32_t reconstructed = signed_saturate<16>(predicted + dequantized);

		outSamples[i * outStride] = static_cast<int16_t>(reconstructed);

		int32_t delta = dequantized >> 4;
		uint32x4_t negMask = vcltq_s32(vHist, vZero);
		int32x4_t adj = vbslq_s32(negMask, vdupq_n_s32(-delta), vdupq_n_s32(delta));
		vWeights = vaddq_s32(vWeights, adj);
		vHist = vextq_s32(vHist, vdupq_n_s32(reconstructed), 1);
	}

	vst1q_s32(history, vHist);
	vst1q_s32(weights, vWeights);
#else
	int32_t h0 = history[0], h1 = history[1], h2 = history[2], h3 = history[3];
	int32_t w0 = weights[0], w1 = weights[1], w2 = weights[2], w3 = weights[3];

	for (uint32_t i = 0; i < numSamples; i++) {
		int32_t predicted = (w0 * h0 + w1 * h1 + w2 * h2 + w3 * h3) >> 13;
		uint32_t quantized = static_cast<uint32_t>((slice >> 61) & 0x7U);
		slice <<= 3;
		int32_t dequantized = dequantRow[quantized];
		int32_t reconstructed = signed_saturate<16>(predicted + dequantized);

		outSamples[i * outStride] = static_cast<int16_t>(reconstructed);

		int32_t delta = dequantized >> 4;
		w0 += (h0 < 0) ? -delta : delta;
		w1 += (h1 < 0) ? -delta : delta;
		w2 += (h2 < 0) ? -delta : delta;
		w3 += (h3 < 0) ? -delta : delta;

		h0 = h1;
		h1 = h2;
		h2 = h3;
		h3 = reconstructed;
	}

	history[0] = h0;
	history[1] = h1;
	history[2] = h2;
	history[3] = h3;
	weights[0] = w0;
	weights[1] = w1;
	weights[2] = w2;
	weights[3] = w3;
#endif
}

bool QoaStreamState::ensureSliceForSample(Sample* sample, uint32_t targetSample, int8_t playDirection,
                                          Cluster* clusters[2], int32_t finalClusterIndex, int32_t priorityRating) {
	if (targetSample >= sample->lengthInSamples) {
		return false;
	}

	const uint8_t numChannels = sample->numChannels;
	const uint32_t frameSize = sample->qoaFrameSizeBytes;
	const uint32_t frameIdx = targetSample / kQoaFrameLen;
	const uint32_t sampleInFrame = targetSample % kQoaFrameLen;
	const uint32_t targetSliceIdx = sampleInFrame / kQoaSliceLen;
	const uint32_t frameOffset = kQoaFileHeaderSize + frameIdx * frameSize;
	const uint32_t lmsBytesPerFrame = kQoaLmsLen * 4U * numChannels;
	const uint32_t slicesOffset = frameOffset + kQoaFrameHeaderSize + lmsBytesPerFrame;

	// Fast path: sequential forward to the immediately following slice in the same frame!
	if (lmsValid && targetSample == sliceStartSample + sliceLen && targetSliceIdx > 0
	    && frameIdx == (sliceStartSample / kQoaFrameLen)) {
		uint8_t sliceBuf[8 * kQoaMaxChannels];
		const uint32_t sliceFileOffset = slicesOffset + targetSliceIdx * 8U * numChannels;
		if (!readQoaBytes(sample, sliceFileOffset, sliceBuf, 8U * numChannels, playDirection, clusters,
		                  finalClusterIndex, priorityRating)) {
			return false;
		}

		uint32_t remaining = static_cast<uint32_t>(sample->lengthInSamples) - (frameIdx * kQoaFrameLen + targetSliceIdx * kQoaSliceLen);
		uint32_t count = std::min(kQoaSliceLen, remaining);

		for (uint8_t c = 0; c < numChannels; c++) {
			uint64_t slice = readBe64(sliceBuf + c * 8U);
			qoaDecodeSliceChannel(slice, history[c], weights[c], slicePcm + c, count, numChannels);
		}

		sliceStartSample = frameIdx * kQoaFrameLen + targetSliceIdx * kQoaSliceLen;
		sliceLen = static_cast<uint8_t>(count);
		return true;
	}

	// If reversing within a frame and we already built checkpoints for this frame, jump to nearest checkpoint!
	uint32_t startSliceIdx = 0;
	if (playDirection == -1 && revFrameIndex == static_cast<int32_t>(frameIdx) && revCheckpointsValid) {
		uint32_t ckptIdx = targetSliceIdx / kQoaCheckpointInterval;
		startSliceIdx = ckptIdx * kQoaCheckpointInterval;
		for (uint8_t c = 0; c < numChannels; c++) {
			for (uint32_t i = 0; i < kQoaLmsLen; i++) {
				history[c][i] = revCheckpoints[ckptIdx].history[c][i];
				weights[c][i] = revCheckpoints[ckptIdx].weights[c][i];
			}
		}
	}
	else {
		// Load frame header + initial LMS state
		uint8_t headerAndLms[kQoaFrameHeaderSize + kQoaLmsLen * 4U * kQoaMaxChannels];
		if (!readQoaBytes(sample, frameOffset, headerAndLms, kQoaFrameHeaderSize + lmsBytesPerFrame, playDirection,
		                  clusters, finalClusterIndex, priorityRating)) {
			return false;
		}

		for (uint8_t c = 0; c < numChannels; c++) {
			const uint8_t* lmsPtr = headerAndLms + kQoaFrameHeaderSize + c * 16U;
			for (uint32_t i = 0; i < kQoaLmsLen; i++) {
				history[c][i] = static_cast<int16_t>(readBe16(lmsPtr + i * 2U));
				weights[c][i] = static_cast<int16_t>(readBe16(lmsPtr + 8U + i * 2U));
			}
		}

		// If reversing, populate checkpoints for the whole frame up to the last needed slice (or all 8 checkpoints)
		if (playDirection == -1) {
			revFrameIndex = static_cast<int32_t>(frameIdx);
			revCheckpointsValid = 1;
		}
		else {
			revFrameIndex = -1;
			revCheckpointsValid = 0;
		}
	}

	// Decode slices from startSliceIdx through targetSliceIdx (and if building reverse checkpoints, save them)
	uint32_t decodeEndSlice = targetSliceIdx;
	if (playDirection == -1 && revFrameIndex == static_cast<int32_t>(frameIdx) && startSliceIdx == 0
	    && targetSliceIdx >= kQoaCheckpointInterval) {
		// Save checkpoint 0 and all intermediate checkpoints up to targetSliceIdx
		for (uint32_t sIdx = 0; sIdx <= decodeEndSlice; sIdx++) {
			if ((sIdx % kQoaCheckpointInterval) == 0) {
				uint32_t ckptIdx = sIdx / kQoaCheckpointInterval;
				for (uint8_t c = 0; c < numChannels; c++) {
					for (uint32_t i = 0; i < kQoaLmsLen; i++) {
						revCheckpoints[ckptIdx].history[c][i] = static_cast<int16_t>(history[c][i]);
						revCheckpoints[ckptIdx].weights[c][i] = static_cast<int16_t>(weights[c][i]);
					}
				}
			}

			uint8_t sliceBuf[8 * kQoaMaxChannels];
			const uint32_t sliceFileOffset = slicesOffset + sIdx * 8U * numChannels;
			if (!readQoaBytes(sample, sliceFileOffset, sliceBuf, 8U * numChannels, playDirection, clusters,
			                  finalClusterIndex, priorityRating)) {
				lmsValid = false;
				return false;
			}

			uint32_t remaining =
			    static_cast<uint32_t>(sample->lengthInSamples) - (frameIdx * kQoaFrameLen + sIdx * kQoaSliceLen);
			uint32_t count = std::min(kQoaSliceLen, remaining);

			for (uint8_t c = 0; c < numChannels; c++) {
				uint64_t slice = readBe64(sliceBuf + c * 8U);
				qoaDecodeSliceChannel(slice, history[c], weights[c], slicePcm + c, count, numChannels);
			}

			if (sIdx == targetSliceIdx) {
				sliceStartSample = frameIdx * kQoaFrameLen + sIdx * kQoaSliceLen;
				sliceLen = static_cast<uint8_t>(count);
			}
		}
		lmsValid = true;
		return true;
	}

	for (uint32_t sIdx = startSliceIdx; sIdx <= decodeEndSlice; sIdx++) {
		uint8_t sliceBuf[8 * kQoaMaxChannels];
		const uint32_t sliceFileOffset = slicesOffset + sIdx * 8U * numChannels;
		if (!readQoaBytes(sample, sliceFileOffset, sliceBuf, 8U * numChannels, playDirection, clusters,
		                  finalClusterIndex, priorityRating)) {
			lmsValid = false;
			return false;
		}

		uint32_t remaining =
		    static_cast<uint32_t>(sample->lengthInSamples) - (frameIdx * kQoaFrameLen + sIdx * kQoaSliceLen);
		uint32_t count = std::min(kQoaSliceLen, remaining);

		for (uint8_t c = 0; c < numChannels; c++) {
			uint64_t slice = readBe64(sliceBuf + c * 8U);
			qoaDecodeSliceChannel(slice, history[c], weights[c], slicePcm + c, count, numChannels);
		}

		if (sIdx == targetSliceIdx) {
			sliceStartSample = frameIdx * kQoaFrameLen + sIdx * kQoaSliceLen;
			sliceLen = static_cast<uint8_t>(count);
		}
	}

	lmsValid = true;
	return true;
}

uint32_t qoaDecodeSampleRange(Sample* sample, uint32_t startSample, uint32_t numSamples, int16_t* outInterleaved,
                              bool loadClustersImmediately) {
	if (!sample->isQoa || startSample >= sample->lengthInSamples || numSamples == 0) {
		return 0;
	}

	const uint8_t numChannels = sample->numChannels;
	const uint32_t frameSize = sample->qoaFrameSizeBytes;
	const uint32_t lmsBytesPerFrame = kQoaLmsLen * 4U * numChannels;

	uint32_t endSample = std::min<uint32_t>(static_cast<uint32_t>(sample->lengthInSamples), startSample + numSamples);
	uint32_t decodedCount = 0;
	uint32_t curSample = startSample;

	int32_t history[kQoaMaxChannels][kQoaLmsLen]{};
	int32_t weights[kQoaMaxChannels][kQoaLmsLen]{};
	int16_t tempSlice[kQoaSliceLen * kQoaMaxChannels];

	uint32_t curFrameIdx = 0xFFFFFFFFU;
	uint32_t nextSliceToDecode = 0;

	while (curSample < endSample) {
		uint32_t frameIdx = curSample / kQoaFrameLen;
		uint32_t sampleInFrame = curSample % kQoaFrameLen;
		uint32_t sliceIdx = sampleInFrame / kQoaSliceLen;
		uint32_t offsetInSlice = sampleInFrame % kQoaSliceLen;
		uint32_t frameOffset = kQoaFileHeaderSize + frameIdx * frameSize;
		uint32_t slicesOffset = frameOffset + kQoaFrameHeaderSize + lmsBytesPerFrame;

		if (frameIdx != curFrameIdx) {
			uint8_t headerAndLms[kQoaFrameHeaderSize + kQoaLmsLen * 4U * kQoaMaxChannels];
			if (!readQoaBytesDirect(sample, frameOffset, headerAndLms, kQoaFrameHeaderSize + lmsBytesPerFrame,
			                        loadClustersImmediately)) {
				break;
			}
			for (uint8_t c = 0; c < numChannels; c++) {
				const uint8_t* lmsPtr = headerAndLms + kQoaFrameHeaderSize + c * 16U;
				for (uint32_t i = 0; i < kQoaLmsLen; i++) {
					history[c][i] = static_cast<int16_t>(readBe16(lmsPtr + i * 2U));
					weights[c][i] = static_cast<int16_t>(readBe16(lmsPtr + 8U + i * 2U));
				}
			}
			curFrameIdx = frameIdx;
			nextSliceToDecode = 0;
		}

		// Advance from nextSliceToDecode up to sliceIdx
		while (nextSliceToDecode <= sliceIdx) {
			uint8_t sliceBuf[8 * kQoaMaxChannels];
			uint32_t sliceFileOffset = slicesOffset + nextSliceToDecode * 8U * numChannels;
			if (!readQoaBytesDirect(sample, sliceFileOffset, sliceBuf, 8U * numChannels, loadClustersImmediately)) {
				return decodedCount;
			}

			uint32_t sliceFirstSample = frameIdx * kQoaFrameLen + nextSliceToDecode * kQoaSliceLen;
			uint32_t remaining = static_cast<uint32_t>(sample->lengthInSamples) - sliceFirstSample;
			uint32_t count = std::min(kQoaSliceLen, remaining);

			for (uint8_t c = 0; c < numChannels; c++) {
				uint64_t slice = readBe64(sliceBuf + c * 8U);
				qoaDecodeSliceChannel(slice, history[c], weights[c], tempSlice + c, count, numChannels);
			}

			if (nextSliceToDecode == sliceIdx) {
				uint32_t availInSlice = count - offsetInSlice;
				uint32_t toCopy = std::min(availInSlice, endSample - curSample);
				std::memcpy(outInterleaved + decodedCount * numChannels, tempSlice + offsetInSlice * numChannels,
				            toCopy * numChannels * sizeof(int16_t));
				decodedCount += toCopy;
				curSample += toCopy;
			}

			nextSliceToDecode++;
		}
	}

	return decodedCount;
}

} // namespace deluge::model::sample
