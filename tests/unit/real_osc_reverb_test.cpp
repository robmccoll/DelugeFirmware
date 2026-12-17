#include "dsp/oscillators/custom_oscillators.h"
#include "dsp/reverb/plate.hpp"
#include "dsp/reverb/shimmer.hpp"
#include "dsp/reverb/spring.hpp"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <memory>
#include <vector>

using namespace deluge::dsp;

static double rmsOf(const std::vector<int32_t>& buf, size_t start = 0, size_t end = 0) {
	if (end == 0) {
		end = buf.size();
	}
	double sum = 0.0;
	for (size_t i = start; i < end; i++) {
		double x = static_cast<double>(buf[i]) / 2147483648.0;
		sum += x * x;
	}
	return std::sqrt(sum / static_cast<double>(end - start));
}

static double rmsStereo(const std::vector<StereoSample>& buf, size_t start = 0, size_t end = 0) {
	if (end == 0) {
		end = buf.size();
	}
	double sum = 0.0;
	for (size_t i = start; i < end; i++) {
		double l = static_cast<double>(buf[i].l) / 2147483648.0;
		double r = static_cast<double>(buf[i].r) / 2147483648.0;
		sum += 0.5 * (l * l + r * r);
	}
	return std::sqrt(sum / static_cast<double>(end - start));
}

static int countZeroCrossings(const std::vector<int32_t>& buf, size_t start = 0, size_t end = 0) {
	if (end == 0) {
		end = buf.size();
	}
	int zc = 0;
	for (size_t i = start + 1; i < end; i++) {
		if ((buf[i - 1] < 0 && buf[i] >= 0) || (buf[i - 1] >= 0 && buf[i] < 0)) {
			zc++;
		}
	}
	return zc;
}

static int countZeroCrossingsStereoL(const std::vector<StereoSample>& buf, size_t start = 0, size_t end = 0) {
	if (end == 0) {
		end = buf.size();
	}
	int zc = 0;
	for (size_t i = start + 1; i < end; i++) {
		if ((buf[i - 1].l < 0 && buf[i].l >= 0) || (buf[i - 1].l >= 0 && buf[i].l < 0)) {
			zc++;
		}
	}
	return zc;
}

static double meanAbs(const std::vector<int32_t>& buf) {
	double sum = 0.0;
	for (int32_t s : buf) {
		sum += static_cast<double>(s) / 2147483648.0;
	}
	return std::abs(sum / static_cast<double>(buf.size()));
}

static uint32_t freqToPhaseInc(double hz, double sr = 44100.0) {
	return static_cast<uint32_t>((hz / sr) * 4294967296.0);
}

static void assertBoundedAndFinite(const std::vector<int32_t>& buf, const char* name) {
	double r = rmsOf(buf);
	assert(std::isfinite(r) && r > 1e-4 && r < 1.0);
	(void)name;
}

static bool buffersDiffer(const std::vector<int32_t>& a, const std::vector<int32_t>& b) {
	double diffSum = 0.0;
	for (size_t i = 0; i < std::min(a.size(), b.size()); i++) {
		double d = (static_cast<double>(a[i]) - static_cast<double>(b[i])) / 2147483648.0;
		diffSum += d * d;
	}
	return std::sqrt(diffSum / static_cast<double>(a.size())) > 1e-3;
}

// ---------- Oscillator Tests ----------

static void testLookupSine() {
	int32_t z0 = lookupSineQ31(0);
	int32_t p90 = lookupSineQ31(0x40000000u);
	int32_t z180 = lookupSineQ31(0x80000000u);
	int32_t p270 = lookupSineQ31(0xC0000000u);
	assert(std::abs(static_cast<int64_t>(z0)) < 1000000);
	assert(p90 > 2000000000);
	assert(std::abs(static_cast<int64_t>(z180)) < 1000000);
	assert(p270 < -2000000000);
	std::cout << "PASS: testLookupSine (0=" << z0 << ", 90=" << p90 << ", 180=" << z180 << ", 270=" << p270 << ")\n";
}

