// Host & ARMv7 unit + fuzz test for serial Engine 2 processors.
// Includes the exact unmodified production header: src/deluge/dsp/oscillators/serial_processors.h
#include "deluge/dsp/oscillators/serial_processors.h"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <random>
#include <set>
#include <vector>

using deluge::dsp::serial::kInvQ31;
using deluge::dsp::serial::kQ31Scale;
using deluge::dsp::serial::processDestroy;
using deluge::dsp::serial::processPhaser;
using deluge::dsp::serial::processWavefold;
using deluge::dsp::serial::SerialState;

static void fillSine(std::vector<int32_t>& buf, bool stereo, float freqHz, float amp = 0.7f, float sr = 44100.0f) {
	const int32_t n = stereo ? static_cast<int32_t>(buf.size() / 2) : static_cast<int32_t>(buf.size());
	for (int32_t i = 0; i < n; i++) {
		const float s = amp * std::sin(2.0f * 3.14159265f * freqHz * static_cast<float>(i) / sr);
		const int32_t q = static_cast<int32_t>(s * kQ31Scale);
		if (stereo) {
			buf[i * 2] = q;
			buf[i * 2 + 1] = q;
		}
		else {
			buf[i] = q;
		}
	}
}

static void testWavefold() {
	// 1. Silence stays silent even with strong bias
	{
		std::vector<int32_t> buf(256, 0);
		SerialState st;
		processWavefold(buf.data(), 256, false, st, 1.0f, 0.8f, 0.0f, 1.0f, 0.0f);
		float maxAbs = 0.0f;
		for (int32_t v : buf) {
			maxAbs = std::max(maxAbs, std::abs(static_cast<float>(v) * kInvQ31));
		}
		assert(maxAbs < 1e-4f);
		std::printf("PASS wavefold silence maxAbs=%.6f\n", maxAbs);
	}

	// 2. Folding + asymmetry changes signal and introduces even-harmonic asymmetry
	{
		std::vector<int32_t> dry(512);
		fillSine(dry, false, 220.0f, 0.7f);
		auto wet = dry;
		SerialState st;
		processWavefold(wet.data(), 512, false, st, 0.9f, 0.75f, 0.2f, 1.0f, 0.0f);

		double diffSq = 0.0;
		double posSum = 0.0;
		double negSum = 0.0;
		int posCnt = 0, negCnt = 0;
		for (size_t i = 0; i < wet.size(); i++) {
			float d = static_cast<float>(dry[i]) * kInvQ31;
			float w = static_cast<float>(wet[i]) * kInvQ31;
			assert(std::isfinite(w) && std::abs(w) <= 1.0f);
			diffSq += static_cast<double>(w - d) * (w - d);
			if (d > 0.05f) {
				posSum += std::abs(w);
				posCnt++;
			}
			else if (d < -0.05f) {
				negSum += std::abs(w);
				negCnt++;
			}
		}
		float rmsDiff = static_cast<float>(std::sqrt(diffSq / wet.size()));
		float asym = std::abs(static_cast<float>(posSum / posCnt - negSum / negCnt));
		assert(rmsDiff > 0.1f);
		assert(asym > 0.01f);
		std::printf("PASS wavefold rmsDiff=%.4f asym=%.4f\n", rmsDiff, asym);
	}

	// 3. Stereo darkness reduces high-frequency energy vs grit mode
	{
		std::vector<int32_t> dark(512), bright(512);
		fillSine(dark, true, 1200.0f, 0.8f);
		bright = dark;
		SerialState stD, stB;
		processWavefold(dark.data(), 256, true, stD, 1.0f, 0.0f, -1.0f, 1.0f, 0.0f);
		processWavefold(bright.data(), 256, true, stB, 1.0f, 0.0f, 1.0f, 1.0f, 0.0f);
		double eD = 0.0, eB = 0.0;
		for (size_t i = 0; i < dark.size(); i++) {
			eD += std::pow(static_cast<double>(dark[i]) * kInvQ31, 2);
			eB += std::pow(static_cast<double>(bright[i]) * kInvQ31, 2);
		}
		assert(eD < eB);
		std::printf("PASS wavefold darkVsBright eD=%.2f < eB=%.2f\n", eD, eB);
	}
}

static void testDestroy() {
	std::vector<int32_t> clean(512), crushed(512);
	fillSine(clean, false, 440.0f, 0.8f);
	crushed = clean;

	SerialState stClean, stCrush;
	// High hold rate + clean bit depth
	processDestroy(clean.data(), 512, false, stClean, 0x10000000u, 0.0f, 1.0f, 1.0f, 1.0f, 0.0f);
	// Low hold rate + heavy bit crush
	processDestroy(crushed.data(), 512, false, stCrush, 0x08000000u, 1.0f, -1.0f, 1.0f, 1.0f, 0.0f);

	std::set<int32_t> uniqClean(clean.begin(), clean.end());
	std::set<int32_t> uniqCrush(crushed.begin(), crushed.end());
	int heldCount = 0;
	for (size_t i = 1; i < crushed.size(); i++) {
		if (crushed[i] == crushed[i - 1]) {
			heldCount++;
		}
	}
	assert(uniqCrush.size() < uniqClean.size() / 4);
	assert(heldCount > 200);
	std::printf("PASS destroy uniqClean=%zu uniqCrush=%zu held=%d/511\n", uniqClean.size(), uniqCrush.size(), heldCount);
}

