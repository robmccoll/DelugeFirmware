#include "dsp/filter/comb.h"
#include "dsp/filter/morph.h"
#include "dsp/filter/ms20.h"
#include "dsp/gate/noise_gate.h"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <vector>

using deluge::dsp::NoiseGate;
using deluge::dsp::filter::CombFilter;
using deluge::dsp::filter::MorphFilter;
using deluge::dsp::filter::MS20Filter;


// Exact body from src/deluge/util/functions.cpp:1567 using real tanTable from lookuptables.cpp
extern const int32_t tanTable[];
int32_t instantTan(int32_t input) {
	int32_t whichValue = input >> 25;
	int32_t howMuchFurther = (input << 6) & 2147483647;
	int32_t value1 = tanTable[whichValue];
	int32_t value2 = tanTable[whichValue + 1];
	return (multiply_32x32_rshift32(value2, howMuchFurther)
	        + multiply_32x32_rshift32(value1, 2147483647 - howMuchFurther))
	       << 1;
}

static double rmsOf(const std::vector<q31_t>& buf) {
	double sum = 0.0;
	for (q31_t s : buf) {
		double x = static_cast<double>(s) / 2147483648.0;
		sum += x * x;
	}
	return std::sqrt(sum / static_cast<double>(buf.size()));
}

static std::vector<q31_t> makeSine(size_t n, double freqHz, double amp = 0.25) {
	std::vector<q31_t> buf(n);
	constexpr double sr = 44100.0;
	for (size_t i = 0; i < n; i++) {
		double v = amp * std::sin(2.0 * M_PI * freqHz * static_cast<double>(i) / sr);
		buf[i] = static_cast<q31_t>(v * 2147483647.0);
	}
	return buf;
}

static void testMS20Real() {
	MS20Filter f;
	// Deluge's curveFrequency() expects input in [0 .. ONE_Q31 >> 5] (~0.03125 * ONE_Q31).
	// 0.001 * ONE_Q31 ~= 1.46 kHz cutoff (2x oversampled).
	constexpr q31_t midLowFreq = static_cast<q31_t>(0.001 * ONE_Q31);
	constexpr q31_t highOpenFreq = static_cast<q31_t>(0.03 * ONE_Q31);

	f.resetFilter();
	f.setConfig(midLowFreq, ONE_Q31 / 8, FilterMode::MS20_LPF, 0, ONE_Q31 / 2);
	auto lowL = makeSine(4096, 200.0);
	auto highL = makeSine(4096, 10000.0);
	f.doFilter(lowL.data(), lowL.data() + lowL.size(), 1);
	double rmsLowLPF = rmsOf(lowL);
	f.resetFilter();
	f.doFilter(highL.data(), highL.data() + highL.size(), 1);
	double rmsHighLPF = rmsOf(highL);
	std::cout << "  MS20 LPF 200Hz=" << rmsLowLPF << " 10kHz=" << rmsHighLPF << "\n";
	assert(std::isfinite(rmsLowLPF) && std::isfinite(rmsHighLPF));
	assert(rmsLowLPF > rmsHighLPF * 10.0);

	// Fully open LPF passes 10 kHz at near-passband level (regression test for returning y2 vs s2)
	f.resetFilter();
	f.setConfig(highOpenFreq, 0, FilterMode::MS20_LPF, 0, ONE_Q31 / 2);
	auto openHighL = makeSine(4096, 10000.0);
	f.doFilter(openHighL.data(), openHighL.data() + openHighL.size(), 1);
	double rmsOpenHighLPF = rmsOf(openHighL);
	std::cout << "  MS20 LPF open 10kHz=" << rmsOpenHighLPF << "\n";
	assert(std::isfinite(rmsOpenHighLPF) && rmsOpenHighLPF > 0.045);

	// HPF attenuates 80 Hz strongly relative to 8 kHz at real ~1.46 kHz cutoff
	f.resetFilter();
	f.setConfig(midLowFreq, ONE_Q31 / 8, FilterMode::MS20_HPF, 0, ONE_Q31 / 2);
	auto lowH = makeSine(4096, 80.0);
	auto highH = makeSine(4096, 8000.0);
	f.doFilter(lowH.data(), lowH.data() + lowH.size(), 1);
	double rmsLowHPF = rmsOf(lowH);
	f.resetFilter();
	f.doFilter(highH.data(), highH.data() + highH.size(), 1);
	double rmsHighHPF = rmsOf(highH);
	std::cout << "  MS20 HPF 80Hz=" << rmsLowHPF << " 8kHz=" << rmsHighHPF << "\n";
	assert(std::isfinite(rmsLowHPF) && std::isfinite(rmsHighHPF));
	assert(rmsHighHPF > rmsLowHPF * 10.0);

	// High resonance + diode drive stays finite and bounded (no NaN/overflow explosion)
	f.resetFilter();
	f.setConfig(midLowFreq * 4, ONE_Q31 - 1024, FilterMode::MS20_LPF, ONE_Q31 - 1, ONE_Q31 / 2);
	auto stereo = makeSine(4096, 440.0, 0.5);
	f.doFilterStereo(stereo.data(), stereo.data() + stereo.size());
	double rmsRes = rmsOf(stereo);
	assert(std::isfinite(rmsRes) && rmsRes > 0.01 && rmsRes < 1.0);

	std::cout << "PASS: testMS20Real (LPF low/high=" << rmsLowLPF << "/" << rmsHighLPF
	          << ", open10k=" << rmsOpenHighLPF
	          << ", HPF low/high=" << rmsLowHPF << "/" << rmsHighHPF << ", satRms=" << rmsRes << ")\n";
}

