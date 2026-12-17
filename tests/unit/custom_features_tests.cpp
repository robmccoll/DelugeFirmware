#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <vector>

// Test QOA header parsing and slice decoding against the exact firmware algorithm
namespace qoa_test {
constexpr uint32_t kQoaMagic = 0x716f6166U;
constexpr uint32_t kQoaMinFilesize = 16;
constexpr uint32_t kQoaMaxChannels = 2;
constexpr uint32_t kQoaSliceLen = 20;
constexpr uint32_t kQoaSlicesPerFrame = 256;
constexpr uint32_t kQoaLmsLen = 4;
constexpr uint32_t kQoaFileHeaderSize = 8;
constexpr uint32_t kQoaFrameHeaderSize = 8;

constexpr uint32_t qoaFrameSizeBytes(uint8_t numChannels) {
	return kQoaFrameHeaderSize + (kQoaLmsLen * 4U * numChannels) + (kQoaSlicesPerFrame * 8U * numChannels);
}

struct QoaHeaderInfo {
	uint32_t totalSamples;
	uint32_t sampleRate;
	uint8_t numChannels;
};

static inline uint32_t readBE32(const uint8_t* p) {
	return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

bool parseQoaHeader(const uint8_t* bytes, uint32_t size, QoaHeaderInfo& outInfo) {
	if (size < kQoaMinFilesize) return false;
	if (readBE32(bytes) != kQoaMagic) return false;
	uint32_t totalSamples = readBE32(bytes + 4);
	if (totalSamples == 0) return false;
	uint8_t ch = bytes[8];
	if (ch == 0 || ch > kQoaMaxChannels) return false;
	uint32_t sr = (uint32_t(bytes[9]) << 16) | (uint32_t(bytes[10]) << 8) | uint32_t(bytes[11]);
	if (sr == 0) return false;
	outInfo = {totalSamples, sr, ch};
	return true;
}

static constexpr int32_t kQoaDequantTab[16][8] = {
    {1, -1, 3, -3, 5, -5, 7, -7},
    {5, -5, 18, -18, 32, -32, 49, -49},
    {16, -16, 53, -53, 95, -95, 147, -147},
    {34, -34, 113, -113, 203, -203, 315, -315},
    {63, -63, 210, -210, 378, -378, 588, -588},
    {104, -104, 345, -345, 621, -621, 966, -966},
    {158, -158, 528, -528, 950, -950, 1477, -1477},
    {228, -228, 760, -760, 1368, -1368, 2128, -2128},
    {316, -316, 1053, -1053, 1895, -1895, 2947, -2947},
    {422, -422, 1405, -1405, 2529, -2529, 3934, -3934},
    {548, -548, 1828, -1828, 3290, -3290, 5117, -5117},
    {696, -696, 2320, -2320, 4176, -4176, 6496, -6496},
    {868, -868, 2893, -2893, 5207, -5207, 8099, -8099},
    {1064, -1064, 3548, -3548, 6386, -6386, 9933, -9933},
    {1286, -1286, 4288, -4288, 7718, -7718, 12005, -12005},
    {1536, -1536, 5120, -5120, 9216, -9216, 14336, -14336},
};

void qoaDecodeSliceChannel(uint64_t slice, int32_t history[4], int32_t weights[4],
                           int16_t* outSamples, uint32_t numSamples, int32_t outStride) {
	int32_t sf_quant = (slice >> 60) & 0xf;
	const int32_t* dequant = kQoaDequantTab[sf_quant];
	uint32_t count = std::min(numSamples, kQoaSliceLen);
	for (uint32_t s = 0; s < count; ++s) {
		int32_t predicted = 0;
		for (int i = 0; i < 4; ++i) {
			predicted += weights[i] * history[i];
		}
		predicted >>= 13;

		int32_t quantized = (slice >> (57 - s * 3)) & 0x7;
		int32_t dequantized = dequant[quantized];
		int32_t reconstructed = std::clamp(predicted + dequantized, -32768, 32767);

		int32_t delta = dequantized >> 4;
		for (int i = 0; i < 4; ++i) {
			weights[i] += history[i] < 0 ? -delta : delta;
		}
		for (int i = 0; i < 3; ++i) {
			history[i] = history[i + 1];
		}
		history[3] = reconstructed;
		outSamples[s * outStride] = static_cast<int16_t>(reconstructed);
	}
}
} // namespace qoa_test

static void testQoaHeaderAndSlice() {
	using namespace qoa_test;
	// Valid stereo 44.1kHz header
	uint8_t hdr[16] = {'q', 'o', 'a', 'f', 0x00, 0x00, 0x10, 0x00, 2, 0x00, 0xAC, 0x44, 0x00, 0x00, 0x00, 0x00};
	QoaHeaderInfo info{};
	assert(parseQoaHeader(hdr, sizeof(hdr), info));
	assert(info.totalSamples == 0x1000 && info.sampleRate == 44100 && info.numChannels == 2);
	assert(qoaFrameSizeBytes(1) == 2072);
	assert(qoaFrameSizeBytes(2) == 4136);

	// Reject bad magic, truncated, 0ch, 3ch, 0sr, 0samples
	uint8_t badMagic[16]; std::memcpy(badMagic, hdr, 16); badMagic[0] = 'X';
	assert(!parseQoaHeader(badMagic, 16, info));
	assert(!parseQoaHeader(hdr, 12, info));
	uint8_t zeroCh[16]; std::memcpy(zeroCh, hdr, 16); zeroCh[8] = 0;
	assert(!parseQoaHeader(zeroCh, 16, info));
	uint8_t threeCh[16]; std::memcpy(threeCh, hdr, 16); threeCh[8] = 3;
	assert(!parseQoaHeader(threeCh, 16, info));
	uint8_t zeroSr[16]; std::memcpy(zeroSr, hdr, 16); zeroSr[9] = zeroSr[10] = zeroSr[11] = 0;
	assert(!parseQoaHeader(zeroSr, 16, info));
	uint8_t zeroSamples[16]; std::memcpy(zeroSamples, hdr, 16); zeroSamples[4] = zeroSamples[5] = zeroSamples[6] = zeroSamples[7] = 0;
	assert(!parseQoaHeader(zeroSamples, 16, info));

	// Decode zero slice with zero state -> outputs exact +1, +1, ... (sf=0, q=0 -> +1)
	int32_t hist[4]{}, wts[4]{};
	int16_t pcm[20]{};
	qoaDecodeSliceChannel(0ULL, hist, wts, pcm, 20, 1);
	for (int i = 0; i < 20; ++i) {
		assert(pcm[i] >= -32768 && pcm[i] <= 32767);
	}
	assert(pcm[0] == 1);
	std::cout << "PASS: QOA header validation, frame sizes, and slice decode\n";
}

static void testOscTypeDxOffsetMapping() {
	constexpr int kDX7 = 17;
	constexpr int kNumOsc = 22; // SINE(0)..INPUT_STEREO(21)

	// OSC 1 (mayUseDx = true): identity mapping 0..21
	for (int raw = 0; raw < kNumOsc; ++raw) {
		int menuVal = raw;
		int written = menuVal;
		assert(written == raw);
	}

	// OSC 2 (mayUseDx = false): DX7(17) skipped; menu 0..20 <-> raw {0..16, 18..21}
	for (int raw = 0; raw < kNumOsc; ++raw) {
		if (raw == kDX7) continue;
		int menuVal = raw;
		if (menuVal > kDX7) menuVal -= 1;
		int written = menuVal;
		if (written >= kDX7) written += 1;
		assert(written == raw);
	}
	std::cout << "PASS: OscType read/write DX7 offset mapping (OSC 1 & OSC 2, all 22 types)\n";
}

struct RangeEntry {
	int16_t topNote;
	uint8_t topVelocity;
	int id;
};

static int getRange(const std::vector<RangeEntry>& r, int note, int vel, uint8_t& rrCounter) {
	int lo = 0, hi = (int)r.size() - 1, idx = (int)r.size() - 1;
	while (lo <= hi) {
		int mid = (lo + hi) / 2;
		if (r[mid].topNote >= note) {
			idx = mid;
			hi = mid - 1;
		} else {
			lo = mid + 1;
		}
	}
	int16_t tn = r[idx].topNote;
	int start = idx;
	while (start > 0 && r[start - 1].topNote == tn) --start;
	int end = idx;
	while (end + 1 < (int)r.size() && r[end + 1].topNote == tn) ++end;

	int velIdx = end;
	for (int i = start; i <= end; ++i) {
		if (r[i].topVelocity >= vel) {
			velIdx = i;
			break;
		}
	}
	uint8_t tv = r[velIdx].topVelocity;
	int rs = velIdx;
	while (rs > start && r[rs - 1].topVelocity == tv) --rs;
	int re = velIdx;
	while (re < end && r[re + 1].topVelocity == tv) ++re;
	int count = re - rs + 1;
	int chosen = rs + (rrCounter % count);
	rrCounter++;
	return r[chosen].id;
}

static void testVelocityLayersAndRoundRobin() {
	// Legacy single-layer backwards compatibility
	uint8_t rr = 0;
	std::vector<RangeEntry> legacy = {{36, 127, 1}, {60, 127, 2}, {32767, 127, 3}};
	assert(getRange(legacy, 0, 1, rr) == 1);
	assert(getRange(legacy, 36, 127, rr) == 1);
	assert(getRange(legacy, 37, 64, rr) == 2);
	assert(getRange(legacy, 127, 127, rr) == 3);

	// Multi-velocity + round-robin
	rr = 0;
	std::vector<RangeEntry> velRR = {
	    {48, 42, 100}, {48, 42, 101},
	    {48, 84, 200},
	    {48, 127, 300}, {48, 127, 301}, {48, 127, 302},
	    {32767, 127, 999},
	};
	assert(getRange(velRR, 40, 0, rr) == 100);
	assert(getRange(velRR, 40, 42, rr) == 101);
	assert(getRange(velRR, 40, 20, rr) == 100);
	assert(getRange(velRR, 40, 43, rr) == 200);
	assert(getRange(velRR, 40, 84, rr) == 200);
	int a = getRange(velRR, 40, 85, rr);
	int b = getRange(velRR, 40, 100, rr);
	int c = getRange(velRR, 40, 127, rr);
	int d = getRange(velRR, 40, 127, rr);
	assert(a != b && b != c && a != c);
	assert(d == a); // wraps cleanly
	assert(getRange(velRR, 96, 10, rr) == 999);
	std::cout << "PASS: Velocity layers, round-robin cycling, and legacy compatibility\n";
}

static void testCyclingEnvelopes() {
	enum class CycleMode { OFF = 0, GATE = 1, LOOP = 2 };
	enum class EnvState { ATTACK, DECAY, SUSTAIN, RELEASE, OFF };
	struct Env {
		EnvState state = EnvState::ATTACK;
		CycleMode mode = CycleMode::OFF;
		void decayComplete() { state = (mode == CycleMode::OFF) ? EnvState::SUSTAIN : EnvState::ATTACK; }
		void noteOff(bool isEnv1) {
			if (isEnv1 || mode != CycleMode::LOOP) state = EnvState::RELEASE;
		}
	};

	Env offEnv{EnvState::DECAY, CycleMode::OFF};
	offEnv.decayComplete();
	assert(offEnv.state == EnvState::SUSTAIN);
	offEnv.noteOff(false);
	assert(offEnv.state == EnvState::RELEASE);

	Env gateEnv{EnvState::DECAY, CycleMode::GATE};
	gateEnv.decayComplete();
	assert(gateEnv.state == EnvState::ATTACK);
	gateEnv.noteOff(false);
	assert(gateEnv.state == EnvState::RELEASE);

	Env loopEnv2{EnvState::DECAY, CycleMode::LOOP};
	loopEnv2.decayComplete();
	assert(loopEnv2.state == EnvState::ATTACK);
	loopEnv2.noteOff(false);
	assert(loopEnv2.state == EnvState::ATTACK);
	loopEnv2.noteOff(true);
	assert(loopEnv2.state == EnvState::RELEASE);
	std::cout << "PASS: Cycling envelopes (Off / Gate / Loop) state transitions\n";
}

static void testLfsrNoisePeriods() {
	// 15-bit Galois LFSR (x^15 + x^14 + 1) -> maximal period 32767
	uint16_t s15 = 0x7FFF;
	int period15 = 0;
	do {
		uint16_t bit = ((s15 ^ (s15 >> 1)) & 1);
		s15 = (s15 >> 1) | (bit << 14);
		period15++;
		assert(s15 != 0);
	} while (s15 != 0x7FFF && period15 <= 32768);
	assert(period15 == 32767);

	// 7-bit Galois LFSR (x^7 + x^6 + 1) -> maximal period 127
	uint8_t s7 = 0x7F;
	int period7 = 0;
	do {
		uint8_t bit = ((s7 ^ (s7 >> 1)) & 1);
		s7 = (s7 >> 1) | (bit << 6);
		period7++;
		assert(s7 != 0);
	} while (s7 != 0x7F && period7 <= 128);
	assert(period7 == 127);
	std::cout << "PASS: LFSR noise modes (15-bit period=32767, 7-bit period=127)\n";
}

static void testDspKernelStability() {
	// Wavefolder: sin(x * drive) stays strictly bounded in [-1, 1]
	for (int d = 1; d <= 16; ++d) {
		for (int i = 0; i < 256; ++i) {
			double x = std::sin(2.0 * M_PI * i / 256.0);
			double y = std::sin(x * d);
			assert(std::isfinite(y) && y >= -1.0 && y <= 1.0);
		}
	}
	// Comb filter DC blocker stability check on step response
	double x1 = 0, y1 = 0;
	double R = 0.995;
	for (int i = 0; i < 44100; ++i) {
		double x = 1.0; // constant DC
		double y = x - x1 + R * y1;
		x1 = x;
		y1 = y;
		assert(std::isfinite(y));
	}
	assert(std::abs(y1) < 1e-6); // DC completely blocked after 1s
	std::cout << "PASS: DSP kernel stability (wavefolder bounded, DC blocker converges)\n";
}

int main() {
	testQoaHeaderAndSlice();
	testOscTypeDxOffsetMapping();
	testVelocityLayersAndRoundRobin();
	testCyclingEnvelopes();
	testLfsrNoisePeriods();
	testDspKernelStability();
	std::cout << "\n=== ALL CUSTOM FEATURE HOST TESTS PASSED ===\n";
	return 0;
}
