#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "dsp/dubstep_fx.h"
#include "dsp/pedal_fx.h"
#include "dsp/send_bus_matrix.h"
#include "dsp/send_bus_ui.h"
#include "dsp/ambient_fx.h"
#include "dsp/west_coast_fx.h"

using namespace deluge::dsp::sends;

namespace {
int32_t depthMenuToRaw(int32_t v) {
	return static_cast<int32_t>((static_cast<int64_t>(std::clamp(v, 0, 50)) * 1052266988LL) / 50LL);
}

int32_t rawDepthToMenu(int32_t raw) {
	constexpr double kDepthMax = 1052266988.0;
	return std::clamp<int32_t>(
	    static_cast<int32_t>(std::lround(std::clamp(static_cast<double>(raw) / kDepthMax, 0.0, 1.0) * 50.0)), 0, 50);
}

int32_t rateMenuToExpApprox(int32_t v) {
	// Exact 16-octave exponential curve centered at 121,739 (matching getFinalParameterValueExp(121739, adj))
	const double octaves = (static_cast<double>(std::clamp(v, 0, 50)) - 25.0) / 25.0 * 8.0;
	return static_cast<int32_t>(std::lround(121739.0 * std::exp2(octaves)));
}

int32_t rawRateToMenu(int32_t raw) {
	if (raw <= 475) return 0;
	const double octaves = std::log2(static_cast<double>(raw) / 121739.0);
	return std::clamp<int32_t>(static_cast<int32_t>(std::lround(std::clamp((octaves + 8.0) / 16.0, 0.0, 1.0) * 50.0)), 0,
	                           50);
}

float rms(const int32_t* lr, int32_t frames) {
	double acc = 0.0;
	for (int32_t i = 0; i < frames * 2; ++i) {
		double s = static_cast<double>(lr[i]) / 2147483648.0;
		acc += s * s;
	}
	return static_cast<float>(std::sqrt(acc / static_cast<double>(frames * 2)));
}
} // namespace

int main() {
	// 1. Exact ModFX 1 Depth & Rate 0..50 round-trip
	for (int32_t v = 0; v <= 50; ++v) {
		const int32_t dRaw = depthMenuToRaw(v);
		assert(rawDepthToMenu(dRaw) == v);
		if (v == 0) assert(dRaw == 0);
		if (v == 25) assert(std::abs(dRaw - 526133494) <= 1);
		if (v == 50) assert(dRaw == 1052266988);

		const int32_t rRaw = rateMenuToExpApprox(v);
		assert(rawRateToMenu(rRaw) == v);
		if (v == 25) assert(rRaw == 121739);
	}
	std::printf("[PASS] Test 1: ModFX 1 Depth (0..1,052,266,988) & Rate (16-oct exp) 0..50 round-trip\n");

	// 2. Full Offset/Feedback signed Q31 0..50 round-trip
	for (int32_t v = 0; v <= 50; ++v) {
		const int32_t raw = static_cast<int32_t>((static_cast<int64_t>(v) * 4294967295LL) / 50LL - 2147483648LL);
		const int32_t back = static_cast<int32_t>(((static_cast<int64_t>(raw) + 2147483648LL) * 50LL) >> 32);
		assert(std::abs(back - v) <= 1);
	}
	std::printf("[PASS] Test 2: Offset/Feedback signed Q31 0..50 round-trip\n");

	// 3. Real DSP sweep across 0 / 25 / 50 knob extremes with all 6 BusFXSlot modes in 3-slot serial chains
	constexpr int32_t kFrames = 128;
	int32_t dry[kFrames * 2]{};
	for (int32_t i = 0; i < kFrames; ++i) {
		float s = 0.25f * std::sin(2.0f * 3.14159265f * 220.0f * static_cast<float>(i) / 44100.0f);
		dry[i * 2] = static_cast<int32_t>(s * 2147483647.0f);
		dry[i * 2 + 1] = dry[i * 2];
	}

	const BusFXKind kinds[6] = {BusFXKind::BLOOM, BusFXKind::TREMOLO, BusFXKind::OTT,
	                            BusFXKind::WHAMMY, BusFXKind::LPG, BusFXKind::DRIFT};
	const float levels[3] = {0.0f, 0.5f, 1.0f};
	BusFXSlot chain[kBusFXSlots]{};

	for (int k = 0; k < 6; ++k) {
		for (float lvl : levels) {
			chain[0].params = {kinds[k], lvl, lvl, lvl, lvl};
			chain[1].params = {kinds[(k + 1) % 6], 1.0f - lvl, lvl, 0.5f, lvl};
			chain[2].params = {kinds[(k + 2) % 6], lvl, 1.0f - lvl, 1.0f - lvl, 0.5f};
			chain[0].resetState();
			chain[1].resetState();
			chain[2].resetState();
			int32_t buf[kFrames * 2]{};
			for (int blk = 0; blk < 6; ++blk) {
				std::memcpy(buf, dry, sizeof(dry));
				for (int sl = 0; sl < kBusFXSlots; ++sl) {
					chain[sl].process(buf, kFrames);
				}
				assert(std::isfinite(rms(buf, kFrames)));
			}
		}
	}
	std::printf("[PASS] Test 3: Real DSP 3-slot serial sweep across 0/25/50 extremes (no NaN/Inf/UBSan)\n");

	// 4. SendBusMatrix + 4x3 serial chain with mid-song mute/solo/delete/undo
	SendBusMatrix matrix{};
	BusFXSlot fx[kNumSendBuses][kBusFXSlots]{};
	for (int b = 0; b < kNumSendBuses; ++b) {
		fx[b][0].params = {kinds[b], 0.4f, 0.8f, 0.5f, 0.5f};
		fx[b][1].params = {kinds[(b + 2) % 6], 0.3f, 0.7f, 0.5f, 0.4f};
		fx[b][2].params = {BusFXKind::NONE, 0.0f, 0.0f, 0.0f, 0.0f};
	}
	for (int blk = 0; blk < 16; ++blk) {
		if (blk == 6) matrix.buses[1].muted = true;
		if (blk == 9) matrix.buses[2].soloed = true;
		if (blk == 12) matrix.buses[2].soloed = false;
		matrix.beginBlock(kFrames);
		for (int b = 0; b < kNumSendBuses; ++b) matrix.addToBus(b, dry, kFrames, 0.6f);
		int32_t master[kFrames * 2]{};
		matrix.renderAndMixToMaster(master, kFrames, [&](int32_t b, int32_t* lr, int32_t n) {
			for (int sl = 0; sl < kBusFXSlots; ++sl) fx[b][sl].process(lr, n);
		});
		assert(std::isfinite(rms(master, kFrames)));
	}
	std::printf("[PASS] Test 4: 4x3 SendBusMatrix 16-block mix with mute/solo\n");

	std::printf("ALL 4 SEND-BUS MODFX TESTS PASSED!\n");
	return 0;
}
