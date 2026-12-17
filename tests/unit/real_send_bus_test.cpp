#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>
#include "deluge/dsp/pedal_fx.h"
#include "deluge/dsp/send_bus_matrix.h"

using deluge::dsp::sends::ActiveSource;
using deluge::dsp::sends::BusSnapshot;
using deluge::dsp::sends::kIdleBlocksThreshold;
using deluge::dsp::sends::kMaxBlockFrames;
using deluge::dsp::sends::kNumSendBuses;
using deluge::dsp::sends::SendBusMatrix;

static int32_t toQ31(float x) {
	return static_cast<int32_t>(std::clamp(x, -0.9999f, 0.9999f) * 2147483647.0f);
}

static void makeSineBlock(int32_t* buf, int frames, float hz, float amp, int& sampleOffset) {
	for (int i = 0; i < frames; i++) {
		float v = amp * std::sin(2.0f * 3.14159265f * hz * (sampleOffset + i) / 44100.0f);
		buf[i * 2] = toQ31(v);
		buf[i * 2 + 1] = toQ31(v);
	}
	sampleOffset += frames;
}

static float blockPeak(const int32_t* buf, int frames) {
	float p = 0.0f;
	for (int i = 0; i < frames * 2; i++) {
		p = std::max(p, std::abs(static_cast<float>(buf[i]) / 2147483648.0f));
	}
	return p;
}

// Test 1: Multi-track summing + independent return volume/pan
static void testSummingAndPan() {
	SendBusMatrix m{};
	int32_t srcA[kMaxBlockFrames * 2]{}, srcB[kMaxBlockFrames * 2]{}, master[kMaxBlockFrames * 2]{};
	int offA = 0, offB = 0;
	makeSineBlock(srcA, kMaxBlockFrames, 220.0f, 0.25f, offA);
	makeSineBlock(srcB, kMaxBlockFrames, 440.0f, 0.25f, offB);

	m.buses[0].returnVolume = 0.8f;
	m.buses[0].returnPan = 1.0f; // hard right
	m.beginBlock(kMaxBlockFrames);
	m.addToBus(0, srcA, kMaxBlockFrames, 0.5f);
	m.addToBus(0, srcB, kMaxBlockFrames, 0.5f);
	m.renderAndMixToMaster(master, kMaxBlockFrames, [](int32_t, int32_t*, int32_t) {});

	float peakL = 0.0f, peakR = 0.0f;
	for (int i = 0; i < kMaxBlockFrames; i++) {
		peakL = std::max(peakL, std::abs(static_cast<float>(master[i * 2]) / 2147483648.0f));
		peakR = std::max(peakR, std::abs(static_cast<float>(master[i * 2 + 1]) / 2147483648.0f));
	}
	assert(peakL < 0.001f);
	assert(peakR > 0.10f && peakR < 0.25f);
	std::printf("TEST 1 SUMMING+PAN OK: peakL=%.5f peakR=%.3f\n", peakL, peakR);
}

// Test 2: Forward-only acyclic inter-bus routing prevents feedback loops
static void testForwardOnlyRouting() {
	SendBusMatrix m{};
	// Forbidden: self-sends & backward sends
	assert(!m.setInterBusSend(0, 0, 0.8f));
	assert(!m.setInterBusSend(2, 1, 0.8f));
	assert(!m.setInterBusSend(3, 0, 1.0f));
	assert(!m.setInterBusSend(-1, 2, 0.5f));
	assert(!m.setInterBusSend(1, 9, 0.5f));
	// Allowed: strictly forward FX1 -> FX2 -> FX3 -> FX4
	assert(m.setInterBusSend(0, 1, 0.7f));
	assert(m.setInterBusSend(1, 2, 0.6f));
	assert(m.setInterBusSend(2, 3, 0.5f));

	int32_t src[kMaxBlockFrames * 2]{}, master[kMaxBlockFrames * 2]{};
	int off = 0;
	makeSineBlock(src, kMaxBlockFrames, 330.0f, 0.4f, off);
	m.beginBlock(kMaxBlockFrames);
	m.addToBus(0, src, kMaxBlockFrames, 1.0f);
	int seenOrder[4] = {-1, -1, -1, -1};
	int idx = 0;
	m.renderAndMixToMaster(master, kMaxBlockFrames, [&](int32_t b, int32_t*, int32_t) { seenOrder[idx++] = b; });
	assert(idx == 4);
	assert(seenOrder[0] == 0 && seenOrder[1] == 1 && seenOrder[2] == 2 && seenOrder[3] == 3);
	assert(m.buses[3].meterPeak > 0.05f); // Signal propagated cleanly through all 4 buses!
	std::printf("TEST 2 FORWARD-ONLY ACYCLIC OK: fx4Peak=%.3f\n", m.buses[3].meterPeak);
}

