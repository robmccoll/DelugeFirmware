/*
 * Transient / Onset Autoslicer DSP for Deluge custom firmware:
 *   - Zero heap allocation (streaming frame-by-frame dual-band energy flux)
 *   - Detects both low-end kicks and sharp snares/hi-hats in dense drum breaks
 *   - Adaptive local threshold + tunable sensitivity (0..1) + min-gap debounce
 *   - Pre-attack snap to quietest point / zero crossing to avoid clicks
 */
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace deluge::dsp::slicer {

struct Config {
	float sensitivity{0.55f}; // 0.0 = only loudest hits, 1.0 = sensitive ghost notes/hats
	float minGapMs{55.0f};    // debounce between slices
	int32_t maxSlices{64};
	int32_t sampleRate{44100};
};

// Generic streaming reader overload (used directly on Deluge Sample clusters with zero heap copy)
template <typename Reader>
inline int32_t detectTransientsFromReader(Reader&& readMono, int32_t numFrames, const Config& cfg,
                                          int32_t* outSlicePositions, int32_t maxOutSlices) {
	if (numFrames <= 0 || !outSlicePositions || maxOutSlices <= 0) {
		return 0;
	}

	const int32_t sr = std::max<int32_t>(8000, cfg.sampleRate);
	const float sens = std::clamp(std::isfinite(cfg.sensitivity) ? cfg.sensitivity : 0.55f, 0.0f, 1.0f);
	const int32_t maxSlices = std::min<int32_t>(cfg.maxSlices, maxOutSlices);
	const int32_t minGapFrames = std::max<int32_t>(1, static_cast<int32_t>((cfg.minGapMs * 0.001f) * sr));
	constexpr int32_t kHop = 128;

	// First pass: check overall peak to ignore pure silence
	float globalPeak = 0.0f;
	for (int32_t i = 0; i < numFrames; i++) {
		const float v = std::abs(readMono(i));
		if (v > globalPeak) {
			globalPeak = v;
		}
	}
	if (globalPeak < 0.005f) {
		outSlicePositions[0] = 0;
		return 1;
	}
	const float invPeak = 1.0f / globalPeak;

	// Threshold multiplier mapped from sensitivity (higher sens = lower multiplier)
	// sensitivity 0.0 -> ~3.4x local avg, 0.55 -> ~1.95x, 1.0 -> ~1.12x
	const float threshMult = 3.4f - sens * 2.28f;
	const float absFloor = 0.035f + (1.0f - sens) * 0.14f;

	int32_t numSlices = 0;
	int32_t lastSliceFrame = -minGapFrames;
	float lastSliceNovelty = 0.0f;
	const int32_t stealWinFrames = static_cast<int32_t>(0.060f * sr);

	float prevLp = 0.0f;
	float prevRmsAll = 0.0f;
	float prevRmsHi = 0.0f;
	float adaptiveAvg = 0.0f;

	// Keep 2 previous novelty values for crisp 3-point local peak picking
	float nov2 = 0.0f;
	float nov1 = 0.0f;
	float avg1 = 0.0f;

	for (int32_t hopStart = 0; hopStart < numFrames; hopStart += kHop) {
		const int32_t hopEnd = std::min<int32_t>(hopStart + kHop, numFrames);
		const int32_t count = hopEnd - hopStart;

		float eAll = 0.0f;
		float eHi = 0.0f;
		for (int32_t i = hopStart; i < hopEnd; i++) {
			const float x = readMono(i) * invPeak;
			// Simple 1-pole split to emphasize transient attacks (snares/hats) alongside kicks
			prevLp += 0.18f * (x - prevLp);
			const float hi = x - prevLp;
			eAll += x * x;
			eHi += hi * hi;
		}
		const float rmsAll = std::sqrt(eAll / static_cast<float>(count));
		const float rmsHi = std::sqrt(eHi / static_cast<float>(count));

		// Positive energy flux (broadband + high-frequency weighted)
		const float fluxAll = std::max(0.0f, rmsAll - prevRmsAll);
		const float fluxHi = std::max(0.0f, rmsHi - prevRmsHi);
		const float novelty = fluxAll * 0.80f + fluxHi * 0.55f;
		prevRmsAll = rmsAll;
		prevRmsHi = rmsHi;

		// Track local background novelty with slow decay
		adaptiveAvg = std::max(novelty * 0.25f + adaptiveAvg * 0.75f, adaptiveAvg * 0.90f);

		// Check if nov1 (previous hop) is a local peak above adaptive threshold
		const float thresh = std::max(absFloor, avg1 * threshMult);
		if (hopStart >= kHop * 2 && nov1 > nov2 && nov1 >= novelty && nov1 > thresh) {
			const int32_t peakFrame = hopStart - kHop;
			const int32_t gap = peakFrame - lastSliceFrame;
			const bool canAppend = (gap >= minGapFrames && numSlices < maxSlices);
			const bool canSteal = (numSlices > 0 && gap > 0 && gap <= stealWinFrames && nov1 > lastSliceNovelty * 1.35f);
			if (canAppend || canSteal) {
				// Snap backward up to 3 ms to quietest zero-crossing-ish pre-attack point
				const int32_t snapWin = std::min<int32_t>(static_cast<int32_t>(0.003f * sr), peakFrame);
				int32_t bestFrame = peakFrame;
				float bestAbs = std::abs(readMono(peakFrame));
				for (int32_t k = 1; k <= snapWin; k++) {
					const int32_t cand = peakFrame - k;
					const float a = std::abs(readMono(cand));
					if (a < bestAbs) {
						bestAbs = a;
						bestFrame = cand;
					}
				}
				if (canSteal) {
					const int32_t replaceIdx = numSlices - 1;
					if (replaceIdx == 0 && bestFrame <= static_cast<int32_t>(0.04f * sr)) {
						bestFrame = 0;
					}
					outSlicePositions[replaceIdx] = bestFrame;
				}
				else {
					// Ensure first slice starts near 0 if very close to beginning
					if (numSlices == 0 && bestFrame <= static_cast<int32_t>(0.04f * sr)) {
						bestFrame = 0;
					}
					outSlicePositions[numSlices++] = bestFrame;
				}
				lastSliceFrame = peakFrame;
				lastSliceNovelty = nov1;
			}
		}

		nov2 = nov1;
		nov1 = novelty;
		avg1 = adaptiveAvg;
	}

	if (numSlices == 0) {
		outSlicePositions[0] = 0;
		return 1;
	}
	// Guarantee index 0 exists if the break started with a soft pickup or slight gap
	if (outSlicePositions[0] > static_cast<int32_t>(0.04f * sr) && numSlices < maxSlices) {
		for (int32_t i = numSlices; i > 0; i--) {
			outSlicePositions[i] = outSlicePositions[i - 1];
		}
		outSlicePositions[0] = 0;
		numSlices++;
	}
	return numSlices;
}

// Streaming frame-hop onset detector on interleaved 16-bit PCM
inline int32_t detectTransients(const int16_t* samples, int32_t numFrames, int32_t numChannels, const Config& cfg,
                                int32_t* outSlicePositions, int32_t maxOutSlices) {
	if (!samples || numFrames <= 0 || numChannels <= 0 || !outSlicePositions || maxOutSlices <= 0) {
		return 0;
	}
	auto readMono = [&](int32_t frame) -> float {
		if (frame < 0 || frame >= numFrames) {
			return 0.0f;
		}
		const int32_t base = frame * numChannels;
		float sum = 0.0f;
		for (int32_t c = 0; c < numChannels; c++) {
			sum += static_cast<float>(samples[base + c]);
		}
		return (sum / static_cast<float>(numChannels)) * (1.0f / 32768.0f);
	};
	return detectTransientsFromReader(readMono, numFrames, cfg, outSlicePositions, maxOutSlices);
}

} // namespace deluge::dsp::slicer