static void testKarplusStrong() {
	constexpr int32_t N = 4096;
	KarplusState s220, s440;
	s220.excite(120, 42);
	s440.excite(120, 42);

	std::vector<int32_t> b220(N, 0), b440(N, 0), bAmp(N, 0);
	renderKarplusStrong(&s220, ONE_Q31 / 2, b220.data(), N, freqToPhaseInc(220.0), 0x80000000u, 0, false, 0);
	renderKarplusStrong(&s440, ONE_Q31 / 2, b440.data(), N, freqToPhaseInc(440.0), 0x80000000u, 0, false, 0);

	assertBoundedAndFinite(b220, "Karplus220");
	assertBoundedAndFinite(b440, "Karplus440");

	double early = rmsOf(b220, 0, 1024);
	double late = rmsOf(b220, 3072, 4096);
	assert(early > late); // pluck decays

	auto bestLagHz = [](const std::vector<int32_t>& buf) {
		int bestLag = 100;
		double bestR = -1.0;
		for (int lag = 50; lag <= 450; lag++) {
			double num = 0.0, d1 = 0.0, d2 = 0.0;
			for (int i = 1024; i < 3072; i++) {
				double a = buf[i] / 2147483648.0;
				double c = buf[i + lag] / 2147483648.0;
				num += a * c;
				d1 += a * a;
				d2 += c * c;
			}
			double r = num / std::sqrt(d1 * d2 + 1e-18);
			if (r > bestR) {
				bestR = r;
				bestLag = lag;
			}
		}
		return 44100.0 / static_cast<double>(bestLag);
	};
	double hz220 = bestLagHz(b220);
	double hz440 = bestLagHz(b440);
	assert(std::abs(hz220 - 220.0) < 3.0);
	assert(std::abs(hz440 - 440.0) < 5.0);
	double ratio = hz440 / hz220;

	// applyAmplitude = true accumulates into buffer
	KarplusState sAmp;
	sAmp.excite(120, 42);
	std::fill(bAmp.begin(), bAmp.end(), 1000000);
	renderKarplusStrong(&sAmp, ONE_Q31 / 2, bAmp.data(), N, freqToPhaseInc(330.0), 0x80000000u, 0, true, 0);
	assertBoundedAndFinite(bAmp, "KarplusAmp");

	std::cout << "PASS: testKarplusStrong (early/late=" << early << "/" << late << ", zcRatio=" << ratio << ")\n";
}

static void testSuperSaw() {
	constexpr int32_t N = 2048;
	uint32_t extra0[6]{}, extra1[6]{};
	uint32_t ph0 = 0, ph1 = 0;
	std::vector<int32_t> bTight(N, 0), bWide(N, 0);
	renderSuperSaw(extra0, &ph0, ONE_Q31 / 2, bTight.data(), N, freqToPhaseInc(220.0), 0x80000000u, INT32_MIN, false,
	               0);
	renderSuperSaw(extra1, &ph1, ONE_Q31 / 2, bWide.data(), N, freqToPhaseInc(220.0), 0x80000000u, INT32_MAX, false,
	               0);
	assertBoundedAndFinite(bTight, "SuperSawTight");
	assertBoundedAndFinite(bWide, "SuperSawWide");
	assert(buffersDiffer(bTight, bWide));
	assert(meanAbs(bTight) < 0.15);
	std::cout << "PASS: testSuperSaw (tightRms=" << rmsOf(bTight) << ", wideRms=" << rmsOf(bWide) << ")\n";
}

static void testPhaseOscs() {
	constexpr int32_t N = 2048;
	const uint32_t inc220 = freqToPhaseInc(220.0);
	const uint32_t inc440 = freqToPhaseInc(440.0);
	const int32_t waves[] = {INT32_MIN, INT32_MIN / 2, 0, INT32_MAX / 2, INT32_MAX};

	auto checkPhaseOsc = [&](const char* name, auto fn, double maxDc = 0.05) {
		std::vector<int32_t> first, last;
		for (int i = 0; i < 5; i++) {
			uint32_t ph = 0;
			std::vector<int32_t> buf(N, 0);
			fn(&ph, ONE_Q31 / 2, buf.data(), N, inc220, 0u, waves[i], false, 0);
			assertBoundedAndFinite(buf, name);
			assert(meanAbs(buf) < maxDc);
			if (i == 0) {
				first = buf;
			}
			if (i == 4) {
				last = buf;
			}
		}
		assert(buffersDiffer(first, last));

		// Octave pitch tracking check (440 Hz should have ~2x zero crossings of 220 Hz)
		uint32_t phL = 0, phH = 0;
		std::vector<int32_t> bL(N, 0), bH(N, 0);
		fn(&phL, ONE_Q31 / 2, bL.data(), N, inc220, 0u, 0, false, 0);
		fn(&phH, ONE_Q31 / 2, bH.data(), N, inc440, 0u, 0, false, 0);
		int zcL = countZeroCrossings(bL);
		int zcH = countZeroCrossings(bH);
		double ratio = static_cast<double>(zcH) / static_cast<double>(std::max(1, zcL));
		assert(ratio > 1.7 && ratio < 2.3);
		std::cout << "PASS: " << name << " (minRms=" << rmsOf(first) << ", maxRms=" << rmsOf(last)
		          << ", octZcRatio=" << ratio << ")\n";
	};

	checkPhaseOsc("renderMorphOsc", renderMorphOsc);
	checkPhaseOsc("renderFormantOsc", renderFormantOsc);
	checkPhaseOsc("renderAdditiveOsc", renderAdditiveOsc);
	checkPhaseOsc("renderPhaseDistortion", renderPhaseDistortion, 0.35); // narrow pulse mode has natural DC
	checkPhaseOsc("renderWavefolder", renderWavefolder);
}