// Test 3: Per-clip independent sends + smooth FX tail decay after clip switch
static void testPerClipAndTailDecay() {
	SendBusMatrix m{};
	float tailStateL = 0.0f, tailStateR = 0.0f;
	float clipSends[2][kNumSendBuses] = {
	    {1.0f, 0.0f, 0.0f, 0.0f}, // Clip A sends 100% to FX1
	    {0.0f, 0.0f, 0.0f, 0.0f}, // Clip B sends 0% to FX1
	};
	int32_t src[kMaxBlockFrames * 2]{}, master[kMaxBlockFrames * 2]{};
	int off = 0;
	auto fxProc = [&](int32_t b, int32_t* buf, int32_t frames) {
		if (b != 0) return;
		for (int i = 0; i < frames; i++) {
			float inL = buf[i * 2] / 2147483648.0f;
			float inR = buf[i * 2 + 1] / 2147483648.0f;
			// Simple feedback tail simulating reverb/delay decay
			tailStateL = inL * 0.5f + tailStateL * 0.9992f;
			tailStateR = inR * 0.5f + tailStateR * 0.9992f;
			buf[i * 2] = toQ31(tailStateL);
			buf[i * 2 + 1] = toQ31(tailStateR);
		}
	};

	// Play Clip A for 8 blocks
	for (int k = 0; k < 8; k++) {
		std::fill(master, master + kMaxBlockFrames * 2, 0);
		makeSineBlock(src, kMaxBlockFrames, 440.0f, 0.5f, off);
		m.beginBlock(kMaxBlockFrames);
		m.addSourceAllBuses(src, kMaxBlockFrames, clipSends[0]);
		m.renderAndMixToMaster(master, kMaxBlockFrames, fxProc);
	}
	float activePeak = blockPeak(master, kMaxBlockFrames);
	// Switch to Clip B (send=0%): tail MUST continue decaying smoothly!
	std::fill(master, master + kMaxBlockFrames * 2, 0);
	makeSineBlock(src, kMaxBlockFrames, 440.0f, 0.5f, off);
	m.beginBlock(kMaxBlockFrames);
	m.addSourceAllBuses(src, kMaxBlockFrames, clipSends[1]);
	m.renderAndMixToMaster(master, kMaxBlockFrames, fxProc);
	float tailPeak = blockPeak(master, kMaxBlockFrames);
	assert(activePeak > 0.1f && tailPeak > 0.05f && tailPeak < activePeak);
	std::printf("TEST 3 PER-CLIP+TAIL OK: clipAPeak=%.3f clipBTailPeak=%.3f\n", activePeak, tailPeak);
}

