#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <vector>

#include "deluge/dsp/west_coast_fx.h"

using namespace deluge::dsp::westcoast;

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

static double calcRmsDiff(const std::vector<int32_t>& a, const std::vector<int32_t>& b) {
	double sum = 0.0;
	for (size_t i = 0; i < a.size(); i++) {
		double d = (static_cast<double>(a[i]) - static_cast<double>(b[i])) * kInvQ31;
		sum += d * d;
	}
	return std::sqrt(sum / static_cast<double>(a.size()));
}

static double calcLRDiff(const std::vector<int32_t>& buf) {
	double sum = 0.0;
	int frames = static_cast<int>(buf.size() / 2);
	for (int i = 0; i < frames; i++) {
		double d = (static_cast<double>(buf[i * 2]) - static_cast<double>(buf[i * 2 + 1])) * kInvQ31;
		sum += d * d;
	}
	return std::sqrt(sum / static_cast<double>(frames));
}

static std::vector<int32_t> makeSine(int frames, float freqHz, float amp = 0.4f) {
	std::vector<int32_t> buf(frames * 2);
	for (int i = 0; i < frames; i++) {
		int32_t s = static_cast<int32_t>(std::sin(kTwoPi * freqHz * i / kSR) * amp * kQ31Scale);
		buf[i * 2] = s;
		buf[i * 2 + 1] = s;
	}
	return buf;
}

static void testLpg() {
	LpgState st{};
	std::vector<int32_t> sil(2048 * 2, 0);
	processLpg(sil.data(), 2048, st, 0.5f, 0.9f, 0.4f, 0.4f);
	double silRms = calcRms(sil);
	assert(silRms == 0.0);

	// LP mode darkens quiet signal vs VCA mode on high-frequency sine
	auto runMode = [&](float mode, float amp) {
		auto buf = makeSine(12000, 3500.0f, amp);
		LpgState s{};
		processLpg(buf.data(), 12000, s, mode, 1.0f, 0.2f, 0.5f);
		return calcRms(buf, 4000);
	};
	double quietLp = runMode(0.0f, 0.06f);
	double quietVca = runMode(1.0f, 0.06f);
	assert(quietLp < quietVca);

	// Loud ping opens LPG more than quiet signal
	double loudCombo = runMode(0.5f, 0.65f);
	double quietCombo = runMode(0.5f, 0.06f);
	assert(loudCombo > quietCombo * 5.0);

	std::printf("LPG OK: sil=%.6f quietLp=%.5f < quietVca=%.5f loudCombo=%.4f >> quietCombo=%.5f\n",
	            silRms, quietLp, quietVca, loudCombo, quietCombo);
}

static void testSpectral() {
	SpectralState st{};
	std::vector<int32_t> sil(2048 * 2, 0);
	processSpectral(sil.data(), 2048, st, 0.5f, 1.0f, 0.7f, 0.3f);
	double silRms = calcRms(sil);
	assert(silRms == 0.0);

	// Odd vs Even tilt produces measurable spectral difference & stereo spread on sawtooth
	auto makeSaw = [&](int frames) {
		std::vector<int32_t> b(frames * 2);
		float ph = 0.0f;
		for (int i = 0; i < frames; i++) {
			ph += 220.0f / kSR;
			if (ph >= 1.0f) ph -= 1.0f;
			int32_t s = static_cast<int32_t>((ph * 2.0f - 1.0f) * 0.4f * kQ31Scale);
			b[i * 2] = s;
			b[i * 2 + 1] = s;
		}
		return b;
	};
	auto oddBuf = makeSaw(8192);
	auto evenBuf = oddBuf;
	SpectralState sOdd{}, sEven{};
	processSpectral(oddBuf.data(), 8192, sOdd, 0.0f, 1.0f, 0.8f, 0.4f);
	processSpectral(evenBuf.data(), 8192, sEven, 1.0f, 1.0f, 0.8f, 0.4f);
	double tiltDiff = calcRmsDiff(oddBuf, evenBuf);
	double lrDiff = calcLRDiff(oddBuf);
	assert(tiltDiff > 0.04);
	assert(lrDiff > 0.02);

	std::printf("SPECTRAL OK: sil=%.6f tiltDiff=%.4f lrDiff=%.4f\n", silRms, tiltDiff, lrDiff);
}

static void testFreqShift() {
	FreqShiftState st{};
	std::vector<int32_t> sil(2048 * 2, 0);
	processFreqShift(sil.data(), 2048, st, 0.8f, 1.0f, 0.5f, 0.5f);
	double silRms = calcRms(sil);
	assert(silRms == 0.0);

	// 440 Hz sine shifted up by +450 Hz (offset=1.0) should produce strong output & L/R spread when spread=1.0
	auto dry = makeSine(16384, 440.0f, 0.45f);
	auto wet = dry;
	st = FreqShiftState{};
	processFreqShift(wet.data(), 16384, st, 1.0f, 1.0f, 0.0f, 1.0f);
	double rmsDiff = calcRmsDiff(dry, wet);
	double lrDiff = calcLRDiff(wet);
	assert(rmsDiff > 0.25);
	assert(lrDiff > 0.20);

	std::printf("FREQ_SHIFT OK: sil=%.6f rmsDiff=%.4f lrDiff=%.4f\n", silRms, rmsDiff, lrDiff);
}

static void testExtremeFuzz() {
	uint32_t rng = 0xC0710101u;
	auto rf = [&]() { return randSigned(rng); };
	const float specials[] = {
	    0.0f, 1.0f, -1.0f, 2.5f, -5.0f, 1e6f,
	    std::numeric_limits<float>::quiet_NaN(),
	    std::numeric_limits<float>::infinity(),
	    -std::numeric_limits<float>::infinity(),
	};

	LpgState lSt{};
	SpectralState spSt{};
	FreqShiftState fsSt{};

	for (int iter = 0; iter < 200; iter++) {
		int frames = 1 + (xorshift32(rng) % 256);
		std::vector<int32_t> buf(frames * 2);
		for (int i = 0; i < frames * 2; i++) {
			uint32_t r = xorshift32(rng);
			if ((r & 31u) == 0u) buf[i] = std::numeric_limits<int32_t>::min();
			else if ((r & 31u) == 1u) buf[i] = std::numeric_limits<int32_t>::max();
			else buf[i] = static_cast<int32_t>(r);
		}
		auto p = [&](int k) { return (iter < 9) ? specials[(iter + k) % 9] : (rf() * 2.0f); };

		auto b1 = buf;
		processLpg(b1.data(), frames, lSt, p(0), p(1), p(2), p(3));
		auto b2 = buf;
		processSpectral(b2.data(), frames, spSt, p(1), p(2), p(3), p(0));
		auto b3 = buf;
		processFreqShift(b3.data(), frames, fsSt, p(2), p(3), p(0), p(1));
	}

	processLpg(nullptr, 0, lSt, 0.5f, 0.5f, 0.5f, 0.5f);
	processSpectral(nullptr, 0, spSt, 0.5f, 0.5f, 0.5f, 0.5f);
	processFreqShift(nullptr, 0, fsSt, 0.5f, 0.5f, 0.5f, 0.5f);

	std::printf("FUZZ OK: 200x3 extreme iterations + null guards passed\n");
}

int main() {
	testLpg();
	testSpectral();
	testFreqShift();
	testExtremeFuzz();
	std::printf("ALL WEST COAST FX TESTS PASSED\n");
	return 0;
}