static void testModalOsc() {
	constexpr int32_t N = 4096;
	ModalState st;
	st.excite(120, 123);
	std::vector<int32_t> buf(N, 0);
	renderModalOsc(&st, ONE_Q31 / 2, buf.data(), N, freqToPhaseInc(220.0), 0x80000000u, 0, false, 0);
	assertBoundedAndFinite(buf, "Modal");
	double early = rmsOf(buf, 0, 1024);
	double late = rmsOf(buf, 3072, 4096);
	assert(early > late); // modal ring decays
	std::cout << "PASS: testModalOsc (early/late=" << early << "/" << late << ")\n";
}

static void testGranularOsc() {
	constexpr int32_t N = 2048;
	GranularState st;
	st.init(110, 77);
	std::vector<int32_t> b0(N, 0), b1(N, 0);
	renderGranularOsc(&st, ONE_Q31 / 2, b0.data(), N, freqToPhaseInc(220.0), 0x80000000u, INT32_MIN / 2, false, 0);
	renderGranularOsc(&st, ONE_Q31 / 2, b1.data(), N, freqToPhaseInc(440.0), 0xC0000000u, INT32_MAX / 2, false, 0);
	assertBoundedAndFinite(b0, "Granular0");
	assertBoundedAndFinite(b1, "Granular1");
	assert(buffersDiffer(b0, b1));
	std::cout << "PASS: testGranularOsc (rms0=" << rmsOf(b0) << ", rms1=" << rmsOf(b1) << ")\n";
}

// ---------- Reverb Tests ----------

