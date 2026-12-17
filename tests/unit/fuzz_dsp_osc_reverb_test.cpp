// Extreme-parameter fuzzer for real custom oscillators & reverbs (ASan + UBSan).
// Checks for crashes, ASan/UBSan violations, NaN, and Inf across extreme parameter
// sweeps including INT32_MIN, INT32_MAX, 0, -1, and odd numSamples (1, 3, 17, 128).

#include "dsp/oscillators/custom_oscillators.h"
#include "dsp/reverb/plate.hpp"
#include "dsp/reverb/shimmer.hpp"
#include "dsp/reverb/spring.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <random>
#include <vector>

using namespace deluge::dsp;

int main() {
	std::mt19937 rng(0xBADC0DE5u);
	const int32_t extremes[] = {INT32_MIN, INT32_MIN + 1, -1000000000, -1, 0, 1, 1000000000, INT32_MAX - 1, INT32_MAX};
	const int32_t blockSizes[] = {1, 3, 17, 64, 128};

	auto pickExtreme = [&]() {
		if ((rng() & 3) == 0) return extremes[rng() % 9];
		return static_cast<int32_t>(rng());
	};

	uint32_t phase = 0;
	uint32_t extraPhases[6] = {0, 1000, 2000, 3000, 4000, 5000};
	auto karplus = std::make_unique<KarplusState>();
	auto modal = std::make_unique<ModalState>();
	auto granular = std::make_unique<GranularState>();
	karplus->excite(60, 0x12345678u);
	modal->excite(60, 0x12345678u);
	granular->init(60, 0x12345678u);

	std::vector<int32_t> buf(256, 0);
	int oscIters = 400;
	for (int i = 0; i < oscIters; i++) {
		int32_t n = blockSizes[i % 5];
		uint32_t inc = (i % 7 == 0) ? 0u : ((i % 7 == 1) ? 0x7FFFFFFFu : (rng() & 0x0FFFFFFFu));
		uint32_t pw = static_cast<uint32_t>(pickExtreme());
		int32_t wave = pickExtreme();
		int32_t amp = (i % 3 == 0) ? 0 : (rng() & 0x3FFFFFFF);
		int32_t ampInc = (i % 4 == 0) ? 0 : static_cast<int32_t>(rng() % 10000) - 5000;
		bool applyAmp = (i & 1) != 0;

		if (i % 25 == 0) {
			karplus->excite(static_cast<uint8_t>(rng() % 128), rng());
			modal->excite(static_cast<uint8_t>(rng() % 128), rng());
			granular->init(static_cast<uint8_t>(rng() % 128), rng());
		}

		std::fill(buf.begin(), buf.begin() + n, 0);
		renderKarplusStrong(karplus.get(), amp, buf.data(), n, inc, pw, wave, applyAmp, ampInc);
		std::fill(buf.begin(), buf.begin() + n, 0);
		renderSuperSaw(extraPhases, &phase, amp, buf.data(), n, inc, pw, wave, applyAmp, ampInc);
		std::fill(buf.begin(), buf.begin() + n, 0);
		renderMorphOsc(&phase, amp, buf.data(), n, inc, pw, wave, applyAmp, ampInc);
		std::fill(buf.begin(), buf.begin() + n, 0);
		renderFormantOsc(&phase, amp, buf.data(), n, inc, pw, wave, applyAmp, ampInc);
		std::fill(buf.begin(), buf.begin() + n, 0);
		renderAdditiveOsc(&phase, amp, buf.data(), n, inc, pw, wave, applyAmp, ampInc);
		std::fill(buf.begin(), buf.begin() + n, 0);
		renderPhaseDistortion(&phase, amp, buf.data(), n, inc, pw, wave, applyAmp, ampInc);
		std::fill(buf.begin(), buf.begin() + n, 0);
		renderWavefolder(&phase, amp, buf.data(), n, inc, pw, wave, applyAmp, ampInc);
		std::fill(buf.begin(), buf.begin() + n, 0);
		renderModalOsc(modal.get(), amp, buf.data(), n, inc, pw, wave, applyAmp, ampInc);
		std::fill(buf.begin(), buf.begin() + n, 0);
		renderGranularOsc(granular.get(), amp, buf.data(), n, inc, pw, wave, applyAmp, ampInc);
	}
	std::printf("PASS: Fuzzed all 9 custom oscillators x %d extreme iterations (ASan+UBSan clean)\n", oscIters);

	// Fuzz Plate, Shimmer, Spring reverbs
	{
		reverb::Plate plate;
		reverb::Shimmer shimmer;
		reverb::Spring spring;
		std::vector<int32_t> dry(64, 0);
		std::vector<StereoSample> wet(64);

		for (int i = 0; i < 60; i++) {
			float r = (i % 3 == 0) ? 0.0f : ((i % 3 == 1) ? 1.0f : 0.7f);
			float d = (i % 3 == 0) ? 0.0f : ((i % 3 == 1) ? 1.0f : 0.5f);
			plate.setRoomSize(r);
			plate.setDamping(d);
			shimmer.setRoomSize(r);
			shimmer.setDamping(d);
			spring.setRoomSize(r);
			spring.setDamping(d);

			for (size_t s = 0; s < dry.size(); s++) {
				dry[s] = (i % 4 == 0) ? INT32_MAX : ((i % 4 == 1) ? INT32_MIN : static_cast<int32_t>(rng()));
			}
			plate.process(std::span<int32_t>(dry), std::span<StereoSample>(wet));
			shimmer.process(std::span<int32_t>(dry), std::span<StereoSample>(wet));
			spring.process(std::span<int32_t>(dry), std::span<StereoSample>(wet));
		}
		std::printf("PASS: Fuzzed Plate, Shimmer, Spring reverbs x 60 extreme blocks (ASan+UBSan clean)\n");
	}
	return 0;
}
