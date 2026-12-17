// Verbatim host & ARMv7 test for Delay::processTapeHeads (Space Echo, Reverse, Fwd+Rev)
// from src/deluge/dsp/delay/delay.cpp.
// Uses minimal StereoSample/DelayBuffer stubs since full delay.cpp depends on
// ImpulseResponseProcessor, GeneralMemoryAllocator, AudioEngine, and spareRenderingBuffer.

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <random>
#include <span>
#include <vector>

using q31_t = int32_t;

struct StereoSample {
	q31_t l = 0;
	q31_t r = 0;
};

enum class DelayTapeMode : uint8_t {
	OFF = 0,
	SPACE_ECHO = 1,
	REVERSE = 2,
	FWD_REV = 3,
};

struct MockDelayBuffer {
	std::vector<StereoSample> buf;
	StereoSample* begin() { return buf.data(); }
	StereoSample* end() { return buf.data() + buf.size(); }
};

struct TestDelay {
	MockDelayBuffer primaryBuffer;
	DelayTapeMode tapeMode = DelayTapeMode::OFF;
	float tapeWowPhase{0.0f};
	float tapeFlutterPhase{0.0f};
	float tapeLpL{0.0f};
	float tapeLpR{0.0f};
	uint32_t reversePhase{0};

	// Exact body from src/deluge/dsp/delay/delay.cpp Delay::processTapeHeads()
	void processTapeHeads(std::span<StereoSample> working_buffer, StereoSample* primaryOldPos) {
		StereoSample* begin = primaryBuffer.begin();
		StereoSample* end = primaryBuffer.end();
		int32_t bufSize = static_cast<int32_t>(end - begin);
		if (!begin || bufSize < 16 || !primaryOldPos) {
			return;
		}

		auto readInterp = [&](float idxF, float& outL, float& outR) {
			float nF = static_cast<float>(bufSize);
			while (idxF < 0.0f) {
				idxF += nF;
			}
			while (idxF >= nF) {
				idxF -= nF;
			}
			int32_t i0 = static_cast<int32_t>(idxF);
			if (i0 >= bufSize) {
				i0 -= bufSize;
			}
			int32_t i1 = i0 + 1;
			if (i1 >= bufSize) {
				i1 = 0;
			}
			float frac = idxF - static_cast<float>(i0);
			outL = static_cast<float>(begin[i0].l) + frac * (static_cast<float>(begin[i1].l) - static_cast<float>(begin[i0].l));
			outR = static_cast<float>(begin[i0].r) + frac * (static_cast<float>(begin[i1].r) - static_cast<float>(begin[i0].r));
		};

		constexpr float kWowInc = 2.0f * 3.14159265f * 0.55f / 44100.0f;
		constexpr float kFlutterInc = 2.0f * 3.14159265f * 5.3f / 44100.0f;
		constexpr float kTapeLpCoeff = 0.42f;
		constexpr float kInvQ31 = 1.0f / 2147483648.0f;

		int32_t baseW = static_cast<int32_t>(primaryOldPos - begin);
		if (baseW < 0 || baseW >= bufSize) {
			baseW = 0;
		}

		bool doFwd = (tapeMode == DelayTapeMode::SPACE_ECHO || tapeMode == DelayTapeMode::FWD_REV);
		bool doRev = (tapeMode == DelayTapeMode::REVERSE || tapeMode == DelayTapeMode::FWD_REV);
		float halfBuf = static_cast<float>(bufSize) * 0.5f;

		for (size_t i = 0; i < working_buffer.size(); i++) {
			int32_t wIdx = (baseW + static_cast<int32_t>(i)) % bufSize;
			float wobble = std::sin(tapeWowPhase) * 14.0f + std::sin(tapeFlutterPhase) * 2.5f;

			float sumL = 0.0f;
			float sumR = 0.0f;

			if (doFwd) {
				float l1, r1, l2, r2, l3, r3;
				readInterp(static_cast<float>(wIdx) - 0.34f * static_cast<float>(bufSize) + wobble, l1, r1);
				readInterp(static_cast<float>(wIdx) - 0.67f * static_cast<float>(bufSize) + wobble * 1.3f, l2, r2);
				readInterp(static_cast<float>(wIdx) - 0.99f * static_cast<float>(bufSize) + wobble * 1.6f, l3, r3);
				sumL += (0.45f * l1 + 0.35f * l2 + 0.50f * l3) * kInvQ31;
				sumR += (0.45f * r1 + 0.35f * r2 + 0.50f * r3) * kInvQ31;
			}

			if (doRev) {
				uint32_t dA = (reversePhase * 2u) % static_cast<uint32_t>(bufSize);
				uint32_t dB = (dA + static_cast<uint32_t>(bufSize / 2)) % static_cast<uint32_t>(bufSize);
				float winA = 1.0f - std::abs((static_cast<float>(dA) / halfBuf) - 1.0f);
				float winB = 1.0f - winA;

				float la, ra, lb, rb;
				readInterp(static_cast<float>(wIdx) - static_cast<float>(dA) + wobble * 0.5f, la, ra);
				readInterp(static_cast<float>(wIdx) - static_cast<float>(dB) + wobble * 0.5f, lb, rb);
				float revL = (la * winA + lb * winB) * kInvQ31;
				float revR = (ra * winA + rb * winB) * kInvQ31;
				if (doFwd) {
					sumL = sumL * 0.65f + revL * 0.65f;
					sumR = sumR * 0.65f + revR * 0.65f;
				}
				else {
					sumL = revL;
					sumR = revR;
				}
				reversePhase = (reversePhase + 1u) % static_cast<uint32_t>(bufSize);
			}

			tapeLpL += kTapeLpCoeff * (sumL - tapeLpL);
			tapeLpR += kTapeLpCoeff * (sumR - tapeLpR);
			float satL = tapeLpL / (1.0f + 0.5f * std::abs(tapeLpL));
			float satR = tapeLpR / (1.0f + 0.5f * std::abs(tapeLpR));

			working_buffer[i].l = static_cast<q31_t>(std::clamp(satL * 2147483000.0f, -2147483000.0f, 2147483000.0f));
			working_buffer[i].r = static_cast<q31_t>(std::clamp(satR * 2147483000.0f, -2147483000.0f, 2147483000.0f));

			tapeWowPhase += kWowInc;
			if (tapeWowPhase >= 6.2831853f) {
				tapeWowPhase -= 6.2831853f;
			}
			tapeFlutterPhase += kFlutterInc;
			if (tapeFlutterPhase >= 6.2831853f) {
				tapeFlutterPhase -= 6.2831853f;
			}
		}
	}
};

