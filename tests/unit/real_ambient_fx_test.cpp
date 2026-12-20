#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <vector>

#include "deluge/dsp/ambient_fx.h"

using namespace deluge::dsp::ambient;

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

static void testDrift() {
	constexpr int ringSize = 8192;
	std::vector<float> rL(ringSize, 0.0f), rR(ringSize, 0.0f);
	DriftState st{};

	// Silence -> silence
	std::vector<int32_t> sil(4096 * 2, 0);
	processDrift(sil.data(), 4096, rL.data(), rR.data(), ringSize, st, 0.8f, 0.7f, 0.5f, 0.4f);
	double silRms = calcRms(sil);
	assert(silRms == 0.0);

	// Active modulation + stereo width
	auto dry = makeSine(22050, 220.0f, 0.45f);
	auto wet = dry;
	std::fill(rL.begin(), rL.end(), 0.0f);
	std::fill(rR.begin(), rR.end(), 0.0f);
	st = DriftState{};
	processDrift(wet.data(), 22050, rL.data(), rR.data(), ringSize, st, 1.0f, 0.9f, 0.4f, 0.7f);
	double rmsDiff = calcRmsDiff(dry, wet);
	double lrDiff = calcLRDiff(wet);
	assert(rmsDiff > 0.05);
	assert(lrDiff > 0.01);

	// Filter drift: dark vs bright on high frequency sine
	auto hiDark = makeSine(8192, 6000.0f, 0.4f);
	auto hiBright = hiDark;
	std::fill(rL.begin(), rL.end(), 0.0f);
	std::fill(rR.begin(), rR.end(), 0.0f);
	st = DriftState{};
	processDrift(hiDark.data(), 8192, rL.data(), rR.data(), ringSize, st, 0.0f, 1.0f, 1.0f, 0.1f);
	std::fill(rL.begin(), rL.end(), 0.0f);
	std::fill(rR.begin(), rR.end(), 0.0f);
	st = DriftState{};
	processDrift(hiBright.data(), 8192, rL.data(), rR.data(), ringSize, st, 0.0f, 1.0f, 0.0f, 0.1f);
	double darkRms = calcRms(hiDark, 1024);
	double brightRms = calcRms(hiBright, 1024);
	assert(darkRms < brightRms);

	std::printf("DRIFT OK: sil=%.6f rmsDiff=%.4f lrDiff=%.4f darkRms=%.4f < brightRms=%.4f\n",
	            silRms, rmsDiff, lrDiff, darkRms, brightRms);
}

static void testBloom() {
	constexpr int ringSize = 8192;
	std::vector<float> rL(ringSize, 0.0f), rR(ringSize, 0.0f);
	BloomState st{};

	// Silence -> silence
	std::vector<int32_t> sil(4096 * 2, 0);
	processBloom(sil.data(), 4096, rL.data(), rR.data(), ringSize, st, 0.5f, 0.8f, 0.7f, 0.5f);
	double silRms = calcRms(sil);
	assert(silRms == 0.0);

	// Impulse creates lingering tail with bounded decay at max feedback
	std::vector<int32_t> imp(44100 * 2, 0);
	for (int i = 0; i < 2048; i++) {
		int32_t s = static_cast<int32_t>(0.5f * kQ31Scale);
		imp[i * 2] = s;
		imp[i * 2 + 1] = s;
	}
	std::fill(rL.begin(), rL.end(), 0.0f);
	std::fill(rR.begin(), rR.end(), 0.0f);
	st = BloomState{};
	processBloom(imp.data(), 44100, rL.data(), rR.data(), ringSize, st, 0.0f, 1.0f, 1.0f, 0.4f);
	double headTail = calcRms(imp, 3000, 12000);
	double lateTail = calcRms(imp, 28000, 44100);
	std::printf("  bloom probe: headTail=%.4f lateTail=%.4f\n", headTail, lateTail);
	assert(headTail > 0.02);
	assert(lateTail < headTail);

	// Auto-ducking check: continuous signal should have lower wet energy with duck=1 vs duck=0
	auto runDuck = [&](float duckAmt) {
		auto buf = makeSine(16384, 330.0f, 0.5f);
		std::fill(rL.begin(), rL.end(), 0.0f);
		std::fill(rR.begin(), rR.end(), 0.0f);
		BloomState s{};
		processBloom(buf.data(), 16384, rL.data(), rR.data(), ringSize, s, duckAmt, 1.0f, 0.85f, 0.3f);
		return calcRmsDiff(buf, makeSine(16384, 330.0f, 0.5f));
	};
	double wetNoDuck = runDuck(0.0f);
	double wetDucked = runDuck(1.0f);
	assert(wetDucked < wetNoDuck);

	std::printf("BLOOM OK: sil=%.6f headTail=%.4f lateTail=%.4f wetNoDuck=%.4f > wetDucked=%.4f\n",
	            silRms, headTail, lateTail, wetNoDuck, wetDucked);
}

