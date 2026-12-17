/*
 * Paged Single-Owner Tape Stop ModFX for Deluge custom firmware:
 *   - Shared 16 x 16 KB (4,096 stereo int16_t frames/block) paged ring buffer (~1.49 s total)
 *   - Zero bytes of SDRAM allocated while idle; zero allocation inside audio callback
 *   - Off-thread async allocation/free via cooperative task callbacks + queued trigger start
 *   - Single-owner handoff: triggering a second instance takes possession gracefully
 *   - 4-point Hermite cubic interpolation for smooth low-speed/zero-speed deceleration & spin-up
 */
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace deluge::dsp::tapestop {

constexpr float kSR = 44100.0f;
constexpr float kInvQ31 = 1.0f / 2147483648.0f;
constexpr float kQ31Scale = 2147483647.0f;
constexpr float kQ15Scale = 32767.0f;
constexpr float kInvQ15 = 1.0f / 32768.0f;

constexpr int32_t kNumPages = 16;
constexpr int32_t kPageShift = 12;                     // 4096 stereo frames per page
constexpr int32_t kFramesPerPage = 1 << kPageShift;    // 4096
constexpr int32_t kPageMask = kFramesPerPage - 1;      // 0x0FFF
constexpr int32_t kPageBytes = kFramesPerPage * 2 * static_cast<int32_t>(sizeof(int16_t)); // 16384 B

inline float clampF(float x, float lo = -0.999f, float hi = 0.999f) {
	if (!std::isfinite(x)) return 0.0f;
	return std::clamp(x, lo, hi);
}

enum class Mode : uint8_t {
	IDLE = 0,
	ALLOCATING,
	STOPPING,
	HELD,
	SPINUP,
};

struct SharedPool {
	std::array<int16_t*, kNumPages> pages{};
	std::atomic<int32_t> numAllocated{0};
	std::atomic<bool> allocPending{false};
	std::atomic<bool> freePending{false};
	std::atomic<bool> ready{false};
	std::atomic<void*> owner{nullptr};
	std::atomic<void*> pendingOwner{nullptr};

	int32_t capacityFrames() const {
		return numAllocated.load(std::memory_order_acquire) * kFramesPerPage;
	}

	template <typename AllocFn>
	int32_t allocatePages(AllocFn&& allocFn) {
		if (ready.load(std::memory_order_acquire)) {
			allocPending.store(false, std::memory_order_release);
			return numAllocated.load(std::memory_order_acquire);
		}
		int32_t got = 0;
		for (int32_t p = 0; p < kNumPages; p++) {
			if (pages[p]) {
				got++;
				continue;
			}
			auto* ptr = static_cast<int16_t*>(allocFn(static_cast<std::size_t>(kPageBytes)));
			if (!ptr) {
				break; // Graceful degradation with fewer pages
			}
			std::memset(ptr, 0, static_cast<std::size_t>(kPageBytes));
			pages[p] = ptr;
			got++;
		}
		numAllocated.store(got, std::memory_order_release);
		ready.store(got > 0, std::memory_order_release);
		allocPending.store(false, std::memory_order_release);
		return got;
	}

	template <typename FreeFn>
	void freeAllPages(FreeFn&& freeFn) {
		ready.store(false, std::memory_order_release);
		numAllocated.store(0, std::memory_order_release);
		for (int32_t p = 0; p < kNumPages; p++) {
			if (pages[p]) {
				freeFn(pages[p]);
				pages[p] = nullptr;
			}
		}
		owner.store(nullptr, std::memory_order_release);
		pendingOwner.store(nullptr, std::memory_order_release);
		freePending.store(false, std::memory_order_release);
	}

	inline void writeFrame(int32_t idx, float l, float r) {
		const int32_t cap = capacityFrames();
		if (cap <= 0) return;
		int32_t pos = idx % cap;
		if (pos < 0) pos += cap;
		const int32_t page = pos >> kPageShift;
		const int32_t off = (pos & kPageMask) * 2;
		int16_t* ptr = pages[page];
		if (!ptr) return;
		ptr[off] = static_cast<int16_t>(clampF(l) * kQ15Scale);
		ptr[off + 1] = static_cast<int16_t>(clampF(r) * kQ15Scale);
	}

	inline void readFrame(int32_t idx, int32_t cap, float& outL, float& outR) const {
		if (cap <= 0) {
			outL = 0.0f;
			outR = 0.0f;
			return;
		}
		int32_t pos = idx % cap;
		if (pos < 0) pos += cap;
		const int32_t page = pos >> kPageShift;
		const int32_t off = (pos & kPageMask) * 2;
		const int16_t* ptr = pages[page];
		if (!ptr) {
			outL = 0.0f;
			outR = 0.0f;
			return;
		}
		outL = static_cast<float>(ptr[off]) * kInvQ15;
		outR = static_cast<float>(ptr[off + 1]) * kInvQ15;
	}

	inline void readHermite(double posD, int32_t cap, float& outL, float& outR) const {
		if (cap <= 0) {
			outL = 0.0f;
			outR = 0.0f;
			return;
		}
		double p = std::fmod(posD, static_cast<double>(cap));
		if (p < 0.0) p += static_cast<double>(cap);
		const int32_t i1 = static_cast<int32_t>(p);
		const float t = static_cast<float>(p - static_cast<double>(i1));

		float y0L, y0R, y1L, y1R, y2L, y2R, y3L, y3R;
		readFrame(i1 - 1, cap, y0L, y0R);
		readFrame(i1, cap, y1L, y1R);
		readFrame(i1 + 1, cap, y2L, y2R);
		readFrame(i1 + 2, cap, y3L, y3R);

		auto hermite = [](float y0, float y1, float y2, float y3, float x) -> float {
			const float c0 = y1;
			const float c1 = 0.5f * (y2 - y0);
			const float c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
			const float c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
			return ((c3 * x + c2) * x + c1) * x + c0;
		};
		outL = hermite(y0L, y1L, y2L, y3L, t);
		outR = hermite(y0R, y1R, y2R, y3R, t);
	}
};

struct TapeStopState {
	Mode mode{Mode::IDLE};
	bool prevTrigger{false};
	bool stopQueued{false};
	int32_t writePos{0};
	double readPos{0.0};
	float speed{1.0f};
	float progress{0.0f};       // 0.0 -> 1.0 along stop/spinup curve
	float holdGain{1.0f};       // smooth fade to 0 at HELD
	float dryBlend{1.0f};       // crossfade back to live dry on spinup end / steal
	int32_t maxCaptured{0};
	bool wasStolen{false};
};

// offsetNorm: Inertia curve (0.0=linear brake, 0.5=exponential heavy reel, 1.0=S-curve motor coast)
// depthNorm:  Trigger gate (>= 0.5 = STOP / HOLD, < 0.5 = RESTART / SPINUP)
// fbkNorm:    Restart/Spin-up mode (0.0=snap back to live, 0.5=matched spinup, 1.0=slow motor restart)
// rateNorm:   Stop duration (0.0=0.15s tight brake, 1.0=1.45s slow reel down)
template <typename RequestAllocFn, typename RequestFreeFn>
inline void processTapeStop(int32_t* interleavedLR, int32_t numFrames, TapeStopState& st, SharedPool& pool,
                            void* ownerToken, float offsetNorm, float depthNorm, float fbkNorm, float rateNorm,
                            RequestAllocFn&& requestAlloc, RequestFreeFn&& requestFree) {
	if (!interleavedLR || numFrames <= 0) return;

	const float curve = clampF(offsetNorm, 0.0f, 1.0f);
	const bool trigger = (clampF(depthNorm, 0.0f, 1.0f) >= 0.5f);
	const float restartMode = clampF(fbkNorm, 0.0f, 1.0f);
	const float durSec = 0.15f + clampF(rateNorm, 0.0f, 1.0f) * 1.30f;
	const float stopStep = 1.0f / (durSec * kSR);

	// Spin-up duration: very short (snap) when restartMode < 0.15, otherwise 0.12s..1.45s
	const float spinUpSec = (restartMode < 0.15f) ? 0.015f : (0.12f + restartMode * 1.33f);
	const float spinUpStep = 1.0f / (spinUpSec * kSR);

	auto evalDecelSpeed = [&](float p) -> float {
		const float u = std::clamp(p, 0.0f, 1.0f);
		if (curve < 0.33f) {
			return 1.0f - u; // Linear brake
		}
		if (curve < 0.67f) {
			return (1.0f - u) * (1.0f - u); // Heavy reel exponential
		}
		// Smooth S-curve coast
		const float s = u * u * (3.0f - 2.0f * u);
		return 1.0f - s;
	};

	auto claimPool = [&]() {
		pool.owner.store(ownerToken, std::memory_order_release);
		pool.pendingOwner.store(nullptr, std::memory_order_release);
		st.writePos = 0;
		st.readPos = 0.0;
		st.speed = 1.0f;
		st.progress = 0.0f;
		st.holdGain = 1.0f;
		st.dryBlend = 0.0f;
		st.maxCaptured = 0;
		st.stopQueued = false;
		st.wasStolen = false;
		st.mode = Mode::STOPPING;
	};

	// Check if another instance stole ownership
	if ((st.mode == Mode::STOPPING || st.mode == Mode::HELD || st.mode == Mode::SPINUP)
	    && pool.owner.load(std::memory_order_acquire) != ownerToken) {
		st.mode = Mode::IDLE;
		st.wasStolen = true;
		st.dryBlend = 0.0f;
	}

	// Rising edge trigger
	if (trigger && !st.prevTrigger) {
		st.stopQueued = true;
		if (pool.ready.load(std::memory_order_acquire)) {
			claimPool();
		}
		else {
			pool.pendingOwner.store(ownerToken, std::memory_order_release);
			st.mode = Mode::ALLOCATING;
			bool expected = false;
			if (pool.allocPending.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
				requestAlloc();
			}
		}
	}
	// Falling edge release
	else if (!trigger && st.prevTrigger) {
		st.stopQueued = false;
		if (st.mode == Mode::ALLOCATING) {
			st.mode = Mode::IDLE;
			if (pool.pendingOwner.load(std::memory_order_acquire) == ownerToken) {
				pool.pendingOwner.store(nullptr, std::memory_order_release);
			}
			// If allocation already completed by the time we released, free it off-thread
			if (pool.ready.load(std::memory_order_acquire) && pool.owner.load(std::memory_order_acquire) == nullptr) {
				bool expected = false;
				if (pool.freePending.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
					requestFree();
				}
			}
		}
		else if (st.mode == Mode::STOPPING || st.mode == Mode::HELD) {
			st.mode = Mode::SPINUP;
			st.progress = 0.0f;
			st.dryBlend = 0.0f;
		}
	}
	st.prevTrigger = trigger;

	// Complete queued start once background allocation finishes
	if (st.mode == Mode::ALLOCATING && pool.ready.load(std::memory_order_acquire)) {
		if (st.stopQueued && trigger && pool.pendingOwner.load(std::memory_order_acquire) == ownerToken) {
			claimPool();
		}
		else {
			st.mode = Mode::IDLE;
			if (pool.owner.load(std::memory_order_acquire) == nullptr) {
				bool expected = false;
				if (pool.freePending.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
					requestFree();
				}
			}
		}
	}

	const int32_t cap = pool.capacityFrames();

	for (int32_t i = 0; i < numFrames; i++) {
		const float dryL = static_cast<float>(interleavedLR[i * 2]) * kInvQ31;
		const float dryR = static_cast<float>(interleavedLR[i * 2 + 1]) * kInvQ31;

		if (st.mode == Mode::IDLE || st.mode == Mode::ALLOCATING || cap <= 0) {
			if (st.wasStolen && st.dryBlend < 1.0f) {
				// Gentle 64-sample fade back to dry after ownership steal
				st.dryBlend = std::min(1.0f, st.dryBlend + (1.0f / 64.0f));
				interleavedLR[i * 2] = static_cast<int32_t>(clampF(dryL * st.dryBlend) * kQ31Scale);
				interleavedLR[i * 2 + 1] = static_cast<int32_t>(clampF(dryR * st.dryBlend) * kQ31Scale);
				if (st.dryBlend >= 1.0f) st.wasStolen = false;
			}
			continue;
		}

		// Record live audio continuously while STOPPING or SPINUP so write head stays ahead
		if (st.mode == Mode::STOPPING && st.maxCaptured < cap) {
			pool.writeFrame(st.writePos, dryL, dryR);
			st.writePos++;
			st.maxCaptured++;
		}

		float wetL = 0.0f, wetR = 0.0f;

		if (st.mode == Mode::STOPPING) {
			pool.readHermite(st.readPos, cap, wetL, wetR);
			st.progress = std::min(1.0f, st.progress + stopStep);
			st.speed = evalDecelSpeed(st.progress);
			st.readPos += static_cast<double>(st.speed);
			if (st.readPos >= static_cast<double>(std::max<int32_t>(1, st.maxCaptured - 2))) {
				st.readPos = static_cast<double>(std::max<int32_t>(0, st.maxCaptured - 2));
			}
			// Fade slightly right at the end of deceleration to avoid DC thump
			if (st.progress > 0.90f) {
				const float f = (1.0f - st.progress) * 10.0f;
				st.holdGain = std::clamp(f, 0.0f, 1.0f);
			}
			wetL *= st.holdGain;
			wetR *= st.holdGain;
			if (st.progress >= 1.0f) {
				st.mode = Mode::HELD;
				st.speed = 0.0f;
				st.holdGain = 0.0f;
			}
			interleavedLR[i * 2] = static_cast<int32_t>(clampF(wetL) * kQ31Scale);
			interleavedLR[i * 2 + 1] = static_cast<int32_t>(clampF(wetR) * kQ31Scale);
		}
		else if (st.mode == Mode::HELD) {
			st.holdGain *= 0.992f;
			interleavedLR[i * 2] = static_cast<int32_t>(clampF(dryL * st.holdGain) * kQ31Scale);
			interleavedLR[i * 2 + 1] = static_cast<int32_t>(clampF(dryR * st.holdGain) * kQ31Scale);
		}
		else if (st.mode == Mode::SPINUP) {
			st.progress = std::min(1.0f, st.progress + spinUpStep);
			st.speed = (restartMode < 0.15f) ? 1.0f : (st.progress * st.progress);
			// Crossfade from recorded spinup (if enough captured) to live dry audio
			const float dryMix = (restartMode < 0.15f) ? st.progress : std::clamp((st.progress - 0.55f) / 0.45f, 0.0f, 1.0f);
			if (st.maxCaptured > 16) {
				pool.readHermite(st.readPos, cap, wetL, wetR);
				st.readPos += static_cast<double>(st.speed);
				if (st.readPos >= static_cast<double>(st.maxCaptured - 2)) {
					st.readPos = static_cast<double>(std::max<int32_t>(0, st.maxCaptured - 2));
				}
			}
			else {
				wetL = dryL * st.speed;
				wetR = dryR * st.speed;
			}
			const float outL = wetL * (1.0f - dryMix) + dryL * dryMix;
			const float outR = wetR * (1.0f - dryMix) + dryR * dryMix;
			interleavedLR[i * 2] = static_cast<int32_t>(clampF(outL) * kQ31Scale);
			interleavedLR[i * 2 + 1] = static_cast<int32_t>(clampF(outR) * kQ31Scale);

			if (st.progress >= 1.0f) {
				st.mode = Mode::IDLE;
				st.speed = 1.0f;
				st.dryBlend = 1.0f;
				if (pool.owner.load(std::memory_order_acquire) == ownerToken) {
					pool.owner.store(nullptr, std::memory_order_release);
					bool expected = false;
					if (pool.freePending.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
						requestFree();
					}
				}
			}
		}
	}
}

} // namespace deluge::dsp::tapestop
