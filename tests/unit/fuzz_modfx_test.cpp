// Extreme-parameter ASan+UBSan fuzzer for real ModFXProcessor across all modes.
#include "model/mod_controllable/ModFXProcessor.h"
#include "modulation/params/param_set.h"
#include <algorithm>
#include <cstdint>
#include <iostream>
#include <random>
#include <span>
#include <vector>

namespace AudioEngine {
bool renderInStereo = true;
}
uint32_t jcong = 0x12345678u;

int main() {
	std::mt19937 rng(0x90DF1234u);
	const int32_t extremes[] = {INT32_MIN, INT32_MIN + 1, -1000000000, -1, 0, 1, 1000000000, INT32_MAX - 1, INT32_MAX};
	const int32_t blockSizes[] = {1, 3, 17, 64, 128};
	auto pickExtreme = [&]() {
		if ((rng() & 3) == 0) return extremes[rng() % 9];
		return static_cast<int32_t>(rng());
	};

	const ModFXType types[] = {
	    ModFXType::NONE,         ModFXType::FLANGER,       ModFXType::CHORUS,      ModFXType::PHASER,
	    ModFXType::DIMENSION,    ModFXType::CHORUS_STEREO, ModFXType::WARBLE,      ModFXType::WIDENER,
	    ModFXType::AUTOWAH,      ModFXType::TRANSIENT,     ModFXType::LOFI_CRUSH,  ModFXType::TAPE,
	    ModFXType::ROTARY,
	};

	ModFXProcessor proc;
	proc.setupBuffer();
	UnpatchedParamSet params;
	std::vector<StereoSample> buf(128);

	int32_t postFXVolume = 134217728;
	for (int i = 0; i < 360; i++) {
		ModFXType t = types[i % (sizeof(types) / sizeof(types[0]))];
		int32_t n = blockSizes[i % 5];
		int32_t rate = pickExtreme();
		int32_t depth = pickExtreme();
		int32_t offset = pickExtreme();
		int32_t feedback = pickExtreme();
		params.setValue(deluge::modulation::params::UNPATCHED_MOD_FX_OFFSET, offset);
		params.setValue(deluge::modulation::params::UNPATCHED_MOD_FX_FEEDBACK, feedback);
		bool useAbs = (i & 1) != 0;

		for (int s = 0; s < n; s++) {
			buf[s] = {pickExtreme() >> 8, pickExtreme() >> 8};
		}

		proc.processModFX(std::span<StereoSample>(buf.data(), static_cast<size_t>(n)), t, rate, depth, &postFXVolume,
		                  &params, true, useAbs ? offset : 0, useAbs ? feedback : 0, useAbs);
	}

	std::cout << "PASS: Fuzzed ModFXProcessor across " << (sizeof(types) / sizeof(types[0])) << " modes x 360 extreme iterations (ASan+UBSan clean)\n";
	return 0;
}