template <typename ReverbT>
static void testReverb(const char* name) {
	constexpr size_t kBlock = 128;
	constexpr size_t kBlocks = 512; // ~1.48 seconds at 44.1 kHz
	constexpr size_t kTotal = kBlock * kBlocks;

	auto runImpulse = [&](float room, float damp, float width) -> std::vector<StereoSample> {
		auto r = std::make_unique<ReverbT>();
		r->setRoomSize(room);
		r->setDamping(damp);
		r->setWidth(width);
		r->setPanLevels(ONE_Q31 / 2, ONE_Q31 / 2);
		r->setHPF(0.0f);
		r->setLPF(1.0f);

		std::vector<StereoSample> out(kTotal);
		std::vector<q31_t> inBlock(kBlock, 0);
		for (size_t b = 0; b < kBlocks; b++) {
			std::fill(inBlock.begin(), inBlock.end(), 0);
			if (b == 0) {
				inBlock[0] = ONE_Q31 / 2;
				inBlock[1] = ONE_Q31 / 4;
			}
			r->process(std::span<q31_t>(inBlock), std::span<StereoSample>(out.data() + b * kBlock, kBlock));
		}
		return out;
	};

	auto shortTail = runImpulse(0.1f, 0.3f, 0.7f);
	auto midTail = runImpulse(0.4f, 0.3f, 0.7f);
	auto longTail = runImpulse(0.9f, 0.1f, 0.8f);

	double midEarly = rmsStereo(midTail, kBlock * 2, kBlock * 40);
	double midLate = rmsStereo(midTail, kBlock * 200, kBlock * 450);
	double shortLate = rmsStereo(shortTail, kBlock * 120, kBlock * 350);
	double longLate = rmsStereo(longTail, kBlock * 120, kBlock * 350);

	assert(std::isfinite(midEarly) && midEarly > 1e-4);
	assert(std::isfinite(midLate));
	assert(midEarly > midLate); // decays over time
	assert(longLate > shortLate); // roomSize increases tail energy

	// Stereo decorrelation: L and R must not be identical copies
	double lrDiff = 0.0;
	for (size_t i = kBlock * 4; i < kBlock * 64; i++) {
		double d = (static_cast<double>(midTail[i].l) - static_cast<double>(midTail[i].r)) / 2147483648.0;
		lrDiff += d * d;
	}
	lrDiff = std::sqrt(lrDiff / static_cast<double>(kBlock * 60));
	assert(lrDiff > 1e-4);

	// Max-settings stress test (continuous loud sine burst -> silence)
	auto extreme = std::make_unique<ReverbT>();
	extreme->setRoomSize(1.0f);
	extreme->setDamping(0.0f);
	extreme->setWidth(1.0f);
	extreme->setPanLevels(ONE_Q31 / 2, ONE_Q31 / 2);
	extreme->setHPF(0.0f);
	extreme->setLPF(1.0f);
	std::vector<StereoSample> extOut(kTotal);
	std::vector<q31_t> extIn(kBlock, 0);
	for (size_t b = 0; b < kBlocks; b++) {
		for (size_t i = 0; i < kBlock; i++) {
			if (b < 40) {
				double ph = 2.0 * M_PI * 440.0 * static_cast<double>(b * kBlock + i) / 44100.0;
				extIn[i] = static_cast<q31_t>(0.5 * std::sin(ph) * 2147483647.0);
			}
			else {
				extIn[i] = 0;
			}
		}
		extreme->process(std::span<q31_t>(extIn), std::span<StereoSample>(extOut.data() + b * kBlock, kBlock));
	}
	double extRms = rmsStereo(extOut);
	assert(std::isfinite(extRms) && extRms > 1e-4 && extRms < 1.0);

	std::cout << "PASS: " << name << " (early=" << midEarly << ", late=" << midLate
	          << ", shortLate=" << shortLate << ", longLate=" << longLate
	          << ", lrDiff=" << lrDiff << ", maxRms=" << extRms << ")\n";
}

static void testShimmerPitchShift() {
	constexpr size_t kBlock = 128;
	constexpr size_t kBlocks = 256;
	constexpr size_t kTotal = kBlock * kBlocks;

	auto runTone = [&](float width) {
		auto r = std::make_unique<deluge::dsp::reverb::Shimmer>();
		r->setRoomSize(0.8f);
		r->setDamping(0.15f);
		r->setWidth(width);
		r->setPanLevels(ONE_Q31 / 2, ONE_Q31 / 2);
		r->setHPF(0.0f);
		r->setLPF(1.0f);
		std::vector<StereoSample> out(kTotal);
		std::vector<q31_t> in(kBlock, 0);
		for (size_t b = 0; b < kBlocks; b++) {
			for (size_t i = 0; i < kBlock; i++) {
				if (b < 80) {
					double ph = 2.0 * M_PI * 440.0 * static_cast<double>(b * kBlock + i) / 44100.0;
					in[i] = static_cast<q31_t>(0.4 * std::sin(ph) * 2147483647.0);
				}
				else {
					in[i] = 0;
				}
			}
			r->process(std::span<q31_t>(in), std::span<StereoSample>(out.data() + b * kBlock, kBlock));
		}
		return out;
	};

	auto dryShim = runTone(0.0f);
	auto heavyShim = runTone(1.0f);
	int zcLow = countZeroCrossingsStereoL(dryShim, kBlock * 120, kBlock * 240);
	int zcHigh = countZeroCrossingsStereoL(heavyShim, kBlock * 120, kBlock * 240);
	assert(zcHigh > zcLow); // octave-up pitch shift raises tail zero-crossing rate
	std::cout << "PASS: testShimmerPitchShift (zcWidth0=" << zcLow << ", zcWidth1=" << zcHigh << ")\n";
}

int main() {
	testLookupSine();
	testKarplusStrong();
	testSuperSaw();
	testPhaseOscs();
	testModalOsc();
	testGranularOsc();

	testReverb<deluge::dsp::reverb::Plate>("Plate");
	testReverb<deluge::dsp::reverb::Shimmer>("Shimmer");
	testReverb<deluge::dsp::reverb::Spring>("Spring");
	testShimmerPitchShift();

	std::cout << "ALL REAL OSCILLATOR & REVERB TESTS PASSED!\n";
	return 0;
}
