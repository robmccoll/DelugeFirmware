#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>
#include "deluge/dsp/send_bus_ui.h"

using namespace deluge::dsp::sends;

static int32_t toQ31(float x) {
	return static_cast<int32_t>(std::clamp(x, -0.9999f, 0.9999f) * 2147483647.0f);
}

static void makeTone(int32_t* buf, int frames, float hz, float amp, int& off) {
	for (int i = 0; i < frames; i++) {
		float v = amp * std::sin(2.0f * 3.14159265f * hz * (off + i) / 44100.0f);
		buf[i * 2] = toQ31(v);
		buf[i * 2 + 1] = toQ31(v);
	}
	off += frames;
}

// Test 1: All 4 real ModFX DSP engines running simultaneously inside FX1..FX4
static void testLiveFourBusDSP() {
	SendBusMatrix matrix{};
	BusFXSlot slots[kNumSendBuses]{};
	slots[0].params = {BusFXKind::BLOOM, 0.4f, 0.85f, 0.5f, 0.55f};
	slots[1].params = {BusFXKind::TREMOLO, 0.45f, 0.9f, 0.9f, 0.5f}; // Harmonic Tremolo
	slots[2].params = {BusFXKind::OTT, 0.3f, 0.8f, 0.5f, 0.5f};
	slots[3].params = {BusFXKind::WHAMMY, 0.1f, 1.0f, 1.0f, 0.4f};   // +1 oct

	int32_t src[kMaxBlockFrames * 2]{}, master[kMaxBlockFrames * 2]{};
	int off = 0;
	for (int blk = 0; blk < 24; blk++) {
		std::fill(master, master + kMaxBlockFrames * 2, 0);
		makeTone(src, kMaxBlockFrames, 220.0f, 0.3f, off);
		matrix.beginBlock(kMaxBlockFrames);
		for (int b = 0; b < kNumSendBuses; b++) matrix.addToBus(b, src, kMaxBlockFrames, 0.7f);
		matrix.renderAndMixToMaster(master, kMaxBlockFrames, [&](int32_t b, int32_t* lr, int32_t n) {
			slots[b].process(lr, n);
		});
		for (int i = 0; i < kMaxBlockFrames * 2; i++) assert(std::abs(master[i]) <= 2147483647);
	}
	for (int b = 0; b < kNumSendBuses; b++) {
		assert(matrix.buses[b].activeProcessCalls == 24);
		assert(matrix.buses[b].meterPeak > 0.01f);
	}
	std::printf("TEST 1 LIVE 4-BUS DSP OK: peaks=[%.3f, %.3f, %.3f, %.3f]\n",
	            matrix.buses[0].meterPeak, matrix.buses[1].meterPeak,
	            matrix.buses[2].meterPeak, matrix.buses[3].meterPeak);
}

// Test 2: Song View live meter bar & mute/solo RGB state rendering
static void testSongViewMeterRendering() {
	BusState idle{};
	idle.sleeping = true;
	idle.meterPeak = 0.9f;
	RowRender rIdle = renderBusRow(idle, 0);
	assert(rIdle.litColumns == 0);

	BusState hot{};
	hot.sleeping = false;
	hot.meterPeak = 0.75f;
	RowRender rHot = renderBusRow(hot, 0);
	assert(rHot.litColumns == 12);

	hot.muted = true;
	RowRender rMuted = renderBusRow(hot, 0);
	assert(rMuted.statusCol.r > rMuted.statusCol.g * 3); // red mute LED
	assert(rMuted.col.g < rHot.col.g);                   // dimmed bus colour

	hot.muted = false;
	hot.soloed = true;
	RowRender rSolo = renderBusRow(hot, 1);
	assert(rSolo.statusCol.r == 255 && rSolo.statusCol.g == 255 && rSolo.statusCol.b == 255);
	std::printf("TEST 2 SONG VIEW METERS OK: idle=%d hot=%d mutedColG=%d\n",
	            rIdle.litColumns, rHot.litColumns, rMuted.col.g);
}

// Test 3: Hold-FXn Inspect Sources overlay + tap-to-toggle level memory
static void testInspectOverlayAndToggle() {
	float clipSends[4][kNumSendBuses] = {
	    {0.73f, 0.0f, 0.0f, 0.0f},
	    {0.0f, 0.50f, 0.0f, 0.0f},
	    {1.0f, 0.0f, 0.0f, 0.0f},
	    {0.25f, 0.0f, 0.0f, 0.0f},
	};
	InspectOverlayState ov{};
	assert(!ov.isActive());
	ov.beginInspect(0);
	assert(ov.isActive());
	assert(ov.sourceRowBrightness(0, clipSends, 4) == 186);
	assert(ov.sourceRowBrightness(1, clipSends, 4) == 0);
	assert(ov.sourceRowBrightness(2, clipSends, 4) == 255);

	// Tap active clip 0 -> mutes to 0, remembers 0.73
	float afterOff = ov.toggleSourceSend(0, clipSends, 4);
	assert(afterOff == 0.0f && clipSends[0][0] == 0.0f);
	// Tap again -> restores 0.73 exactly!
	float afterOn = ov.toggleSourceSend(0, clipSends, 4);
	assert(std::abs(afterOn - 0.73f) < 1e-5f);
	// Tap previously empty clip 1 -> defaults cleanly to 0.75
	float defOn = ov.toggleSourceSend(1, clipSends, 4);
	assert(std::abs(defOn - 0.75f) < 1e-5f);
	ov.endInspect();
	assert(!ov.isActive());
	std::printf("TEST 3 INSPECT OVERLAY+TOGGLE OK\n");
}

