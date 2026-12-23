/*
 * Fixed 4-Bus FX Send/Return Matrix for Deluge custom firmware (Phase 1):
 *   - kNumSendBuses = 4 stereo buses (FX1..FX4), zero heap allocation
 *   - Strict forward-only acyclic inter-bus routing (bus i may send only to j > i)
 *   - Per-clip send amounts (mapped from UNPATCHED_SEND_1..UNPATCHED_SEND_4)
 *   - Idle auto-sleep with tail hysteresis (skips DSP callback when silent)
 *   - Safe bus deletion (zero raw pointers) + BusSnapshot for Undo/Redo
 *   - Active-source inspection helper (ready for Phase 2 Hold-FXn grid overlay)
 */
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace deluge::dsp::sends {

constexpr int32_t kNumSendBuses = 4;
constexpr int32_t kMaxBlockFrames = 128;
constexpr int32_t kIdleBlocksThreshold = 32; // ~93 ms @ 44.1 kHz / 128 frames
constexpr float kInvQ31 = 1.0f / 2147483648.0f;
constexpr float kQ31 = 2147483647.0f;
constexpr float kSleepEnergyEps = 1e-5f;

inline int32_t clampQ31(float x) {
	if (!std::isfinite(x)) {
		return 0;
	}
	return static_cast<int32_t>(std::clamp(x, -0.99999f, 0.99999f) * kQ31);
}

inline float unpatchedQ31ToUnit(int32_t v) {
	// Maps Deluge unpatched param range [-2^31 .. +2^31-1] to [0.0 .. 1.0]
	const float norm = (static_cast<float>(v) + 2147483648.0f) * (1.0f / 4294967295.0f);
	return std::clamp(std::isfinite(norm) ? norm : 0.0f, 0.0f, 1.0f);
}

struct BusState {
	float returnVolume{1.0f};                    // 0.0 .. 1.0
	float returnPan{0.0f};                       // -1.0 (L) .. +1.0 (R)
	bool muted{false};
	bool soloed{false};
	float forwardSend[kNumSendBuses]{};          // only indices > busIndex are permitted
	int32_t silentBlocks{kIdleBlocksThreshold};  // starts asleep until audio arrives
	bool sleeping{true};
	float meterPeak{0.0f};                       // smoothed output peak 0..1 for UI meters
	int32_t activeProcessCalls{0};               // diagnostic counter for testing/profiling
};

struct BusSnapshot {
	int32_t busIndex{0};
	BusState state{};
	std::array<float, 64> priorClipSends{};          // snapshots up to 64 clips for Undo/Redo
	std::array<float, kNumSendBuses> priorIncomingSends{}; // incoming forwardSend[busIndex] from i < busIndex
	int32_t numClips{0};
};

struct ActiveSource {
	int32_t sourceId{-1};
	float amount{0.0f};
};

class SendBusMatrix {
public:
	// Scratch interleaved Q31 stereo buffers (4 * 128 * 2 * 4B = 4 KB total)
	int32_t busBuffers[kNumSendBuses][kMaxBlockFrames * 2]{};
	BusState buses[kNumSendBuses]{};

	void resetAll() {
		std::memset(busBuffers, 0, sizeof(busBuffers));
		for (int32_t b = 0; b < kNumSendBuses; b++) {
			buses[b] = BusState{};
		}
	}

	void beginBlock(int32_t numFrames) {
		const int32_t frames = std::clamp<int32_t>(numFrames, 0, kMaxBlockFrames);
		const std::size_t bytes = static_cast<std::size_t>(frames) * 2 * sizeof(int32_t);
		for (int32_t b = 0; b < kNumSendBuses; b++) {
			std::memset(busBuffers[b], 0, bytes);
		}
	}

	// Enforce forward-only acyclic inter-bus routing: returns false if rejected
	bool setInterBusSend(int32_t fromBus, int32_t toBus, float amount) {
		if (fromBus < 0 || fromBus >= kNumSendBuses || toBus < 0 || toBus >= kNumSendBuses) {
			return false;
		}
		if (toBus <= fromBus) {
			// Reject self-send or backward send to structurally prevent feedback loops
			return false;
		}
		buses[fromBus].forwardSend[toBus] = std::clamp(std::isfinite(amount) ? amount : 0.0f, 0.0f, 1.0f);
		return true;
	}

	// Sum a stereo Q31 source block into busIdx at sendAmount [0..1]
	void addToBus(int32_t busIdx, const int32_t* srcLR, int32_t numFrames, float sendAmount) {
		if (busIdx < 0 || busIdx >= kNumSendBuses || !srcLR || numFrames <= 0) {
			return;
		}
		const float amt = std::clamp(std::isfinite(sendAmount) ? sendAmount : 0.0f, 0.0f, 1.0f);
		if (amt <= 1e-6f) {
			return;
		}
		const int32_t frames = std::min<int32_t>(numFrames, kMaxBlockFrames);
		int32_t* dst = busBuffers[busIdx];
		float peak = 0.0f;
		for (int32_t i = 0; i < frames * 2; i++) {
			const float cur = static_cast<float>(dst[i]) * kInvQ31;
			const float add = static_cast<float>(srcLR[i]) * kInvQ31 * amt;
			const float sum = cur + add;
			if (std::abs(add) > peak) {
				peak = std::abs(add);
			}
			dst[i] = clampQ31(sum);
		}
		if (peak > kSleepEnergyEps) {
			buses[busIdx].sleeping = false;
			buses[busIdx].silentBlocks = 0;
		}
	}

	// Helper to sum from all 4 per-clip send amounts in one call
	void addSourceAllBuses(const int32_t* srcLR, int32_t numFrames, const float sendAmounts[kNumSendBuses]) {
		if (!srcLR || !sendAmounts) {
			return;
		}
		for (int32_t b = 0; b < kNumSendBuses; b++) {
			addToBus(b, srcLR, numFrames, sendAmounts[b]);
		}
	}

	// Process FX1 -> FX2 -> FX3 -> FX4 strictly in forward order and mix into masterLR
	template <typename ProcessFn>
	void renderAndMixToMaster(int32_t* masterLR, int32_t numFrames, ProcessFn&& processBus) {
		if (!masterLR || numFrames <= 0) {
			return;
		}
		const int32_t frames = std::min<int32_t>(numFrames, kMaxBlockFrames);

		bool anySolo = false;
		for (int32_t b = 0; b < kNumSendBuses; b++) {
			if (buses[b].soloed) {
				anySolo = true;
				break;
			}
		}

		for (int32_t b = 0; b < kNumSendBuses; b++) {
			BusState& st = buses[b];
			if (st.sleeping) {
				st.meterPeak *= 0.85f;
				continue;
			}

			// Run the bus's FX chain (e.g., GlobalEffectable / ModFXProcessor)
			processBus(b, busBuffers[b], frames);
			st.activeProcessCalls++;

			// Measure post-FX energy for idle auto-sleep & UI meter
			float blockPeak = 0.0f;
			for (int32_t i = 0; i < frames * 2; i++) {
				const float v = std::abs(static_cast<float>(busBuffers[b][i]) * kInvQ31);
				if (v > blockPeak) {
					blockPeak = v;
				}
			}
			st.meterPeak = std::max(blockPeak, st.meterPeak * 0.90f);
			if (blockPeak < kSleepEnergyEps) {
				st.silentBlocks++;
				if (st.silentBlocks >= kIdleBlocksThreshold) {
					st.sleeping = true;
				}
			}
			else {
				st.silentBlocks = 0;
			}

			// Forward-only inter-bus sends (strictly j > b)
			for (int32_t j = b + 1; j < kNumSendBuses; j++) {
				if (st.forwardSend[j] > 1e-6f) {
					addToBus(j, busBuffers[b], frames, st.forwardSend[j]);
				}
			}

			// Respect Mute / Solo before mixing into Master
			const bool audible = (!st.muted) && (!anySolo || st.soloed);
			if (!audible) {
				continue;
			}
			const float vol = std::clamp(std::isfinite(st.returnVolume) ? st.returnVolume : 0.0f, 0.0f, 1.0f);
			const float pan = std::clamp(std::isfinite(st.returnPan) ? st.returnPan : 0.0f, -1.0f, 1.0f);
			const float gL = vol * std::min(1.0f, 1.0f - pan);
			const float gR = vol * std::min(1.0f, 1.0f + pan);

			for (int32_t i = 0; i < frames; i++) {
				const float mL = static_cast<float>(masterLR[i * 2]) * kInvQ31;
				const float mR = static_cast<float>(masterLR[i * 2 + 1]) * kInvQ31;
				const float bL = static_cast<float>(busBuffers[b][i * 2]) * kInvQ31 * gL;
				const float bR = static_cast<float>(busBuffers[b][i * 2 + 1]) * kInvQ31 * gR;
				masterLR[i * 2] = clampQ31(mL + bL);
				masterLR[i * 2 + 1] = clampQ31(mR + bR);
			}
		}
	}

	// Safe bus deletion: resets bus state and zeroes that bus's send on every clip, returning Undo snapshot
	BusSnapshot clearBus(int32_t busIdx, float (*clipSends)[kNumSendBuses], int32_t numClips) {
		BusSnapshot snap{};
		if (busIdx < 0 || busIdx >= kNumSendBuses) {
			return snap;
		}
		snap.busIndex = busIdx;
		snap.state = buses[busIdx];
		snap.numClips = std::min<int32_t>(numClips, static_cast<int32_t>(snap.priorClipSends.size()));

		if (clipSends && numClips > 0) {
			for (int32_t c = 0; c < numClips; c++) {
				if (c < snap.numClips) {
					snap.priorClipSends[c] = clipSends[c][busIdx];
				}
				clipSends[c][busIdx] = 0.0f;
			}
		}
		// Save & clear any incoming inter-bus sends targeting deleted bus
		for (int32_t i = 0; i < busIdx; i++) {
			snap.priorIncomingSends[i] = buses[i].forwardSend[busIdx];
			buses[i].forwardSend[busIdx] = 0.0f;
		}
		buses[busIdx] = BusState{};
		std::memset(busBuffers[busIdx], 0, sizeof(busBuffers[busIdx]));
		return snap;
	}

	// Lossless Undo/Redo restore from snapshot
	void restoreBus(const BusSnapshot& snap, float (*clipSends)[kNumSendBuses], int32_t numClips) {
		if (snap.busIndex < 0 || snap.busIndex >= kNumSendBuses) {
			return;
		}
		buses[snap.busIndex] = snap.state;
		for (int32_t i = 0; i < snap.busIndex; i++) {
			const float s = snap.priorIncomingSends[i];
			buses[i].forwardSend[snap.busIndex] = std::clamp(std::isfinite(s) ? s : 0.0f, 0.0f, 1.0f);
		}
		if (clipSends && numClips > 0) {
			const int32_t lim = std::min<int32_t>(numClips, snap.numClips);
			for (int32_t c = 0; c < lim; c++) {
				clipSends[c][snap.busIndex] = snap.priorClipSends[c];
			}
		}
	}

	// Query which clips/tracks are actively sending into busIdx (for Phase 2 Hold-FXn overlay)
	int32_t getActiveSources(int32_t busIdx, const float (*clipSends)[kNumSendBuses], int32_t numClips,
	                         ActiveSource* outSources, int32_t maxOut, float minThreshold = 0.005f) const {
		if (busIdx < 0 || busIdx >= kNumSendBuses || !clipSends || !outSources || maxOut <= 0) {
			return 0;
		}
		int32_t count = 0;
		for (int32_t c = 0; c < numClips && count < maxOut; c++) {
			const float amt = clipSends[c][busIdx];
			if (amt >= minThreshold) {
				outSources[count++] = ActiveSource{c, amt};
			}
		}
		return count;
	}
};

} // namespace deluge::dsp::sends
