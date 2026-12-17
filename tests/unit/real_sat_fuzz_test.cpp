// Host unit + fuzz test for ModFXType::SAT_FUZZ (all 5 topologies).
// Includes the exact unmodified production header: src/deluge/dsp/saturation_fuzz.h
#include "deluge/dsp/saturation_fuzz.h"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <random>
#include <vector>

using deluge::dsp::satfuzz::kInvQ31;
using deluge::dsp::satfuzz::kQ31Scale;
using deluge::dsp::satfuzz::Mode;
using deluge::dsp::satfuzz::modeFromOffset;
using deluge::dsp::satfuzz::processStereo;
using deluge::dsp::satfuzz::SatFuzzState;

static std::vector<int32_t> makeSineStereo(int frames, float freqHz, float amp, float sr = 44100.0f) {
	std::vector<int32_t> b(frames * 2);
	for (int i = 0; i < frames; i++) {
		int32_t q = static_cast<int32_t>(amp * std::sin(2.0f * 3.14159265f * freqHz * i / sr) * kQ31Scale);
		b[i * 2] = q;
		b[i * 2 + 1] = q;
	}
	return b;
}

static float rmsMono(const std::vector<int32_t>& stereo) {
	double s = 0.0;
	int frames = static_cast<int>(stereo.size() / 2);
	for (int i = 0; i < frames; i++) {
		double v = static_cast<double>(stereo[i * 2]) * kInvQ31;
		s += v * v;
	}
	return static_cast<float>(std::sqrt(s / frames));
}

static void testModeMapping() {
	assert(modeFromOffset(0.00f) == Mode::OCTAFUZZ);
	assert(modeFromOffset(0.25f) == Mode::SLEW_DRIVE);
	assert(modeFromOffset(0.50f) == Mode::XOVER_DRIVE);
	assert(modeFromOffset(0.70f) == Mode::DEADZONE);
	assert(modeFromOffset(0.95f) == Mode::TUBE_SAG);
	std::printf("PASS mode mapping (5/5)\n");
}

static void testOctaFuzz() {
	auto quiet = makeSineStereo(512, 220.0f, 0.02f);
	auto loud = makeSineStereo(512, 220.0f, 0.70f);
	SatFuzzState stQ, stL;
	processStereo(quiet.data(), 512, stQ, 0.05f, 0.9f, 0.95f, 1.0f);
	processStereo(loud.data(), 512, stL, 0.05f, 0.9f, 0.95f, 1.0f);
	float qR = rmsMono(quiet);
	float lR = rmsMono(loud);
	assert(lR > 0.2f && qR < lR * 0.25f);
	std::printf("PASS OCTAFUZZ quietRms=%.4f loudRms=%.4f\n", qR, lR);
}

static void testSlewDrive() {
	std::vector<int32_t> fast(512 * 2), slow(512 * 2);
	for (int i = 0; i < 512; i++) {
		int32_t q = ((i / 32) % 2 == 0) ? static_cast<int32_t>(0.7f * kQ31Scale) : static_cast<int32_t>(-0.7f * kQ31Scale);
		fast[i * 2] = fast[i * 2 + 1] = q;
		slow[i * 2] = slow[i * 2 + 1] = q;
	}
	SatFuzzState stF, stS;
	processStereo(fast.data(), 512, stF, 0.30f, 1.0f, 0.0f, 1.0f);
	processStereo(slow.data(), 512, stS, 0.30f, 1.0f, 1.0f, 1.0f);
	float maxDF = 0.0f, maxDS = 0.0f;
	for (int i = 1; i < 512; i++) {
		maxDF = std::max(maxDF, std::abs(static_cast<float>(fast[i * 2] - fast[(i - 1) * 2]) * kInvQ31));
		maxDS = std::max(maxDS, std::abs(static_cast<float>(slow[i * 2] - slow[(i - 1) * 2]) * kInvQ31));
	}
	assert(maxDS < maxDF * 0.2f);
	std::printf("PASS SLEW_DRIVE maxDeltaFast=%.4f maxDeltaSlow=%.4f\n", maxDF, maxDS);
}

