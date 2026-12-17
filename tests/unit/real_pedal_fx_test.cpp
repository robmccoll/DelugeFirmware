#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>
#include "deluge/dsp/pedal_fx.h"

static void runTremoloTest() {
	constexpr int N = 44100;
	std::vector<int32_t> buf(N * 2);
	const int32_t amp = static_cast<int32_t>(0.5f * 2147483647.0f);
	for (int i = 0; i < N; i++) {
		buf[i * 2] = amp;
		buf[i * 2 + 1] = amp;
	}
	deluge::dsp::pedal::TremoloState st{};
	// Optical tremolo at full depth should modulate amplitude cleanly
	deluge::dsp::pedal::processTremolo(buf.data(), N, st, 0.1f, 1.0f, 0.2f, 0.5f);
	int32_t minV = amp, maxV = 0;
	for (int i = N / 4; i < N; i++) {
		minV = std::min(minV, buf[i * 2]);
		maxV = std::max(maxV, buf[i * 2]);
	}
	assert(maxV > minV * 3);

	// Harmonic tremolo with sine wave input should stay finite and bounded
	for (int i = 0; i < N; i++) {
		float v = 0.4f * std::sin(2.0f * 3.14159265f * 220.0f * i / 44100.0f);
		buf[i * 2] = static_cast<int32_t>(v * 2147483647.0f);
		buf[i * 2 + 1] = buf[i * 2];
	}
	deluge::dsp::pedal::processTremolo(buf.data(), N, st, 0.9f, 0.9f, 0.5f, 0.4f);
	for (int i = 0; i < N * 2; i++) assert(std::abs(buf[i]) < 2147483647);
	std::printf("TREMOLO OK: opticalMin=%d opticalMax=%d\n", minV, maxV);
}

static void runFreezeTest() {
	deluge::dsp::tapestop::SharedPool pool{};
	pool.allocatePages([](std::size_t b) { return std::malloc(b); });
	deluge::dsp::pedal::FreezeState st{};
	std::vector<float> ringL(512, 0.0f), ringR(512, 0.0f);
	constexpr int N = 22050;
	std::vector<int32_t> buf(N * 2, 0);
	for (int i = 0; i < N; i++) {
		float v = 0.4f * std::sin(2.0f * 3.14159265f * 440.0f * i / 44100.0f);
		buf[i * 2] = static_cast<int32_t>(v * 2147483647.0f);
		buf[i * 2 + 1] = buf[i * 2];
	}
	int allocCalls = 0, freeCalls = 0;
	auto onAlloc = []() {};
	auto onFree = []() {};
	(void)allocCalls; (void)freeCalls;
	// Latch ON & capture
	deluge::dsp::pedal::processFreeze(buf.data(), N, st, pool, &st, ringL.data(), ringR.data(), 512, 0.9f, 0.9f, 0.7f,
	                                  0.2f, onAlloc, onFree);
	assert(st.frozen);
	// Feed pure silence: frozen pad MUST keep sounding!
	std::vector<int32_t> sil(10000 * 2, 0);
	deluge::dsp::pedal::processFreeze(sil.data(), 10000, st, pool, &st, ringL.data(), ringR.data(), 512, 0.9f, 0.9f,
	                                  0.7f, 0.2f, onAlloc, onFree);
	int64_t energy = 0;
	for (int i = 2000; i < 10000; i++) energy += std::abs(sil[i * 2]);
	assert(energy > 100000000LL);
	// Release latch
	deluge::dsp::pedal::processFreeze(sil.data(), 100, st, pool, &st, ringL.data(), ringR.data(), 512, 0.0f, 0.9f, 0.7f,
	                                  0.2f, onAlloc, onFree);
	assert(!st.frozen);
	pool.freeAllPages([](void* p) { std::free(p); });
	std::printf("FREEZE OK: sustainedEnergy=%lld\n", static_cast<long long>(energy));
}

static void runWhammyTest() {
	constexpr int N = 22050;
	std::vector<float> ringL(512, 0.0f), ringR(512, 0.0f);
	std::vector<int32_t> buf(N * 2);
	for (int i = 0; i < N; i++) {
		float v = 0.4f * std::sin(2.0f * 3.14159265f * 440.0f * i / 44100.0f);
		buf[i * 2] = static_cast<int32_t>(v * 2147483647.0f);
		buf[i * 2 + 1] = buf[i * 2];
	}
	deluge::dsp::pedal::WhammyState st{};
	// Classic +1 oct mode (fbk=0.40), pedal full toe (offset=1.0)
	deluge::dsp::pedal::processWhammy(buf.data(), N, ringL.data(), ringR.data(), 512, st, 1.0f, 1.0f, 0.4f, 0.05f);
	// Count zero crossings in second half -> should be near ~880 Hz
	int zc = 0;
	for (int i = N / 2; i < N - 1; i++) {
		if (buf[i * 2] <= 0 && buf[(i + 1) * 2] > 0) zc++;
	}
	const float estHz = zc * (44100.0f / (N / 2));
	assert(estHz > 760.0f && estHz < 1000.0f);
	// NaN/Inf fuzz check
	deluge::dsp::pedal::processWhammy(buf.data(), 256, ringL.data(), ringR.data(), 512, st, NAN, INFINITY, -1.0f, 2.0f);
	std::printf("WHAMMY OK: +1oct estHz=%.1f\n", estHz);
}

int main() {
	runTremoloTest();
	runFreezeTest();
	runWhammyTest();
	std::printf("ALL PEDAL FX TESTS PASSED\n");
	return 0;
}