// Test 4: Horizontal encoder nudge clamps & wakes sleeping bus
static void testEncoderNudgeWakesBus() {
	SendBusMatrix m{};
	assert(m.buses[2].sleeping);
	float clipSends[2][kNumSendBuses] = {{0.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.95f, 0.0f}};
	InspectOverlayState ov{};
	ov.beginInspect(2);
	float v = ov.nudgeSourceSend(0, 4, clipSends, 2, &m, 0.05f);
	assert(std::abs(v - 0.20f) < 1e-5f);
	assert(!m.buses[2].sleeping); // Woke immediately!
	// Clamp upper & lower bounds
	assert(ov.nudgeSourceSend(1, 5, clipSends, 2, &m, 0.05f) == 1.0f);
	assert(ov.nudgeSourceSend(0, -10, clipSends, 2, &m, 0.05f) == 0.0f);
	std::printf("TEST 4 ENCODER NUDGE+WAKE OK\n");
}

// Test 5: XML round-trip serialization + malformed input rejection
static void testXmlRoundTrip() {
	BusState src{};
	src.returnVolume = 0.82f;
	src.returnPan = -0.35f;
	src.muted = true;
	src.soloed = false;
	BusFXParams fx{BusFXKind::WHAMMY, 0.12f, 0.95f, 0.67f, 0.41f};
	char buf[256];
	int len = serializeBusXml(buf, sizeof(buf), 3, src, fx);
	assert(len > 20);

	int32_t idx = -1;
	BusState dst{};
	BusFXParams dfx{};
	assert(deserializeBusXml(buf, idx, dst, dfx));
	assert(idx == 3 && dfx.kind == BusFXKind::WHAMMY);
	assert(std::abs(dst.returnVolume - 0.82f) < 1e-3f);
	assert(std::abs(dst.returnPan - (-0.35f)) < 1e-3f);
	assert(dst.muted && !dst.soloed);
	assert(std::abs(dfx.offset - 0.67f) < 1e-3f);

	// Reject bad XML / out-of-range bus index
	assert(!deserializeBusXml("<sendBus index=\"9\" fx=\"bloom\" />", idx, dst, dfx));
	assert(!deserializeBusXml(nullptr, idx, dst, dfx));
	std::printf("TEST 5 XML ROUND-TRIP OK: %s\n", buf);
}

// Test 6: Full 64-block realistic song simulation (clip switches, forward chain, delete+undo mid-song)
static void testFullSongSimulation() {
	SendBusMatrix m{};
	BusFXSlot slots[kNumSendBuses]{};
	slots[0].params = {BusFXKind::BLOOM, 0.35f, 0.8f, 0.5f, 0.5f};
	slots[1].params = {BusFXKind::TREMOLO, 0.5f, 0.85f, 0.85f, 0.4f};
	slots[2].params = {BusFXKind::OTT, 0.2f, 0.7f, 0.5f, 0.5f};
	slots[3].params = {BusFXKind::LPG, 0.3f, 0.9f, 0.6f, 0.5f};
	assert(m.setInterBusSend(0, 1, 0.45f)); // FX1 BLOOM -> FX2 TREMOLO

	float clipSends[3][kNumSendBuses] = {
	    {0.9f, 0.0f, 0.3f, 0.0f}, // Synth clip
	    {0.2f, 0.6f, 0.8f, 0.4f}, // Drum kit clip
	    {0.0f, 0.0f, 0.0f, 0.0f}, // Dry breakdown clip
	};
	int32_t synth[kMaxBlockFrames * 2]{}, drums[kMaxBlockFrames * 2]{}, master[kMaxBlockFrames * 2]{};
	int offS = 0, offD = 0;
	BusSnapshot snap{};

	for (int blk = 0; blk < 64; blk++) {
		std::fill(master, master + kMaxBlockFrames * 2, 0);
		makeTone(synth, kMaxBlockFrames, 330.0f, 0.3f, offS);
		makeTone(drums, kMaxBlockFrames, 110.0f, 0.35f, offD);
		m.beginBlock(kMaxBlockFrames);

		if (blk == 20) snap = m.clearBus(1, clipSends, 3); // Delete FX2 mid-song!
		if (blk == 32) m.restoreBus(snap, clipSends, 3);   // Undo delete mid-song!

		const int activeSynth = (blk < 40) ? 0 : 2;
		m.addSourceAllBuses(synth, kMaxBlockFrames, clipSends[activeSynth]);
		m.addSourceAllBuses(drums, kMaxBlockFrames, clipSends[1]);
		m.renderAndMixToMaster(master, kMaxBlockFrames, [&](int32_t b, int32_t* lr, int32_t n) {
			slots[b].process(lr, n);
		});
		for (int i = 0; i < kMaxBlockFrames * 2; i++) assert(std::abs(master[i]) <= 2147483647);
	}
	assert(std::abs(clipSends[1][1] - 0.6f) < 1e-5f); // Undo restored drum send to FX2!
	std::printf("TEST 6 FULL 64-BLOCK SONG SIM OK\n");
}

int main() {
	testLiveFourBusDSP();
	testSongViewMeterRendering();
	testInspectOverlayAndToggle();
	testEncoderNudgeWakesBus();
	testXmlRoundTrip();
	testFullSongSimulation();
	std::printf("ALL 6 PHASE-2 SEND BUS TESTS PASSED\n");
	return 0;
}
