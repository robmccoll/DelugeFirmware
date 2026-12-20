// Host unit + fuzz test for all 5 Electronic / Studio-inspired ModFX engines.
// Includes the exact unmodified production header: src/deluge/dsp/electronic_fx.h
#include "deluge/dsp/electronic_fx.h"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <random>
#include <vector>

using namespace deluge::dsp::electronic;

static std::vector<int32_t> makeSineStereo(int frames, float freqHz, float amp) {
	std::vector<int32_t> b(frames * 2);
	for (int i = 0; i < frames; i++) {
		int32_t q = static_cast<int32_t>(amp * std::sin(kTwoPi * freqHz * i / kSR) * kQ31Scale);
		b[i * 2] = b[i * 2 + 1] = q;
	}
	return b;
}

static float rmsL(const std::vector<int32_t>& b) {
	double s = 0.0;
	int n = static_cast<int>(b.size() / 2);
	for (int i = 0; i < n; i++) {
		double v = static_cast<double>(b[i * 2]) * kInvQ31;
		s += v * v;
	}
	return static_cast<float>(std::sqrt(s / n));
}

static float lrDiffRms(const std::vector<int32_t>& b) {
	double s = 0.0;
	int n = static_cast<int>(b.size() / 2);
	for (int i = 0; i < n; i++) {
		double d = (static_cast<double>(b[i * 2]) - static_cast<double>(b[i * 2 + 1])) * kInvQ31;
		s += d * d;
	}
	return static_cast<float>(std::sqrt(s / n));
}

static void testVocoder() {
	// L/R Split: silent modulator (L=0, R=carrier) stays silent; loud mod+car produces vocal band output
	std::vector<int32_t> silentMod(1024 * 2, 0), active(1024 * 2, 0);
	for (int i = 0; i < 1024; i++) {
		int32_t car = static_cast<int32_t>(0.6f * std::sin(kTwoPi * 220.0f * i / kSR) * kQ31Scale);
		int32_t mod = static_cast<int32_t>(0.6f * std::sin(kTwoPi * 920.0f * i / kSR) * kQ31Scale);
		silentMod[i * 2] = 0;
		silentMod[i * 2 + 1] = car;
		active[i * 2] = mod;
		active[i * 2 + 1] = car;
	}
	VocoderState stS, stA, stR;
	processVocoder(silentMod.data(), 1024, stS, 0.1f, 1.0f, 0.5f, 0.5f);
	processVocoder(active.data(), 1024, stA, 0.1f, 1.0f, 0.7f, 0.5f);
	float sRms = rmsL(silentMod);
	float aRms = rmsL(active);
	assert(sRms < 1e-4f && aRms > 0.005f);

	auto robot = makeSineStereo(1024, 330.0f, 0.6f);
	processVocoder(robot.data(), 1024, stR, 0.85f, 1.0f, 0.75f, 0.35f);
	assert(rmsL(robot) > 0.005f && lrDiffRms(robot) > 0.001f);
	std::printf("PASS VOCODER silentMod=%.6f active=%.4f robot=%.4f lr=%.4f\n", sRms, aRms, rmsL(robot), lrDiffRms(robot));
}

static void testPitchShift() {
	constexpr int kRing = 4096;
	std::vector<float> rL(kRing, 0.0f), rR(kRing, 0.0f);
	PitchShiftState st;
	auto buf = makeSineStereo(2048, 440.0f, 0.55f);
	processPitchShift(buf.data(), 2048, rL.data(), rR.data(), kRing, st, 0.90f, 1.0f, 0.45f, 0.5f);
	float outR = rmsL(buf);
	float lr = lrDiffRms(buf);
	assert(outR > 0.1f && lr > 0.05f);
	std::printf("PASS PITCH_SHIFT outRms=%.4f lrDiff=%.4f\n", outR, lr);
}

static void testEnsemble() {
	constexpr int kRing = 4096;
	std::vector<float> rL(kRing, 0.0f), rR(kRing, 0.0f);
	EnsembleState st;
	auto buf = makeSineStereo(2048, 330.0f, 0.5f);
	processEnsemble(buf.data(), 2048, rL.data(), rR.data(), kRing, st, 0.85f, 0.8f, 0.4f, 0.5f);
	float outR = rmsL(buf);
	float lr = lrDiffRms(buf);
	assert(outR > 0.1f && lr > 0.02f);
	std::printf("PASS ENSEMBLE outRms=%.4f lrDiff=%.4f\n", outR, lr);
}