static void testPhaser() {
	// Mono sweep + feedback stability across 100 blocks
	{
		SerialState st;
		std::vector<int32_t> buf(256);
		float maxAmp = 0.0f;
		double diffSq = 0.0;
		for (int b = 0; b < 100; b++) {
			fillSine(buf, false, 330.0f, 0.6f);
			auto dry = buf;
			processPhaser(buf.data(), 256, false, st, 0x02000000u, 1.0f, 0.1f, 0.95f, 1.0f, 0.0f);
			for (size_t i = 0; i < buf.size(); i++) {
				float w = static_cast<float>(buf[i]) * kInvQ31;
				float d = static_cast<float>(dry[i]) * kInvQ31;
				assert(std::isfinite(w) && std::abs(w) <= 1.0f);
				maxAmp = std::max(maxAmp, std::abs(w));
				if (b == 50) {
					diffSq += static_cast<double>(w - d) * (w - d);
				}
			}
		}
		float rmsDiff = static_cast<float>(std::sqrt(diffSq / 256.0));
		assert(rmsDiff > 0.05f);
		std::printf("PASS phaser mono rmsDiff=%.4f maxAmp=%.4f\n", rmsDiff, maxAmp);
	}

	// Stereo quadrature offset creates genuine L/R spread from mono input
	{
		SerialState st;
		std::vector<int32_t> buf(512);
		fillSine(buf, true, 440.0f, 0.7f);
		processPhaser(buf.data(), 256, true, st, 0x04000000u, 1.0f, 0.0f, -0.8f, 1.0f, 0.0f);
		double lrDiffSq = 0.0;
		for (int i = 0; i < 256; i++) {
			float l = static_cast<float>(buf[i * 2]) * kInvQ31;
			float r = static_cast<float>(buf[i * 2 + 1]) * kInvQ31;
			assert(std::isfinite(l) && std::isfinite(r));
			lrDiffSq += static_cast<double>(l - r) * (l - r);
		}
		float lrRms = static_cast<float>(std::sqrt(lrDiffSq / 256.0));
		assert(lrRms > 0.01f);
		std::printf("PASS phaser stereo lrRms=%.4f\n", lrRms);
	}
}

static void testExtremeFuzz() {
	std::mt19937 rng(0xE2F00D);
	std::uniform_real_distribution<float> fDist(-10.0f, 10.0f);
	std::uniform_int_distribution<uint32_t> uDist(0, 0xFFFFFFFFu);
	std::uniform_int_distribution<int32_t> sDist(std::numeric_limits<int32_t>::min(),
	                                             std::numeric_limits<int32_t>::max());
	const int sizes[] = {1, 7, 16, 64, 128};

	for (int iter = 0; iter < 200; iter++) {
		const bool stereo = (iter % 2) == 1;
		const int n = sizes[iter % 5];
		std::vector<int32_t> buf(stereo ? n * 2 : n);
		for (auto& v : buf) {
			v = sDist(rng);
		}
		float w = (iter % 17 == 0) ? std::numeric_limits<float>::quiet_NaN() : fDist(rng);
		float p = (iter % 19 == 0) ? std::numeric_limits<float>::infinity() : fDist(rng);
		float c = fDist(rng);
		float wet = fDist(rng);
		float wetInc = fDist(rng) * 0.1f;
		uint32_t inc = uDist(rng);

		SerialState s1, s2, s3;
		auto b1 = buf, b2 = buf, b3 = buf;
		processWavefold(b1.data(), n, stereo, s1, w, p, c, wet, wetInc);
		processDestroy(b2.data(), n, stereo, s2, inc, w, p, c, wet, wetInc);
		processPhaser(b3.data(), n, stereo, s3, inc, w, p, c, wet, wetInc);

		assert(std::isfinite(s1.serialLpL) && std::isfinite(s1.serialLpR));
		assert(std::isfinite(s2.serialLpL) && std::isfinite(s2.serialBpL));
		assert(std::isfinite(s3.serialLpL) && std::isfinite(s3.serialBpR));
	}
	std::printf("PASS extreme fuzz 200x3 iterations\n");
}

int main() {
	testWavefold();
	testDestroy();
	testPhaser();
	testExtremeFuzz();
	std::printf("ALL ENGINE 2 PROCESSOR TESTS PASSED\n");
	return 0;
}
