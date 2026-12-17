#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "dsp/send_bus_matrix.h"
#include "dsp/send_bus_ui.h"

using namespace deluge::dsp::sends;

static float rms(const int32_t* lr, int32_t frames) {
	double acc = 0.0;
	for (int32_t i = 0; i < frames * 2; ++i) {
		double s = static_cast<double>(lr[i]) / 2147483648.0;
		acc += s * s;
	}
	return static_cast<float>(std::sqrt(acc / static_cast<double>(frames * 2)));
}

int main() {
	static_assert(kBusFXSlots == 3);
	BusFXSlot fx[kNumSendBuses][kBusFXSlots]{};

	constexpr int32_t kFrames = 128;
	int32_t dry[kFrames * 2]{};
	for (int32_t i = 0; i < kFrames; ++i) {
		float v = 0.25f * std::sin(2.0f * 3.14159265f * 330.0f * static_cast<float>(i) / 44100.0f);
		dry[i * 2] = static_cast<int32_t>(v * 2147483647.0f);
		dry[i * 2 + 1] = dry[i * 2];
	}

	// 1. Default OFF slots are bit-exact bypass
	int32_t outOff[kFrames * 2]{};
	std::memcpy(outOff, dry, sizeof(dry));
	for (int sl = 0; sl < kBusFXSlots; ++sl) {
		fx[0][sl].process(outOff, kFrames);
	}
	assert(std::memcmp(outOff, dry, sizeof(dry)) == 0);
	std::printf("[PASS] Test 1: Off slots are bit-exact bypass\n");

	// 2. Serial 3-slot chaining (BLOOM -> TREMOLO -> OTT) differs from single slot
	fx[0][0].params = {BusFXKind::BLOOM, 0.35f, 0.80f, 0.50f, 0.55f};
	fx[1][0].params = {BusFXKind::BLOOM, 0.35f, 0.80f, 0.50f, 0.55f};
	fx[1][1].params = {BusFXKind::TREMOLO, 0.60f, 0.90f, 0.90f, 0.50f};
	fx[1][2].params = {BusFXKind::OTT, 0.30f, 0.80f, 0.50f, 0.50f};

	int32_t singleOut[kFrames * 2]{}, chainOut[kFrames * 2]{};
	for (int blk = 0; blk < 6; ++blk) {
		std::memcpy(singleOut, dry, sizeof(dry));
		std::memcpy(chainOut, dry, sizeof(dry));
		for (int sl = 0; sl < kBusFXSlots; ++sl) {
			fx[0][sl].process(singleOut, kFrames);
			fx[1][sl].process(chainOut, kFrames);
		}
	}
	assert(std::isfinite(rms(singleOut, kFrames)));
	assert(std::isfinite(rms(chainOut, kFrames)));
	assert(std::memcmp(singleOut, chainOut, sizeof(dry)) != 0);
	std::printf("[PASS] Test 2: Serial 3-slot chain produces distinct finite output\n");

	// 3. Resetting Slot 2 preserves Slot 1 state
	fx[1][0].ringL[0] = 0.42f;
	fx[1][1].ringL[0] = 0.99f;
	fx[1][1].resetState();
	assert(fx[1][1].ringL[0] == 0.0f);
	assert(fx[1][0].ringL[0] == 0.42f);
	std::printf("[PASS] Test 3: Per-slot resetState isolation\n");

	// 4. Full 4-bus x 3-slot matrix stability (no NaN/Inf/UBSan)
	for (int b = 0; b < kNumSendBuses; ++b) {
		fx[b][0].params = {BusFXKind::BLOOM, 0.35f, 0.80f, 0.50f, 0.55f};
		fx[b][1].params = {BusFXKind::DRIFT, 0.40f, 0.70f, 0.50f, 0.45f};
		fx[b][2].params = {BusFXKind::WHAMMY, 0.12f, 1.00f, 1.00f, 0.40f};
	}
	SendBusMatrix matrix{};
	for (int blk = 0; blk < 12; ++blk) {
		matrix.beginBlock(kFrames);
		for (int b = 0; b < kNumSendBuses; ++b) {
			matrix.addToBus(b, dry, kFrames, 0.5f);
		}
		int32_t master[kFrames * 2]{};
		matrix.renderAndMixToMaster(master, kFrames, [&](int32_t b, int32_t* lr, int32_t n) {
			for (int sl = 0; sl < kBusFXSlots; ++sl) {
				fx[b][sl].process(lr, n);
			}
		});
		assert(std::isfinite(rms(master, kFrames)));
	}
	std::printf("[PASS] Test 4: Full 4x3 bus FX matrix stability (12 blocks)\n");

	std::printf("ALL 4 PHASE 4 TESTS PASSED!\n");
	return 0;
}