static void testXOverDrive() {
	auto subDry = makeSineStereo(2048, 60.0f, 0.5f);
	auto subWet = subDry;
	auto hiDry = makeSineStereo(2048, 2500.0f, 0.5f);
	auto hiWet = hiDry;
	SatFuzzState stSub, stHi;
	processStereo(subWet.data(), 2048, stSub, 0.50f, 0.85f, 0.35f, 1.0f);
	processStereo(hiWet.data(), 2048, stHi, 0.50f, 0.85f, 0.35f, 1.0f);
	double subDiff = 0.0, hiDiff = 0.0;
	for (int i = 512; i < 2048; i++) {
		double sd = static_cast<double>(subWet[i * 2] - subDry[i * 2]) * kInvQ31;
		double hd = static_cast<double>(hiWet[i * 2] - hiDry[i * 2]) * kInvQ31;
		subDiff += sd * sd;
		hiDiff += hd * hd;
	}
	assert(subDiff < hiDiff);
	std::printf("PASS XOVER_DRIVE subDiffSq=%.2f < hiDiffSq=%.2f\n", subDiff, hiDiff);
}

static void testDeadzone() {
	auto quiet = makeSineStereo(512, 330.0f, 0.05f);
	auto loud = makeSineStereo(512, 330.0f, 0.70f);
	SatFuzzState stQ, stL;
	processStereo(quiet.data(), 512, stQ, 0.70f, 1.0f, 0.9f, 1.0f);
	processStereo(loud.data(), 512, stL, 0.70f, 1.0f, 0.9f, 1.0f);
	float qR = rmsMono(quiet);
	float lR = rmsMono(loud);
	assert(qR < 1e-3f && lR > 0.3f);
	std::printf("PASS DEADZONE quietRms=%.6f loudRms=%.4f\n", qR, lR);
}

static void testTubeSag() {
	auto sig = makeSineStereo(1024, 220.0f, 0.65f);
	SatFuzzState st;
	processStereo(sig.data(), 1024, st, 0.90f, 0.85f, 0.85f, 1.0f);
	double posSum = 0.0, negSum = 0.0;
	int pc = 0, nc = 0;
	for (int i = 256; i < 1024; i++) {
		float v = static_cast<float>(sig[i * 2]) * kInvQ31;
		assert(std::isfinite(v) && std::abs(v) <= 1.0f);
		if (v > 0.05f) { posSum += v; pc++; }
		else if (v < -0.05f) { negSum += -v; nc++; }
	}
	float asym = std::abs(static_cast<float>(posSum / pc - negSum / nc));
	assert(asym > 0.005f);
	std::printf("PASS TUBE_SAG asym=%.4f env=%.4f\n", asym, st.env);
}

static void testExtremeFuzz() {
	std::mt19937 rng(0xFA22B00B);
	std::uniform_real_distribution<float> fDist(-5.0f, 5.0f);
	std::uniform_int_distribution<int32_t> sDist(std::numeric_limits<int32_t>::min(),
	                                             std::numeric_limits<int32_t>::max());
	const int sizes[] = {1, 7, 32, 128};
	for (int iter = 0; iter < 250; iter++) {
		int n = sizes[iter % 4];
		std::vector<int32_t> buf(n * 2);
		for (auto& v : buf) v = sDist(rng);
		float off = (iter % 13 == 0) ? std::numeric_limits<float>::quiet_NaN() : (static_cast<float>(iter % 5) * 0.22f + 0.05f);
		float dep = (iter % 17 == 0) ? std::numeric_limits<float>::infinity() : fDist(rng);
		float fbk = fDist(rng);
		float rate = fDist(rng);
		SatFuzzState st;
		processStereo(buf.data(), n, st, off, dep, fbk, rate);
		assert(std::isfinite(st.lpL) && std::isfinite(st.lpR));
		assert(std::isfinite(st.stateL) && std::isfinite(st.stateR) && std::isfinite(st.env));
	}
	std::printf("PASS extreme fuzz 250 iterations\n");
}

int main() {
	testModeMapping();
	testOctaFuzz();
	testSlewDrive();
	testXOverDrive();
	testDeadzone();
	testTubeSag();
	testExtremeFuzz();
	std::printf("ALL SAT_FUZZ TESTS PASSED\n");
	return 0;
}
