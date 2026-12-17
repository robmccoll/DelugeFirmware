#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <vector>

#include "deluge/dsp/tape_stop_fx.h"

using namespace deluge::dsp::tapestop;

static double calcRms(const std::vector<int32_t>& buf, int startFrame = 0, int endFrame = -1) {
	int totalFrames = static_cast<int>(buf.size() / 2);
	if (endFrame < 0) endFrame = totalFrames;
	double sum = 0.0;
	int count = 0;
	for (int i = startFrame; i < endFrame; i++) {
		double l = static_cast<double>(buf[i * 2]) * kInvQ31;
		double r = static_cast<double>(buf[i * 2 + 1]) * kInvQ31;
		sum += l * l + r * r;
		count += 2;
	}
	return count > 0 ? std::sqrt(sum / count) : 0.0;
}

static std::vector<int32_t> makeSine(int frames, float freqHz, float amp = 0.5f) {
	std::vector<int32_t> buf(frames * 2);
	for (int i = 0; i < frames; i++) {
		int32_t s = static_cast<int32_t>(std::sin(6.2831853f * freqHz * i / kSR) * amp * kQ31Scale);
		buf[i * 2] = s;
		buf[i * 2 + 1] = s;
	}
	return buf;
}

static void testLifecycle() {
	SharedPool pool{};
	TapeStopState st{};
	bool allocRequested = false, freeRequested = false;
	auto reqAlloc = [&]() { allocRequested = true; };
	auto reqFree = [&]() { freeRequested = true; };

	// 1. Idle passthrough with zero allocation
	auto idle = makeSine(256, 440.0f);
	auto idleOrig = idle;
	processTapeStop(idle.data(), 256, st, pool, &st, 0.5f, 0.0f, 0.5f, 0.2f, reqAlloc, reqFree);
	assert(st.mode == Mode::IDLE);
	assert(pool.numAllocated.load() == 0);
	assert(idle == idleOrig);

	// 2. Trigger enters ALLOCATING and keeps playing dry until async alloc completes
	auto b1 = makeSine(128, 440.0f);
	auto b1Orig = b1;
	processTapeStop(b1.data(), 128, st, pool, &st, 0.5f, 1.0f, 0.5f, 0.05f, reqAlloc, reqFree);
	assert(st.mode == Mode::ALLOCATING);
	assert(allocRequested);
	assert(b1 == b1Orig);

	// Background task completes allocation
	int32_t got = pool.allocatePages([](std::size_t n) { return std::malloc(n); });
	assert(got == kNumPages);
	allocRequested = false;

	// Next blocks transition STOPPING -> HELD
	int heldFrames = 0;
	for (int blk = 0; blk < 120; blk++) {
		auto b = makeSine(128, 440.0f);
		processTapeStop(b.data(), 128, st, pool, &st, 0.5f, 1.0f, 0.5f, 0.05f, reqAlloc, reqFree);
		if (st.mode == Mode::HELD) heldFrames += 128;
	}
	assert(st.mode == Mode::HELD && heldFrames > 0);
	auto heldCheck = makeSine(1024, 440.0f);
	processTapeStop(heldCheck.data(), 1024, st, pool, &st, 0.5f, 1.0f, 0.5f, 0.05f, reqAlloc, reqFree);
	assert(calcRms(heldCheck, 512) < 0.02);

	// 3. Release transitions SPINUP -> IDLE and schedules async free
	for (int blk = 0; blk < 220; blk++) {
		auto b = makeSine(128, 440.0f);
		processTapeStop(b.data(), 128, st, pool, &st, 0.5f, 0.0f, 0.3f, 0.05f, reqAlloc, reqFree);
	}
	assert(st.mode == Mode::IDLE);
	assert(freeRequested);
	pool.freeAllPages([](void* p) { std::free(p); });
	assert(pool.numAllocated.load() == 0);
	std::printf("LIFECYCLE OK: alloc=%d -> HELD(%d) -> SPINUP -> IDLE -> freed=0\n", got, heldFrames);
}

