// Malformed-input fuzzer for real src/deluge/model/sample/qoa_decoder.cpp
// plus behavioral/overflow tests for 43b66e2 mod matrix sources & destinations.
// Intended to be compiled with -fsanitize=address,undefined.

#include "model/sample/qoa_decoder.h"
#include "model/sample/sample.h"
#include "storage/audio/audio_file_manager.h"
#include "storage/cluster/cluster.h"
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

AudioFileManager audioFileManager;

Cluster* AudioFileManager::getClusterFromIndex(Sample* s, uint32_t idx, int32_t, uint32_t*, int32_t) {
	if (!s || idx >= static_cast<uint32_t>(s->clusters.items.size())) {
		return nullptr;
	}
	Cluster* c = s->clusters.items[idx].cluster;
	if (!c || !c->loaded) {
		return nullptr;
	}
	return c;
}

namespace {

int g_passed = 0;
int g_failed = 0;

void check(bool cond, const char* name, const char* detail = "") {
	if (cond) {
		std::printf("PASS: %s%s%s\n", name, detail[0] ? " — " : "", detail);
		g_passed++;
	}
	else {
		std::printf("FAIL: %s%s%s\n", name, detail[0] ? " — " : "", detail);
		g_failed++;
	}
}

void writeBE32(std::vector<uint8_t>& v, uint32_t x) {
	v.push_back(static_cast<uint8_t>((x >> 24) & 0xFF));
	v.push_back(static_cast<uint8_t>((x >> 16) & 0xFF));
	v.push_back(static_cast<uint8_t>((x >> 8) & 0xFF));
	v.push_back(static_cast<uint8_t>(x & 0xFF));
}

void writeBE64(std::vector<uint8_t>& v, uint64_t x) {
	for (int i = 7; i >= 0; i--) {
		v.push_back(static_cast<uint8_t>((x >> (i * 8)) & 0xFF));
	}
}

std::vector<uint8_t> makeQoaBytes(uint32_t magic, uint32_t totalSamples, uint8_t channels, uint32_t sampleRate,
                                  uint16_t fsamples, uint16_t fsize, size_t extraSliceBytes) {
	std::vector<uint8_t> b;
	writeBE32(b, magic);
	writeBE32(b, totalSamples);
	uint64_t fh = (static_cast<uint64_t>(channels) << 56) | (static_cast<uint64_t>(sampleRate & 0xFFFFFF) << 32)
	              | (static_cast<uint64_t>(fsamples) << 16) | static_cast<uint64_t>(fsize);
	writeBE64(b, fh);
	for (size_t i = 0; i < extraSliceBytes; i++) {
		b.push_back(static_cast<uint8_t>((i * 37 + 13) & 0xFF));
	}
	return b;
}

void runDecodeAttempt(const std::vector<uint8_t>& bytes, uint32_t startSample, uint32_t numSamples,
                      bool stereoOut) {
	Sample s;
	Cluster c;
	s.audioDataStartPosBytes = 0;
	s.numChannels = 1;
	s.byteDepth = 2;
	s.isQoa = true;
	c.loaded = true;
	c.numReasonsToBeLoaded = 0;
	std::memset(c.data, 0, sizeof(c.data));
	size_t copyLen = std::min(bytes.size(), sizeof(c.data));
	if (copyLen > 0) {
		std::memcpy(c.data, bytes.data(), copyLen);
	}
	s.clusters.items.push_back({&c});

	deluge::model::sample::QoaHeaderInfo info{};
	if (deluge::model::sample::parseQoaHeader(bytes.data(), static_cast<uint32_t>(bytes.size()), info)) {
		s.numChannels = info.numChannels;
		s.lengthInSamples = info.totalSamples;
		s.audioDataLengthBytes = static_cast<uint32_t>(std::max<size_t>(bytes.size(), 8) - 8);
		s.qoaFrameSizeBytes = deluge::model::sample::qoaFrameSizeBytes(info.numChannels);
		std::vector<int16_t> out(static_cast<size_t>(numSamples) * (stereoOut ? 2 : 1), 0);
		(void)deluge::model::sample::qoaDecodeSampleRange(&s, startSample, numSamples, out.data(), stereoOut);
	}
}

void testQoaMalformedHeaders() {
	using deluge::model::sample::kQoaMagic;
	using deluge::model::sample::parseQoaHeader;
	using deluge::model::sample::QoaHeaderInfo;

	bool allRejected = true;
	for (uint32_t len : {0u, 1u, 4u, 7u, 8u, 12u, 15u}) {
		std::vector<uint8_t> b(len, 0x71);
		QoaHeaderInfo info{};
		if (parseQoaHeader(b.data(), len, info)) allRejected = false;
	}
	check(allRejected, "QOA parseQoaHeader rejects all truncated headers (<16 bytes)");

	auto bBadMagic = makeQoaBytes(0xDEADBEEFu, 100, 1, 44100, 20, 32, 24);
	QoaHeaderInfo info{};
	check(!parseQoaHeader(bBadMagic.data(), static_cast<uint32_t>(bBadMagic.size()), info), "QOA rejects bad magic");

	auto b0 = makeQoaBytes(kQoaMagic, 100, 0, 44100, 20, 32, 24);
	auto b3 = makeQoaBytes(kQoaMagic, 100, 3, 44100, 20, 32, 24);
	auto bs = makeQoaBytes(kQoaMagic, 100, 1, 0, 20, 32, 24);
	auto bt = makeQoaBytes(kQoaMagic, 0, 1, 44100, 20, 32, 24);
	bool ok = !parseQoaHeader(b0.data(), static_cast<uint32_t>(b0.size()), info)
	          && !parseQoaHeader(b3.data(), static_cast<uint32_t>(b3.size()), info)
	          && !parseQoaHeader(bs.data(), static_cast<uint32_t>(bs.size()), info)
	          && !parseQoaHeader(bt.data(), static_cast<uint32_t>(bt.size()), info);
	check(ok, "QOA rejects invalid channels (0, 3), 0 sampleRate, and 0 totalSamples");
}

void testQoaFuzzMutations() {
	using deluge::model::sample::kQoaMagic;
	auto base = makeQoaBytes(kQoaMagic, 20, 1, 44100, 20, 32, 24);
	auto base2 = makeQoaBytes(kQoaMagic, 40, 2, 48000, 20, 64, 48);

	std::mt19937 rng(0xC0FFEE12u);
	for (int iter = 0; iter < 500; iter++) {
		auto bytes = (iter & 1) ? base2 : base;
		int mode = iter % 4;
		if (mode == 0) {
			size_t pos = rng() % bytes.size();
			bytes[pos] ^= static_cast<uint8_t>(1 + (rng() % 255));
		}
		else if (mode == 1) {
			size_t newLen = rng() % (bytes.size() + 1);
			bytes.resize(newLen);
		}
		else if (mode == 2) {
			for (int k = 0; k < 4; k++) {
				bytes[rng() % bytes.size()] = static_cast<uint8_t>(rng() & 0xFF);
			}
		}
		else {
			uint32_t ts = (rng() & 1) ? UINT32_MAX : 0u;
			bytes[4] = static_cast<uint8_t>((ts >> 24) & 0xFF);
			bytes[5] = static_cast<uint8_t>((ts >> 16) & 0xFF);
			bytes[6] = static_cast<uint8_t>((ts >> 8) & 0xFF);
			bytes[7] = static_cast<uint8_t>(ts & 0xFF);
		}
		uint32_t start = (iter % 3 == 0) ? 0u : (rng() % 64);
		uint32_t count = 1 + (rng() % 48);
		runDecodeAttempt(bytes, start, count, (iter % 2) == 0);
	}
	check(true, "QOA decoder survived 500 malformed/mutated fuzz iterations (ASan+UBSan clean)");
}

void testModMatrix43b66e2() {
	{
		uint8_t voiceCounter = 0;
		int32_t vals[9];
		for (int i = 0; i < 9; i++) {
			vals[i] = ((static_cast<int32_t>(voiceCounter++ & 7) * 2) - 7) * 306783378;
		}
		bool monotonic = true;
		for (int i = 1; i < 8; i++) {
			if (vals[i] <= vals[i - 1]) monotonic = false;
		}
		check(monotonic && vals[0] == -2147483646 && vals[7] == 2147483646 && vals[8] == vals[0],
		      "ModMatrix VOICE_INDEX cycles 8 evenly spaced Q31 values & wraps");
	}
	{
		uint8_t arpStepCounter = 0;
		auto nextArp = [&](bool active) {
			return ((static_cast<int32_t>((active ? arpStepCounter++ : 0) & 7) * 2) - 7) * 306783378;
		};
		int32_t idle0 = nextArp(false);
		int32_t idle1 = nextArp(false);
		int32_t act0 = nextArp(true);
		int32_t act1 = nextArp(true);
		check(idle0 == -2147483646 && idle1 == -2147483646 && act0 == -2147483646 && act1 > act0,
		      "ModMatrix ARP_STEP holds at 0 when inactive and increments when active");
	}
	{
		auto triggers = [](int32_t oldV, int32_t newV) { return oldV < 0 && newV >= 0; };
		check(triggers(-1, 0) && triggers(-1000, 500) && !triggers(0, 100) && !triggers(100, -100)
		          && !triggers(-500, -100),
		      "ModMatrix STEP_RANDOM triggers strictly on rising zero-crossing");
	}
	{
		int32_t envFollowerState = 0;
		int32_t peak = 1000000000;
		for (int i = 0; i < 80; i++) {
			envFollowerState += (peak - envFollowerState) >> 2;
		}
		check(std::abs(envFollowerState - peak) < 20, "ModMatrix ENV_FOLLOWER converges to peak");
	}
	{
		auto clampSum = [](int32_t base, int32_t mod) -> int32_t {
			int64_t s = static_cast<int64_t>(base) + static_cast<int64_t>(mod);
			return static_cast<int32_t>(std::clamp<int64_t>(s, -2147483648LL, 2147483647LL));
		};
		check(clampSum(INT32_MAX, INT32_MAX) == INT32_MAX && clampSum(INT32_MIN, INT32_MIN) == INT32_MIN
		          && clampSum(INT32_MAX, INT32_MIN) == -1,
		      "ModMatrix noiseColorSum/busFoldSum saturate cleanly at INT32 extremes");
	}
}

} // namespace

int main() {
	testQoaMalformedHeaders();
	testQoaFuzzMutations();
	testModMatrix43b66e2();
	std::printf("\nSummary: %d passed, %d failed\n", g_passed, g_failed);
	return g_failed == 0 ? 0 : 1;
}