static void testGlueEQ() {
	auto darkHi = makeSineStereo(2048, 8000.0f, 0.4f);
	auto brightHi = darkHi;
	GlueEQState stD, stB, stP;
	processGlueEQ(darkHi.data(), 2048, stD, 0.0f, 0.0f, 0.0f, 0.5f);
	processGlueEQ(brightHi.data(), 2048, stB, 1.0f, 0.0f, 0.0f, 0.5f);
	assert(rmsL(brightHi) > rmsL(darkHi) * 1.4f);

	auto pumpBuf = makeSineStereo(4096, 220.0f, 0.5f);
	processGlueEQ(pumpBuf.data(), 4096, stP, 0.5f, 1.0f, 0.2f, 0.5f);
	double head = 0.0, tail = 0.0;
	for (int i = 0; i < 400; i++) head += std::abs(static_cast<double>(pumpBuf[i * 2]) * kInvQ31);
	for (int i = 3000; i < 3400; i++) tail += std::abs(static_cast<double>(pumpBuf[i * 2]) * kInvQ31);
	assert(head < tail * 0.7);
	std::printf("PASS GLUE_EQ darkHi=%.4f brightHi=%.4f pumpHead=%.1f tail=%.1f\n", rmsL(darkHi), rmsL(brightHi), head, tail);
}

static void testGlitch() {
	constexpr int kRing = 4096;
	std::vector<float> rL(kRing, 0.0f), rR(kRing, 0.0f);
	GlitchState st;
	// Capture active audio
	auto capture = makeSineStereo(2048, 440.0f, 0.6f);
	processGlitch(capture.data(), 2048, rL.data(), rR.data(), kRing, st, 0.35f, 0.0f, 1.0f, 0.8f);
	assert(!st.frozen);
	// Freeze & repeat reverse slice even with silent input
	std::vector<int32_t> silent(1024 * 2, 0);
	processGlitch(silent.data(), 1024, rL.data(), rR.data(), kRing, st, 0.35f, 0.9f, 1.0f, 0.8f);
	assert(st.frozen && rmsL(silent) > 0.2f);
	// Release freeze -> de-click fade-out completes within ~176 samples, then silence passes through
	std::vector<int32_t> rel(512 * 2, 0);
	processGlitch(rel.data(), 512, rL.data(), rR.data(), kRing, st, 0.35f, 0.0f, 1.0f, 0.8f);
	std::vector<int32_t> relTail(rel.begin() + 176 * 2, rel.end());
	assert(!st.frozen && st.env == 0.0f && rmsL(relTail) < 1e-6f);
	std::printf("PASS GLITCH_STUT frozenRms=%.4f releasedTailRms=%.6f\n", rmsL(silent), rmsL(relTail));
}

static void testExtremeFuzz() {
	std::mt19937 rng(0xB07C0DE);
	std::uniform_real_distribution<float> fDist(-5.0f, 5.0f);
	std::uniform_int_distribution<int32_t> sDist(std::numeric_limits<int32_t>::min(),
	                                             std::numeric_limits<int32_t>::max());
	constexpr int kRing = 2048;
	std::vector<float> rL(kRing, 0.0f), rR(kRing, 0.0f);
	const int sizes[] = {1, 7, 32, 128};
	for (int iter = 0; iter < 200; iter++) {
		int n = sizes[iter % 4];
		std::vector<int32_t> buf(n * 2);
		for (auto& v : buf) v = sDist(rng);
		float off = (iter % 11 == 0) ? std::numeric_limits<float>::quiet_NaN() : fDist(rng);
		float dep = (iter % 13 == 0) ? std::numeric_limits<float>::infinity() : fDist(rng);
		float fbk = fDist(rng);
		float rate = fDist(rng);
		VocoderState vs; PitchShiftState ps; EnsembleState es; GlueEQState gs; GlitchState ls;
		auto b1 = buf, b2 = buf, b3 = buf, b4 = buf, b5 = buf;
		processVocoder(b1.data(), n, vs, off, dep, fbk, rate);
		processPitchShift(b2.data(), n, rL.data(), rR.data(), kRing, ps, off, dep, fbk, rate);
		processEnsemble(b3.data(), n, rL.data(), rR.data(), kRing, es, off, dep, fbk, rate);
		processGlueEQ(b4.data(), n, gs, off, dep, fbk, rate);
		processGlitch(b5.data(), n, rL.data(), rR.data(), kRing, ls, off, dep, fbk, rate);
	}
	std::printf("PASS extreme fuzz 200x5 iterations\n");
}

int main() {
	testVocoder();
	testPitchShift();
	testEnsemble();
	testGlueEQ();
	testGlitch();
	testExtremeFuzz();
	std::printf("ALL ELECTRONIC FX TESTS PASSED\n");
	return 0;
}