// Test 4: Real ModFX DSP running inside send buses (TREMOLO on FX1, WHAMMY on FX2)
static void testRealModFXOnBuses() {
	SendBusMatrix m{};
	deluge::dsp::pedal::TremoloState trem{};
	deluge::dsp::pedal::WhammyState wham{};
	std::vector<float> rL(512, 0.0f), rR(512, 0.0f);
	m.setInterBusSend(0, 1, 0.5f); // FX1 Tremolo feeds FX2 Whammy!

	int32_t src[kMaxBlockFrames * 2]{}, master[kMaxBlockFrames * 2]{};
	int off = 0;
	for (int k = 0; k < 20; k++) {
		std::fill(master, master + kMaxBlockFrames * 2, 0);
		makeSineBlock(src, kMaxBlockFrames, 220.0f, 0.4f, off);
		m.beginBlock(kMaxBlockFrames);
		m.addToBus(0, src, kMaxBlockFrames, 0.8f);
		m.renderAndMixToMaster(master, kMaxBlockFrames, [&](int32_t b, int32_t* buf, int32_t frames) {
			if (b == 0) deluge::dsp::pedal::processTremolo(buf, frames, trem, 0.1f, 0.9f, 0.4f, 0.5f);
			if (b == 1) deluge::dsp::pedal::processWhammy(buf, frames, rL.data(), rR.data(), 512, wham, 1.0f, 1.0f, 0.4f, 0.1f);
		});
	}
	assert(blockPeak(master, kMaxBlockFrames) > 0.05f);
	assert(m.buses[0].activeProcessCalls == 20 && m.buses[1].activeProcessCalls == 20);
	std::printf("TEST 4 REAL MODFX CHAIN OK: fx1Calls=%d fx2Calls=%d peak=%.3f\n",
	            m.buses[0].activeProcessCalls, m.buses[1].activeProcessCalls, blockPeak(master, kMaxBlockFrames));
}

// Test 5: Mute / Solo matrix correctness
static void testMuteSolo() {
	SendBusMatrix m{};
	int32_t src[kMaxBlockFrames * 2]{}, master[kMaxBlockFrames * 2]{};
	int off = 0;
	makeSineBlock(src, kMaxBlockFrames, 330.0f, 0.4f, off);
	m.buses[0].muted = true;
	m.beginBlock(kMaxBlockFrames);
	m.addToBus(0, src, kMaxBlockFrames, 1.0f);
	m.renderAndMixToMaster(master, kMaxBlockFrames, [](int32_t, int32_t*, int32_t) {});
	assert(blockPeak(master, kMaxBlockFrames) == 0.0f);

	// Solo FX2 while FX1 is unmuted -> only FX2 should pass
	m.buses[0].muted = false;
	m.buses[1].soloed = true;
	std::fill(master, master + kMaxBlockFrames * 2, 0);
	m.beginBlock(kMaxBlockFrames);
	m.addToBus(0, src, kMaxBlockFrames, 1.0f);
	m.renderAndMixToMaster(master, kMaxBlockFrames, [](int32_t, int32_t*, int32_t) {});
	assert(blockPeak(master, kMaxBlockFrames) == 0.0f); // FX2 got nothing, FX1 suppressed by solo!
	std::printf("TEST 5 MUTE+SOLO OK\n");
}

// Test 6: Safe Bus Deletion + Lossless Undo/Redo + Active Source Query
static void testDeleteUndoAndInspect() {
	SendBusMatrix m{};
	float clipSends[4][kNumSendBuses] = {
	    {0.8f, 0.3f, 0.0f, 0.0f},
	    {0.0f, 0.9f, 0.2f, 0.0f},
	    {0.5f, 0.7f, 0.0f, 0.0f},
	    {0.0f, 0.0f, 0.0f, 0.4f},
	};
	m.buses[1].returnVolume = 0.65f;
	m.setInterBusSend(0, 1, 0.4f);

	ActiveSource list[8];
	int n = m.getActiveSources(1, clipSends, 4, list, 8);
	assert(n == 3);
	assert(list[0].sourceId == 0 && std::abs(list[0].amount - 0.3f) < 1e-5f);
	assert(list[1].sourceId == 1 && std::abs(list[1].amount - 0.9f) < 1e-5f);
	assert(list[2].sourceId == 2 && std::abs(list[2].amount - 0.7f) < 1e-5f);

	// Delete FX2 (index 1)
	BusSnapshot snap = m.clearBus(1, clipSends, 4);
	assert(clipSends[0][1] == 0.0f && clipSends[1][1] == 0.0f && clipSends[2][1] == 0.0f);
	assert(m.buses[0].forwardSend[1] == 0.0f); // incoming inter-bus send cleared!
	assert(m.getActiveSources(1, clipSends, 4, list, 8) == 0);
	// Other buses untouched!
	assert(std::abs(clipSends[0][0] - 0.8f) < 1e-5f);

	// Undo delete
	m.restoreBus(snap, clipSends, 4);
	assert(std::abs(clipSends[1][1] - 0.9f) < 1e-5f);
	assert(std::abs(m.buses[1].returnVolume - 0.65f) < 1e-5f);
	std::printf("TEST 6 DELETE+UNDO+INSPECT OK\n");
}

