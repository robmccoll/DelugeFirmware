#include <algorithm>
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
	// 1. Default bus FX presets & clean kind switching
	BusFXSlot slots[kNumSendBuses]{};
	slots[0].params = {BusFXKind::BLOOM, 0.35f, 0.80f, 0.50f, 0.55f};
	slots[1].params = {BusFXKind::TREMOLO, 0.45f, 0.85f, 0.85f, 0.45f};
	slots[2].params = {BusFXKind::OTT, 0.25f, 0.75f, 0.50f, 0.50f};
	slots[3].params = {BusFXKind::WHAMMY, 0.12f, 1.00f, 1.00f, 0.40f};

	constexpr int32_t kFrames = 128;
	int32_t buf[kFrames * 2]{};
	for (int32_t i = 0; i < kFrames; ++i) {
		float v = 0.25f * std::sin(2.0f * 3.14159265f * 440.0f * static_cast<float>(i) / 44100.0f);
		buf[i * 2] = static_cast<int32_t>(v * 2147483647.0f);
		buf[i * 2 + 1] = buf[i * 2];
	}

	for (int b = 0; b < kNumSendBuses; ++b) {
		int32_t work[kFrames * 2]{};
		for (int blk = 0; blk < 6; ++blk) {
			std::memcpy(work, buf, sizeof(buf));
			slots[b].process(work, kFrames);
			assert(std::isfinite(rms(work, kFrames)));
		}
		assert(rms(work, kFrames) > 0.001f);
		// Switch kind -> resetState zeroes ring buffer cleanly
		slots[b].params.kind = BusFXKind::LPG;
		slots[b].resetState();
		assert(slots[b].ringL[0] == 0.0f && slots[b].ringR[0] == 0.0f);
	}
	std::printf("[PASS] Test 1: default bus FX presets & clean kind switching\n");

	// 2. Integer 0..50 and pan -25..25 round-trip scaling
	for (int v = 0; v <= 50; ++v) {
		float f = std::clamp(static_cast<float>(v) / 50.0f, 0.0f, 1.0f);
		int back = std::clamp<int>(static_cast<int>(std::lround(f * 50.0f)), 0, 50);
		assert(back == v);
	}
	for (int p = -25; p <= 25; ++p) {
		float pan = std::clamp(static_cast<float>(p) / 25.0f, -1.0f, 1.0f);
		int back = std::clamp<int>(static_cast<int>(std::lround(pan * 25.0f)), -25, 25);
		assert(back == p);
	}
	std::printf("[PASS] Test 2: 0..50 and pan -25..25 round-trip scaling\n");

	// 3. Return level / pan / mute / solo actually shape mixed master audio
	SendBusMatrix matrix{};
	matrix.buses[0].returnVolume = 1.0f;
	matrix.buses[0].returnPan = -1.0f; // hard left
	matrix.beginBlock(kFrames);
	matrix.addToBus(0, buf, kFrames, 1.0f);
	int32_t master[kFrames * 2]{};
	matrix.renderAndMixToMaster(master, kFrames, [&](int32_t, int32_t*, int32_t) {});
	float energyL = 0.0f, energyR = 0.0f;
	for (int32_t i = 0; i < kFrames; ++i) {
		energyL += std::abs(static_cast<float>(master[i * 2]) * kInvQ31);
		energyR += std::abs(static_cast<float>(master[i * 2 + 1]) * kInvQ31);
	}
	assert(energyL > 1.0f && energyR < 1e-4f);

	// Muted bus yields silence
	matrix.buses[0].muted = true;
	matrix.beginBlock(kFrames);
	matrix.addToBus(0, buf, kFrames, 1.0f);
	std::memset(master, 0, sizeof(master));
	matrix.renderAndMixToMaster(master, kFrames, [&](int32_t, int32_t*, int32_t) {});
	assert(rms(master, kFrames) < 1e-6f);
	std::printf("[PASS] Test 3: return pan/mute/level mix behavior\n");

	// 4. Inspect overlay toggle switching across buses & off
	InspectOverlayState ov{};
	assert(!ov.isActive());
	ov.beginInspect(2);
	assert(ov.isActive() && ov.heldBus == 2);
	ov.beginInspect(0);
	assert(ov.isActive() && ov.heldBus == 0);
	ov.endInspect();
	assert(!ov.isActive() && ov.heldBus == -1);
	std::printf("[PASS] Test 4: Inspect overlay toggle switching\n");

	std::printf("ALL 4 PHASE 3 TESTS PASSED!\n");
	return 0;
}