static void testCabSim() {
	CabSimState st{};

	// Silence -> silence
	std::vector<int32_t> sil(2048 * 2, 0);
	processCabSim(sil.data(), 2048, st, 0.5f, 0.6f, 0.5f, 0.5f);
	double silRms = calcRms(sil);
	assert(silRms == 0.0);

	// Optical compression leveling: ratio of loud/quiet output RMS drops with comp=1 vs comp=0
	auto runLevel = [&](float amp, float comp) {
		auto buf = makeSine(16384, 440.0f, amp);
		CabSimState s{};
		processCabSim(buf.data(), 16384, s, 0.0f, comp, 0.0f, 1.0f);
		return calcRms(buf, 8192);
	};
	double ratioNoComp = runLevel(0.8f, 0.0f) / runLevel(0.1f, 0.0f);
	double ratioComp = runLevel(0.8f, 1.0f) / runLevel(0.1f, 1.0f);
	assert(ratioComp < ratioNoComp);

	// JC-120 bright vs Tweed warm on 5 kHz sine
	auto jc = makeSine(8192, 5000.0f, 0.4f);
	auto tweed = jc;
	CabSimState sJC{}, sTW{};
	processCabSim(jc.data(), 8192, sJC, 0.0f, 0.2f, 0.0f, 1.0f);
	processCabSim(tweed.data(), 8192, sTW, 1.0f, 0.2f, 0.0f, 0.1f);
	double jcRms = calcRms(jc, 1024);
	double twRms = calcRms(tweed, 1024);
	assert(jcRms > twRms);

	std::printf("CAB_SIM OK: sil=%.6f ratioNoComp=%.3f > ratioComp=%.3f jcRms=%.4f > twRms=%.4f\n",
	            silRms, ratioNoComp, ratioComp, jcRms, twRms);
}

static void testExtremeFuzz() {
	uint32_t rng = 0xDEADBEEFu;
	auto rf = [&]() { return randSigned(rng); };

	const float specials[] = {
	    0.0f, 1.0f, -1.0f, 2.5f, -5.0f, 1e6f,
	    std::numeric_limits<float>::quiet_NaN(),
	    std::numeric_limits<float>::infinity(),
	    -std::numeric_limits<float>::infinity(),
	};

	constexpr int ringSize = 4096;
	std::vector<float> rL(ringSize, 0.0f), rR(ringSize, 0.0f);
	DriftState dSt{};
	BloomState bSt{};
	CabSimState cSt{};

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
		processDrift(b1.data(), frames, rL.data(), rR.data(), ringSize, dSt, p(0), p(1), p(2), p(3));
		auto b2 = buf;
		processBloom(b2.data(), frames, rL.data(), rR.data(), ringSize, bSt, p(1), p(2), p(3), p(0));
		auto b3 = buf;
		processCabSim(b3.data(), frames, cSt, p(2), p(3), p(0), p(1));
	}

	// Null / tiny buffer guards
	processDrift(nullptr, 0, nullptr, nullptr, 0, dSt, 0.5f, 0.5f, 0.5f, 0.5f);
	processBloom(nullptr, 0, nullptr, nullptr, 0, bSt, 0.5f, 0.5f, 0.5f, 0.5f);
	processCabSim(nullptr, 0, cSt, 0.5f, 0.5f, 0.5f, 0.5f);

	std::printf("FUZZ OK: 200x3 extreme iterations + null/tiny guards passed\n");
}

int main() {
	testDrift();
	testBloom();
	testCabSim();
	testExtremeFuzz();
	std::printf("ALL AMBIENT FX TESTS PASSED\n");
	return 0;
}