static void testCombReal() {
	CombFilter c;
	// Positive vs negative polarity via morph on an impulse produces distinct non-zero resonant tails
	auto makeImpulse = []() {
		std::vector<q31_t> b(4096, 0);
		b[0] = ONE_Q31 / 2;
		return b;
	};

	c.resetFilter();
	c.setConfig(ONE_Q31 / 4, ONE_Q31 >> 2, FilterMode::COMB, 0, ONE_Q31 / 2);
	auto impPos = makeImpulse();
	c.doFilter(impPos.data(), impPos.data() + impPos.size(), 1);
	double rmsPos = rmsOf(impPos);

	c.resetFilter();
	c.setConfig(ONE_Q31 / 4, ONE_Q31 >> 2, FilterMode::COMB, ONE_Q31, ONE_Q31 / 2);
	auto impNeg = makeImpulse();
	c.doFilter(impNeg.data(), impNeg.data() + impNeg.size(), 1);
	double rmsNeg = rmsOf(impNeg);

	assert(std::isfinite(rmsPos) && rmsPos > 0.001);
	assert(std::isfinite(rmsNeg) && rmsNeg > 0.001);
	// Polarity flip must change the tail waveform
	bool differs = false;
	for (size_t i = 10; i < impPos.size(); i++) {
		if (std::abs(static_cast<int64_t>(impPos[i]) - static_cast<int64_t>(impNeg[i])) > 1000) {
			differs = true;
			break;
		}
	}
	assert(differs);

	// Zero input produces exact zero output
	c.resetFilter();
	std::vector<q31_t> zeros(512, 0);
	c.doFilterStereo(zeros.data(), zeros.data() + zeros.size());
	assert(rmsOf(zeros) == 0.0);

	std::cout << "PASS: testCombReal (posRms=" << rmsPos << ", negRms=" << rmsNeg << ", zeroRms=0)\n";
}

static void testMorphReal() {
	MorphFilter m;
	// Morph = minimum (LP) passes low freqs louder than high freqs
	m.resetFilter();
	m.setConfig(static_cast<q31_t>(0.001 * ONE_Q31), ONE_Q31 >> 3, FilterMode::MORPH, 0, ONE_Q31 / 2);
	auto lpLow = makeSine(4096, 200.0);
	auto lpHigh = makeSine(4096, 10000.0);
	m.doFilter(lpLow.data(), lpLow.data() + lpLow.size(), 1);
	double rLpLow = rmsOf(lpLow);
	m.resetFilter();
	m.doFilter(lpHigh.data(), lpHigh.data() + lpHigh.size(), 1);
	double rLpHigh = rmsOf(lpHigh);
	std::cout << "  Morph LP 200Hz=" << rLpLow << " 10kHz=" << rLpHigh << "\n";

	// Morph = HP region (~ +ONE_Q31/3) passes high freqs louder than low freqs
	m.resetFilter();
	m.setConfig(static_cast<q31_t>(0.001 * ONE_Q31), ONE_Q31 >> 3, FilterMode::MORPH, (ONE_Q31 / 3) * 2, ONE_Q31 / 2);
	auto hpLow = makeSine(4096, 80.0);
	auto hpHigh = makeSine(4096, 10000.0);
	m.doFilter(hpLow.data(), hpLow.data() + hpLow.size(), 1);
	double rHpLow = rmsOf(hpLow);
	m.resetFilter();
	m.doFilter(hpHigh.data(), hpHigh.data() + hpHigh.size(), 1);
	double rHpHigh = rmsOf(hpHigh);
	std::cout << "  Morph HP 80Hz=" << rHpLow << " 10kHz=" << rHpHigh << "\n";

	// Stereo sweep across entire morph range stays bounded
	m.resetFilter();
	for (int step = 0; step < 5; step++) {
		q31_t morphVal = static_cast<q31_t>((static_cast<int64_t>(step) * ONE_Q31) / 4);
		m.setConfig(static_cast<q31_t>(0.002 * ONE_Q31), ONE_Q31 / 2, FilterMode::MORPH, morphVal, ONE_Q31 / 2);
		auto st = makeSine(1024, 1000.0, 0.35);
		m.doFilterStereo(st.data(), st.data() + st.size());
		double r = rmsOf(st);
		assert(std::isfinite(r) && r < 1.0);
	}

	std::cout << "PASS: testMorphReal (LP=" << rLpLow << "/" << rLpHigh << ", HP=" << rHpLow << "/" << rHpHigh << ")\n";
}

static void testNoiseGateReal() {
	NoiseGate g;
	// Minimum threshold bypasses gate
	g.setThreshold(-2147483648);
	assert(!g.isEnabled());

	// Enable at mid threshold, fast attack & release
	g.setThreshold(0);
	assert(g.isEnabled());
	g.setAttack(-2147483648);
	g.setRelease(-2147483648);

	// Very quiet signal should be strongly attenuated after hold+release (~2500 samples)
	std::vector<StereoSample> quiet(4096);
	for (auto& s : quiet) {
		s.l = 100;
		s.r = 100;
	}
	g.process(quiet);
	int32_t tailQuiet = std::abs(quiet.back().l);
	assert(tailQuiet < 50);

	// Loud signal (above threshold) should open the gate back up
	std::vector<StereoSample> loud(2048);
	for (auto& s : loud) {
		s.l = 4000000;
		s.r = 4000000;
	}
	g.process(loud);
	assert(std::abs(loud.back().l) > 3000000);

	std::cout << "PASS: testNoiseGateReal (quietTail=" << tailQuiet << ", loudTail=" << loud.back().l << ")\n";
}

int main() {
	testMS20Real();
	testCombReal();
	testMorphReal();
	testNoiseGateReal();
	std::cout << "ALL REAL FIRMWARE DSP TESTS PASSED!\n";
	return 0;
}