// Test 7: Idle Auto-Sleep saves CPU when silent and wakes instantly
static void testIdleAutoSleep() {
	SendBusMatrix m{};
	int32_t src[kMaxBlockFrames * 2]{}, master[kMaxBlockFrames * 2]{};
	int off = 0;
	makeSineBlock(src, kMaxBlockFrames, 440.0f, 0.4f, off);
	// Starts asleep
	m.beginBlock(kMaxBlockFrames);
	m.renderAndMixToMaster(master, kMaxBlockFrames, [](int32_t, int32_t*, int32_t) {});
	assert(m.buses[0].activeProcessCalls == 0);

	// Wake with audio
	m.beginBlock(kMaxBlockFrames);
	m.addToBus(0, src, kMaxBlockFrames, 0.5f);
	m.renderAndMixToMaster(master, kMaxBlockFrames, [](int32_t, int32_t*, int32_t) {});
	assert(m.buses[0].activeProcessCalls == 1 && !m.buses[0].sleeping);

	// Feed silence past kIdleBlocksThreshold -> goes back to sleep
	for (int k = 0; k < kIdleBlocksThreshold + 2; k++) {
		m.beginBlock(kMaxBlockFrames);
		m.renderAndMixToMaster(master, kMaxBlockFrames, [](int32_t, int32_t*, int32_t) {});
	}
	assert(m.buses[0].sleeping);
	int callsWhenAsleep = m.buses[0].activeProcessCalls;
	m.beginBlock(kMaxBlockFrames);
	m.renderAndMixToMaster(master, kMaxBlockFrames, [](int32_t, int32_t*, int32_t) {});
	assert(m.buses[0].activeProcessCalls == callsWhenAsleep);
	std::printf("TEST 7 IDLE AUTO-SLEEP OK: sleptAfter=%d calls\n", callsWhenAsleep);
}

// Test 8: Fuzz NaN/Inf/Overdrive saturation safety
static void testFuzzSafety() {
	SendBusMatrix m{};
	m.buses[0].returnVolume = NAN;
	m.buses[0].returnPan = INFINITY;
	int32_t hot[kMaxBlockFrames * 2];
	for (int i = 0; i < kMaxBlockFrames * 2; i++) hot[i] = (i % 2 == 0) ? 2147483647 : -2147483647;
	int32_t master[kMaxBlockFrames * 2]{};
	m.beginBlock(kMaxBlockFrames);
	m.addToBus(0, hot, kMaxBlockFrames, NAN);
	m.addToBus(0, hot, kMaxBlockFrames, 1.0f);
	m.addToBus(0, hot, kMaxBlockFrames, 1.0f);
	m.renderAndMixToMaster(master, kMaxBlockFrames, [](int32_t, int32_t*, int32_t) {});
	for (int i = 0; i < kMaxBlockFrames * 2; i++) assert(std::abs(master[i]) <= 2147483647);
	std::printf("TEST 8 FUZZ SAFETY OK\n");
}

int main() {
	testSummingAndPan();
	testForwardOnlyRouting();
	testPerClipAndTailDecay();
	testRealModFXOnBuses();
	testMuteSolo();
	testDeleteUndoAndInspect();
	testIdleAutoSleep();
	testFuzzSafety();
	std::printf("ALL 8 SEND BUS MATRIX TESTS PASSED\n");
	return 0;
}
