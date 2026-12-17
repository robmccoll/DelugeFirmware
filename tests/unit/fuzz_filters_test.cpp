// Extreme-parameter ASan+UBSan fuzzer for real CombFilter, MorphFilter, MS20Filter, and NoiseGate.
#include "dsp/filter/comb.h"
#include "dsp/filter/morph.h"
#include "dsp/filter/ms20.h"
#include "dsp/gate/noise_gate.h"
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <random>
#include <span>
#include <vector>

using deluge::dsp::NoiseGate;
using deluge::dsp::filter::CombFilter;
using deluge::dsp::filter::MorphFilter;
using deluge::dsp::filter::MS20Filter;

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

int main() {
	std::mt19937 rng(0xF117E255u);
	const int32_t extremes[] = {INT32_MIN, INT32_MIN + 1, -1000000000, -1, 0, 1, 1000000000, INT32_MAX - 1, INT32_MAX};
	const int32_t blockSizes[] = {1, 3, 17, 64, 128};
	auto pickExtreme = [&]() {
		if ((rng() & 3) == 0) return extremes[rng() % 9];
		return static_cast<int32_t>(rng());
	};

	CombFilter comb;
	MorphFilter morph;
	MS20Filter ms20;
	NoiseGate gate;

	std::vector<q31_t> mono(128, 0);
	std::vector<q31_t> stereo(256, 0);
	std::vector<StereoSample> gateBuf(128);

	const FilterMode modes[] = {FilterMode::OFF, FilterMode::TRANSISTOR_12DB, FilterMode::TRANSISTOR_24DB,
	                            FilterMode::SVF_BAND, FilterMode::SVF_NOTCH, FilterMode::HPLADDER};

	for (int i = 0; i < 400; i++) {
		int32_t n = blockSizes[i % 5];
		q31_t freq = (i % 5 == 0) ? 0 : ((i % 5 == 1) ? (ONE_Q31 >> 5) : static_cast<q31_t>(rng() % (ONE_Q31 >> 5)));
		q31_t res = pickExtreme();
		q31_t lpfMorph = pickExtreme();
		q31_t hpfMorph = pickExtreme();
		FilterMode lm = modes[rng() % 6];
		FilterMode hm = modes[rng() % 6];

		for (int s = 0; s < n; s++) {
			mono[s] = pickExtreme();
			stereo[s * 2] = pickExtreme();
			stereo[s * 2 + 1] = pickExtreme();
			gateBuf[s] = {pickExtreme(), pickExtreme()};
		}

		comb.configure(freq, res, lm, lpfMorph, hpfMorph);
		comb.doFilter(mono.data(), mono.data() + n, 1);
		comb.doFilterStereo(stereo.data(), stereo.data() + n * 2);

		morph.configure(freq, res, lm, lpfMorph, hpfMorph);
		morph.doFilter(mono.data(), mono.data() + n, 1);
		morph.doFilterStereo(stereo.data(), stereo.data() + n * 2);

		ms20.configure(freq, res, lm, lpfMorph, hpfMorph);
		ms20.doFilter(mono.data(), mono.data() + n, 1);
		ms20.doFilterStereo(stereo.data(), stereo.data() + n * 2);

		gate.process(std::span<StereoSample>(gateBuf.data(), static_cast<size_t>(n)));
	}

	std::printf("PASS: Fuzzed CombFilter, MorphFilter, MS20Filter, NoiseGate x 400 extreme iterations (ASan+UBSan clean)\n");
	return 0;
}
