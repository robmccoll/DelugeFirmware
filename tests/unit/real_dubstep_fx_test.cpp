#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <vector>

#include "deluge/dsp/dubstep_fx.h"

using namespace deluge::dsp::dubstep;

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

static std::vector<int32_t> makeSaw(int frames, float freqHz, float amp = 0.35f) {
	std::vector<int32_t> buf(frames * 2);
	float ph = 0.0f;
	for (int i = 0; i < frames; i++) {
		ph += freqHz / kSR;
		if (ph >= 1.0f) ph -= 1.0f;
		int32_t s = static_cast<int32_t>((ph * 2.0f - 1.0f) * amp * kQ31Scale);
		buf[i * 2] = s;
		buf[i * 2 + 1] = s;
	}
	return buf;
}

static void testOtt() {
	OttState st{};
	std::vector<int32_t> sil(2048 * 2, 0);
	processOtt(sil.data(), 2048, st, 0.5f, 1.0f, 1.0f, 0.8f);
	double silRms = calcRms(sil);
	assert(silRms == 0.0);

	// Upward lift boosts quiet signal; downward squash compresses loud/quiet ratio
	auto runLvl = [&](float amp, float upAmt) {
		auto buf = makeSaw(16384, 110.0f, amp);
		OttState s{};
		processOtt(buf.data(), 16384, s, 0.5f, 1.0f, upAmt, 0.8f);
		return calcRms(buf, 8192);
	};
	double quietDry = calcRms(makeSaw(16384, 110.0f, 0.04f), 8192);
	double quietOtt = runLvl(0.04f, 1.0f);
	double ratioNoUp = runLvl(0.8f, 0.0f) / runLvl(0.04f, 0.0f);
	double ratioFull = runLvl(0.8f, 1.0f) / quietOtt;
	assert(quietOtt > quietDry * 2.0);
	assert(ratioFull < ratioNoUp);

	std::printf("OTT OK: sil=%.6f quietDry=%.4f -> quietOtt=%.4f ratioNoUp=%.2f > ratioFull=%.2f\n",
	            silRms, quietDry, quietOtt, ratioNoUp, ratioFull);
}

static void testDisperser() {
	DisperserState st{};
	std::vector<int32_t> sil(2048 * 2, 0);
	processDisperser(sil.data(), 2048, st, 0.5f, 1.0f, 1.0f, 0.5f);
	double silRms = calcRms(sil);
	assert(silRms == 0.0);

	// Impulse should be phase-smeared over time (energy persists past frame 0) + stereo spread
	std::vector<int32_t> imp(1024 * 2, 0);
	imp[0] = static_cast<int32_t>(0.7f * kQ31Scale);
	imp[1] = static_cast<int32_t>(0.7f * kQ31Scale);
	st = DisperserState{};
	processDisperser(imp.data(), 1024, st, 0.35f, 1.0f, 1.0f, 1.0f);
	double tailRms = calcRms(imp, 16, 256);
	double lrDiff = calcLRDiff(imp);
	assert(tailRms > 0.02);
	assert(lrDiff > 0.01);

	std::printf("DISPERSER OK: sil=%.6f tailRms=%.4f lrDiff=%.4f\n", silRms, tailRms, lrDiff);
}

static void testVowelComb() {
	constexpr int ringSize = 8192;
	std::vector<float> rL(ringSize, 0.0f), rR(ringSize, 0.0f);
	VowelCombState st{};

	std::vector<int32_t> sil(2048 * 2, 0);
	processVowelComb(sil.data(), 2048, rL.data(), rR.data(), ringSize, st, 0.5f, 1.0f, 0.8f, 0.5f);
	double silRms = calcRms(sil);
	assert(silRms == 0.0);

	// OO vs EE vowel morph produces clear spectral difference and stereo comb width
	auto vOO = makeSaw(16384, 73.42f, 0.4f); // D2 dubstep bass
	auto vEE = vOO;
	std::fill(rL.begin(), rL.end(), 0.0f);
	std::fill(rR.begin(), rR.end(), 0.0f);
	VowelCombState s1{}, s2{};
	processVowelComb(vOO.data(), 16384, rL.data(), rR.data(), ringSize, s1, 0.0f, 1.0f, 0.8f, 0.0f);
	std::fill(rL.begin(), rL.end(), 0.0f);
	std::fill(rR.begin(), rR.end(), 0.0f);
	processVowelComb(vEE.data(), 16384, rL.data(), rR.data(), ringSize, s2, 1.0f, 1.0f, 0.8f, 0.0f);
	double morphDiff = calcRmsDiff(vOO, vEE);
	double lrDiff = calcLRDiff(vEE);
	assert(morphDiff > 0.08);
	assert(lrDiff > 0.05);

	std::printf("VOWEL_COMB OK: sil=%.6f morphDiff=%.4f lrDiff=%.4f\n", silRms, morphDiff, lrDiff);
}

static void testExtremeFuzz() {
	uint32_t rng = 0xD0B57E00u;
	auto rf = [&]() { return randSigned(rng); };
	const float specials[] = {
	    0.0f, 1.0f, -1.0f, 2.5f, -5.0f, 1e6f,
	    std::numeric_limits<float>::quiet_NaN(),
	    std::numeric_limits<float>::infinity(),
	    -std::numeric_limits<float>::infinity(),
	};

	constexpr int ringSize = 4096;
	std::vector<float> rL(ringSize, 0.0f), rR(ringSize, 0.0f);
	OttState oSt{};
	DisperserState dSt{};
	VowelCombState vSt{};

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
		processOtt(b1.data(), frames, oSt, p(0), p(1), p(2), p(3));
		auto b2 = buf;
		processDisperser(b2.data(), frames, dSt, p(1), p(2), p(3), p(0));
		auto b3 = buf;
		processVowelComb(b3.data(), frames, rL.data(), rR.data(), ringSize, vSt, p(2), p(3), p(0), p(1));
	}

	processOtt(nullptr, 0, oSt, 0.5f, 0.5f, 0.5f, 0.5f);
	processDisperser(nullptr, 0, dSt, 0.5f, 0.5f, 0.5f, 0.5f);
	processVowelComb(nullptr, 0, nullptr, nullptr, 0, vSt, 0.5f, 0.5f, 0.5f, 0.5f);

	std::printf("FUZZ OK: 200x3 extreme iterations + null guards passed\n");
}

int main() {
	testOtt();
	testDisperser();
	testVowelComb();
	testExtremeFuzz();
	std::printf("ALL DUBSTEP FX TESTS PASSED\n");
	return 0;
}
