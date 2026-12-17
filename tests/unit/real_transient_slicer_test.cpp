#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <vector>

#include "deluge/dsp/transient_slicer.h"

using namespace deluge::dsp::slicer;

static void addKick(std::vector<int16_t>& buf, int start, int sr = 44100, float amp = 0.85f) {
	int len = sr / 6;
	float ph = 0.0f;
	for (int i = 0; i < len && start + i < static_cast<int>(buf.size()); i++) {
		float t = static_cast<float>(i) / sr;
		float f = 52.0f + 140.0f * std::exp(-t * 38.0f);
		ph += f / sr;
		float env = std::exp(-t * 14.0f) * std::min(1.0f, t * 1000.0f);
		float s = std::sin(ph * 6.2831853f) * env * amp;
		buf[start + i] = static_cast<int16_t>(std::clamp(static_cast<float>(buf[start + i]) / 32768.0f + s, -0.99f, 0.99f) * 32767.0f);
	}
}

static void addSnare(std::vector<int16_t>& buf, int start, uint32_t& rng, int sr = 44100, float amp = 0.75f) {
	int len = sr / 8;
	for (int i = 0; i < len && start + i < static_cast<int>(buf.size()); i++) {
		rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
		float n = (static_cast<float>(rng & 0xFFFFu) / 32768.0f) - 1.0f;
		float t = static_cast<float>(i) / sr;
		float env = std::exp(-t * 22.0f) * std::min(1.0f, t * 1500.0f);
		float s = n * env * amp;
		buf[start + i] = static_cast<int16_t>(std::clamp(static_cast<float>(buf[start + i]) / 32768.0f + s, -0.99f, 0.99f) * 32767.0f);
	}
}

static void testSyntheticHits() {
	constexpr int sr = 44100;
	std::vector<int16_t> buf(sr * 2, 0);
	uint32_t rng = 0x12345678u;
	const int expected[] = {0, 11025, 22050, 33075, 44100, 55125, 66150, 77175}; // 8 quarter-sec hits
	for (int idx = 0; idx < 8; idx++) {
		if (idx % 2 == 0) addKick(buf, expected[idx], sr, 0.9f);
		else addSnare(buf, expected[idx], rng, sr, 0.8f);
	}

	int32_t slices[64]{};
	Config cfg{};
	cfg.sensitivity = 0.55f;
	cfg.minGapMs = 60.0f;
	int32_t n = detectTransients(buf.data(), static_cast<int32_t>(buf.size()), 1, cfg, slices, 64);
	assert(n == 8);
	for (int i = 0; i < 8; i++) {
		int diff = std::abs(slices[i] - expected[i]);
		assert(diff < 400); // within ~9 ms of true onset
	}
	std::printf("SYNTH HITS OK: detected=%d/8, maxOffsetMs<9.0\n", n);
}

static void testSilenceAndDebounce() {
	std::vector<int16_t> sil(44100, 0);
	int32_t slices[64]{};
	Config cfg{};
	assert(detectTransients(sil.data(), 44100, 1, cfg, slices, 64) == 1);
	assert(slices[0] == 0);

	// Double flam 15 ms apart should debounce into 1 slice when minGapMs=60
	std::vector<int16_t> flam(22050, 0);
	uint32_t rng = 0xABCDEF01u;
	addSnare(flam, 2205, rng, 44100, 0.8f);
	addSnare(flam, 2205 + 661, rng, 44100, 0.85f);
	cfg.minGapMs = 60.0f;
	int32_t nf = detectTransients(flam.data(), static_cast<int32_t>(flam.size()), 1, cfg, slices, 64);
	assert(nf <= 2); // index 0 + debounced flam hit
	std::printf("SILENCE+DEBOUNCE OK: silence=1 flamSlices=%d\n", nf);
}

static void testSensitivityMonotonicAndFuzz() {
	constexpr int sr = 44100;
	std::vector<int16_t> buf(sr * 2, 0);
	uint32_t rng = 0x55AA55AAu;
	for (int i = 0; i < 16; i++) {
		float amp = (i % 4 == 0) ? 0.95f : (i % 2 == 0) ? 0.45f : 0.16f;
		addSnare(buf, i * 5512, rng, sr, amp);
	}
	int32_t slices[64]{};
	Config cLo{0.05f, 50.0f, 64, sr};
	Config cHi{0.95f, 50.0f, 64, sr};
	int32_t nLo = detectTransients(buf.data(), static_cast<int32_t>(buf.size()), 1, cLo, slices, 64);
	int32_t nHi = detectTransients(buf.data(), static_cast<int32_t>(buf.size()), 1, cHi, slices, 64);
	assert(nHi >= nLo);

	// Null / zero / extreme fuzz
	assert(detectTransients(nullptr, 0, 0, cLo, nullptr, 0) == 0);
	std::vector<int16_t> ext(4096);
	for (int i = 0; i < 4096; i++) {
		rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
		ext[i] = static_cast<int16_t>(rng);
	}
	Config cNan{std::numeric_limits<float>::quiet_NaN(), -5.0f, 16, 0};
	int32_t nExt = detectTransients(ext.data(), 2048, 2, cNan, slices, 16);
	assert(nExt >= 1 && nExt <= 16);
	std::printf("SENSITIVITY+FUZZ OK: nLo=%d <= nHi=%d fuzz=%d/16\n", nLo, nHi, nExt);
}

int main() {
	testSyntheticHits();
	testSilenceAndDebounce();
	testSensitivityMonotonicAndFuzz();
	std::printf("ALL TRANSIENT SLICER TESTS PASSED\n");
	return 0;
}