static void testCancelBeforeAlloc() {
	SharedPool pool{};
	TapeStopState st{};
	bool freeReq = false;
	auto b = makeSine(128, 330.0f);
	processTapeStop(b.data(), 128, st, pool, &st, 0.5f, 1.0f, 0.5f, 0.3f, []() {}, [&]() { freeReq = true; });
	assert(st.mode == Mode::ALLOCATING);
	processTapeStop(b.data(), 128, st, pool, &st, 0.5f, 0.0f, 0.5f, 0.3f, []() {}, [&]() { freeReq = true; });
	assert(st.mode == Mode::IDLE);
	pool.allocatePages([](std::size_t n) { return std::malloc(n); });
	processTapeStop(b.data(), 128, st, pool, &st, 0.5f, 0.0f, 0.5f, 0.3f, []() {}, [&]() { freeReq = true; });
	pool.freeAllPages([](void* p) { std::free(p); });
	assert(pool.numAllocated.load() == 0);
	(void)freeReq;
	std::printf("CANCEL OK: release-before-alloc cleanly cancelled and freed\n");
}

static void testPartialAllocAndSteal() {
	SharedPool pool{};
	TapeStopState stA{}, stB{};
	int allocCount = 0;
	auto partialAlloc = [&](std::size_t n) -> void* {
		if (allocCount >= 3) return nullptr;
		allocCount++;
		return std::malloc(n);
	};

	auto b = makeSine(256, 220.0f);
	processTapeStop(b.data(), 256, stA, pool, &stA, 0.0f, 1.0f, 0.5f, 0.2f, []() {}, []() {});
	int32_t got = pool.allocatePages(partialAlloc);
	assert(got == 3);
	processTapeStop(b.data(), 256, stA, pool, &stA, 0.0f, 1.0f, 0.5f, 0.2f, []() {}, []() {});
	assert(stA.mode == Mode::STOPPING);

	// Instance B steals ownership immediately using already-allocated 3 pages
	processTapeStop(b.data(), 256, stB, pool, &stB, 1.0f, 1.0f, 0.5f, 0.2f, []() {}, []() {});
	assert(stB.mode == Mode::STOPPING);
	assert(pool.owner.load() == &stB);

	// Instance A sees steal and gracefully returns to IDLE
	processTapeStop(b.data(), 256, stA, pool, &stA, 0.0f, 1.0f, 0.5f, 0.2f, []() {}, []() {});
	assert(stA.mode == Mode::IDLE);

	pool.freeAllPages([](void* p) { std::free(p); });
	assert(pool.numAllocated.load() == 0);
	std::printf("PARTIAL+STEAL OK: got=%d/16 pages, B stole cleanly from A\n", got);
}

static void testFuzz() {
	SharedPool pool{};
	TapeStopState st{};
	uint32_t rng = 0x57095709u;
	auto nextR = [&]() {
		rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
		return rng;
	};
	const float specials[] = {
	    0.0f, 0.5f, 1.0f, -1.0f, 2.0f,
	    std::numeric_limits<float>::quiet_NaN(),
	    std::numeric_limits<float>::infinity(),
	    -std::numeric_limits<float>::infinity(),
	};
	auto doAlloc = [&]() { pool.allocatePages([](std::size_t n) { return std::malloc(n); }); };
	auto doFree = [&]() {
		if (pool.owner.load() == nullptr) pool.freeAllPages([](void* p) { std::free(p); });
	};
	for (int iter = 0; iter < 200; iter++) {
		int frames = 1 + (nextR() % 256);
		std::vector<int32_t> buf(frames * 2);
		for (int i = 0; i < frames * 2; i++) {
			uint32_t r = nextR();
			if ((r & 31u) == 0u) buf[i] = std::numeric_limits<int32_t>::min();
			else if ((r & 31u) == 1u) buf[i] = std::numeric_limits<int32_t>::max();
			else buf[i] = static_cast<int32_t>(r);
		}
		auto p = [&](int k) { return (iter < 8) ? specials[(iter + k) % 8] : (static_cast<float>(nextR() & 0xFFFFu) / 65535.0f); };
		processTapeStop(buf.data(), frames, st, pool, &st, p(0), p(1), p(2), p(3), doAlloc, doFree);
	}
	processTapeStop(nullptr, 0, st, pool, &st, 0.5f, 0.0f, 0.5f, 0.5f, doAlloc, doFree);
	pool.freeAllPages([](void* p) { std::free(p); });
	std::printf("FUZZ OK: 200 extreme iterations + null guard passed\n");
}

int main() {
	testLifecycle();
	testCancelBeforeAlloc();
	testPartialAllocAndSteal();
	testFuzz();
	std::printf("ALL TAPE STOP TESTS PASSED\n");
	return 0;
}