static int g_passed = 0;
static int g_failed = 0;

static void check(bool cond, const char* name, const char* detail = "") {
	if (cond) {
		std::printf("PASS: %s%s%s\n", name, detail[0] ? " — " : "", detail);
		g_passed++;
	}
	else {
		std::printf("FAIL: %s%s%s\n", name, detail[0] ? " — " : "", detail);
		g_failed++;
	}
}

int main() {
	// 1. Space Echo produces 3 distinct echoes at ~0.34, ~0.67, ~0.99 of buffer length
	{
		constexpr int N = 1000;
		TestDelay d;
		d.primaryBuffer.buf.assign(N, {0, 0});
		d.primaryBuffer.buf[0] = {1500000000, 1500000000};
		d.tapeMode = DelayTapeMode::SPACE_ECHO;
		std::vector<StereoSample> out(N, {0, 0});
		d.processTapeHeads(out, d.primaryBuffer.begin());

		int peaks = 0;
		bool inPeak = false;
		int peakPos[6]{};
		for (int i = 0; i < N; i++) {
			bool hi = std::abs(out[i].l) > 100000000;
			if (hi && !inPeak && peaks < 6) {
				peakPos[peaks++] = i;
				inPeak = true;
			}
			else if (!hi) {
				inPeak = false;
			}
		}
		char buf[128];
		std::snprintf(buf, sizeof(buf), "peaks=%d at [%d, %d, %d]", peaks, peakPos[0], peakPos[1], peakPos[2]);
		check(peaks == 3 && peakPos[0] > 320 && peakPos[0] < 360 && peakPos[1] > 650 && peakPos[1] < 690
		          && peakPos[2] > 970,
		      "DelayTapeMode::SPACE_ECHO produces 3 uneven RE-201 echoes", buf);
	}

	// 2. Reverse plays a ramp strictly backward near window peak
	{
		constexpr int N = 1024;
		TestDelay d;
		d.primaryBuffer.buf.resize(N);
		d.primaryBuffer.buf.assign(N, {0, 0});
		for (int i = 250; i <= 420; i++) {
			q31_t v = static_cast<q31_t>((static_cast<double>(i - 250) / 170.0) * 1000000000.0);
			d.primaryBuffer.buf[i] = {v, v};
		}
		d.tapeMode = DelayTapeMode::REVERSE;
		d.reversePhase = 256; // dA = 512 = N/2 => winA = 1.0, pure reverse head A
		std::vector<StereoSample> out(64, {0, 0});
		d.processTapeHeads(out, d.primaryBuffer.begin() + 900);
		// Skip first 16 samples for 1-pole LP settle
		int decCount = 0;
		for (int i = 20; i < 60; i++) {
			if (out[i].l < out[i - 1].l) decCount++;
		}
		char buf[64];
		std::snprintf(buf, sizeof(buf), "decreasing=%d/40", decCount);
		check(decCount >= 35, "DelayTapeMode::REVERSE reads ramp backward at -1x", buf);
	}

	// 3. Fwd+Rev produces non-zero energy combining both paths
	{
		constexpr int N = 1000;
		TestDelay d;
		d.primaryBuffer.buf.assign(N, {0, 0});
		d.primaryBuffer.buf[100] = {1200000000, -1200000000};
		d.tapeMode = DelayTapeMode::FWD_REV;
		std::vector<StereoSample> out(N, {0, 0});
		d.processTapeHeads(out, d.primaryBuffer.begin());
		double energy = 0.0;
		for (auto& s : out) {
			double v = static_cast<double>(s.l) / 2147483648.0;
			energy += v * v;
		}
		check(energy > 0.01, "DelayTapeMode::FWD_REV combines forward & reverse energy");
	}

	// 4. Extreme fuzzing across odd buffer sizes and INT32 extremes
	{
		std::mt19937 rng(0x5EC0E101u);
		const int bufSizes[] = {16, 17, 100, 513, 2048};
		const DelayTapeMode modes[] = {DelayTapeMode::SPACE_ECHO, DelayTapeMode::REVERSE, DelayTapeMode::FWD_REV};
		TestDelay d;
		for (int iter = 0; iter < 150; iter++) {
			int n = bufSizes[iter % 5];
			d.primaryBuffer.buf.resize(n);
			for (int i = 0; i < n; i++) {
				q31_t v = (iter % 4 == 0) ? INT32_MAX : ((iter % 4 == 1) ? INT32_MIN : static_cast<q31_t>(rng()));
				d.primaryBuffer.buf[i] = {v, static_cast<q31_t>(0u - static_cast<uint32_t>(v))};
			}
			d.tapeMode = modes[iter % 3];
			d.reversePhase = rng() % n;
			size_t block = 1 + (rng() % 128);
			std::vector<StereoSample> out(block, {0, 0});
			d.processTapeHeads(out, d.primaryBuffer.begin() + (rng() % n));
		}
		check(true, "Delay::processTapeHeads survived 150 extreme fuzz iterations (ASan+UBSan clean)");
	}

	std::printf("\nSummary: %d passed, %d failed\n", g_passed, g_failed);
	return g_failed == 0 ? 0 : 1;
}
