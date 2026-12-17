// Real host-compiled logic & DSP tests for the remaining 3 custom features:
//   1. Cycling Envelopes (Off / Gate / Loop) — mirrors src/deluge/modulation/envelope.cpp
//   2. Velocity Layers & Round-Robin (Source::getRange(note, velocity)) — mirrors src/deluge/processing/source.cpp
//   3. Serial Osc2 Ring/AM + Resonant SVF Filter (RING_AM_FILTER) — verbatim block from src/deluge/model/voice/voice.cpp
//
// NOTE: Because envelope.cpp, source.cpp, and voice.cpp depend heavily on the full
// Deluge Voice/Sound/AudioEngine/ParamManager object graph, this test extracts the
// exact control-flow and DSP math blocks verbatim (with minimal struct stubs for
// state fields) so they can be executed and verified under ASan + UBSan on host.

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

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

// ============================================================================
// 1. Cycling Envelopes (src/deluge/modulation/envelope.cpp)
// ============================================================================
enum class EnvelopeStage : uint8_t { ATTACK, DECAY, SUSTAIN, RELEASE, FAST_RELEASE, OFF };
enum class EnvelopeCycleMode : uint8_t { OFF = 0, GATE = 1, LOOP = 2 };

// Approximate monotonic decay curve [0 .. 2^23] -> [2^31-1 .. 0] matching decayTableSmall4/8 shape
int32_t mockDecay4(uint32_t pos) {
	double x = std::clamp(static_cast<double>(pos) / 8388608.0, 0.0, 1.0);
	double y = std::pow(1.0 - x, 4.0);
	return static_cast<int32_t>(std::clamp(y * 2147483647.0, 0.0, 2147483647.0));
}

int32_t mockDecay8(uint32_t pos) {
	double x = std::clamp(static_cast<double>(pos) / 8388608.0, 0.0, 1.0);
	double y = std::pow(1.0 - x, 8.0);
	return static_cast<int32_t>(std::clamp(y * 2147483647.0, 0.0, 2147483647.0));
}

uint32_t mockInterpolateTableInverseDecay4(int32_t target) {
	double y = std::clamp(static_cast<double>(target) / 2147483647.0, 0.0, 1.0);
	double x = 1.0 - std::pow(y, 0.25);
	return static_cast<uint32_t>(std::clamp(x * 8388608.0, 0.0, 8388607.0));
}

int32_t mul32rshift32(int32_t a, int32_t b) {
	return static_cast<int32_t>((static_cast<int64_t>(a) * static_cast<int64_t>(b)) >> 32);
}

int32_t addSat32(int32_t a, int32_t b) {
	int64_t s = static_cast<int64_t>(a) + static_cast<int64_t>(b);
	if (s > INT32_MAX) return INT32_MAX;
	if (s < INT32_MIN) return INT32_MIN;
	return static_cast<int32_t>(s);
}

struct MockSound {
	EnvelopeCycleMode envelopeCycleMode[4] = {EnvelopeCycleMode::OFF, EnvelopeCycleMode::OFF, EnvelopeCycleMode::OFF,
	                                          EnvelopeCycleMode::OFF};
	bool hasSustain[4] = {true, true, true, true};
	bool envelopeHasSustainCurrently(uint8_t idx) const { return hasSustain[idx]; }
};

struct TestEnvelope {
	EnvelopeStage state = EnvelopeStage::OFF;
	uint32_t pos = 0;
	int32_t lastValue = 0;
	int32_t lastValuePreCurrentStage = 0;
	int32_t smoothedSustain = 0;
	bool ignoredNoteOff = false;

	void setState(EnvelopeStage s) { state = s; }

	void unconditionalRelease() {
		lastValuePreCurrentStage = lastValue;
		pos = 0;
		setState(EnvelopeStage::RELEASE);
	}

	int32_t noteOn(bool directlyToDecay, int32_t sustain) {
		smoothedSustain = sustain;
		ignoredNoteOff = false;
		pos = 0;
		if (!directlyToDecay) {
			setState(EnvelopeStage::ATTACK);
			lastValue = 0;
		}
		else {
			setState(EnvelopeStage::DECAY);
			lastValue = 2147483647;
		}
		return static_cast<int32_t>(static_cast<uint32_t>(lastValue - 1073741824) << 1);
	}

	// Exact logic from src/deluge/modulation/envelope.cpp:153-165
	void noteOff(uint8_t envelopeIndex, const MockSound& sound) {
		EnvelopeCycleMode cycleMode = sound.envelopeCycleMode[envelopeIndex];
		if (cycleMode == EnvelopeCycleMode::LOOP && envelopeIndex > 0) {
			return;
		}
		if (cycleMode == EnvelopeCycleMode::OFF && !sound.envelopeHasSustainCurrently(envelopeIndex)) {
			ignoredNoteOff = true;
		}
		else if (state < EnvelopeStage::RELEASE) {
			unconditionalRelease();
		}
	}

	// Exact control flow from src/deluge/modulation/envelope.cpp:29-127
	int32_t render(uint32_t numSamples, uint32_t attack, uint32_t decay, uint32_t sustain, uint32_t release,
	               EnvelopeCycleMode cycleMode) {
	considerEnvelopeStage:
		switch (state) {
		case EnvelopeStage::ATTACK:
			pos += attack * numSamples;
			if (pos >= 8388608) {
				pos = 0;
				setState(EnvelopeStage::DECAY);
				goto considerEnvelopeStage;
			}
			lastValue = 2147483647 - mockDecay4(pos);
			lastValue = std::max(lastValue, (int32_t)1);
			break;
		case EnvelopeStage::DECAY:
			smoothedSustain =
			    addSat32(smoothedSustain, static_cast<int32_t>(numSamples) * (((int32_t)sustain - smoothedSustain) >> 9));
			lastValue =
			    smoothedSustain + mul32rshift32(mockDecay8(pos), 2147483647 - smoothedSustain) * 2;
			pos += decay * numSamples;
			if (pos >= 8388608) {
				if (cycleMode != EnvelopeCycleMode::OFF) {
					pos = (smoothedSustain > 0) ? mockInterpolateTableInverseDecay4(2147483647 - smoothedSustain) : 0;
					setState(EnvelopeStage::ATTACK);
				}
				else {
					setState(EnvelopeStage::SUSTAIN);
				}
			}
			break;
		case EnvelopeStage::SUSTAIN:
			smoothedSustain =
			    addSat32(smoothedSustain, static_cast<int32_t>(numSamples) * (((int32_t)sustain - smoothedSustain) >> 9));
			lastValue = smoothedSustain;
			if (sustain == 0) {
				setState(EnvelopeStage::OFF);
			}
			else if (ignoredNoteOff) {
				unconditionalRelease();
			}
			break;
		case EnvelopeStage::RELEASE:
			pos += release * numSamples;
			if (pos >= 8388608) {
				setState(EnvelopeStage::OFF);
				lastValue = 0;
				return INT32_MIN;
			}
			lastValue = mul32rshift32(mockDecay8(pos), lastValuePreCurrentStage) << 1;
			break;
		default:
			return INT32_MIN;
		}
		return static_cast<int32_t>(static_cast<uint32_t>(lastValue - 1073741824) << 1);
	}
};

void testCyclingEnvelopes() {
	// Test 1: OFF mode goes ATTACK -> DECAY -> SUSTAIN and stays in SUSTAIN
	{
		TestEnvelope env;
		env.noteOn(false, 1073741824);
		int atkToDec = 0, decToSus = 0;
		EnvelopeStage prev = env.state;
		for (int i = 0; i < 40; i++) {
			env.render(64, 20000, 20000, 1073741824, 20000, EnvelopeCycleMode::OFF);
			if (prev == EnvelopeStage::ATTACK && env.state == EnvelopeStage::DECAY) atkToDec++;
			if (prev == EnvelopeStage::DECAY && env.state == EnvelopeStage::SUSTAIN) decToSus++;
			prev = env.state;
		}
		check(atkToDec == 1 && decToSus == 1 && env.state == EnvelopeStage::SUSTAIN, "EnvCycle OFF reaches SUSTAIN",
		      "no loop");
	}

	// Test 2: GATE mode loops ATTACK -> DECAY -> ATTACK continuously, releases on noteOff even with sustain==0
	{
		TestEnvelope env;
		MockSound snd;
		snd.envelopeCycleMode[1] = EnvelopeCycleMode::GATE;
		snd.hasSustain[1] = false;
		env.noteOn(false, 0);
		int cycles = 0;
		EnvelopeStage prev = env.state;
		for (int i = 0; i < 80; i++) {
			env.render(64, 30000, 30000, 0, 30000, EnvelopeCycleMode::GATE);
			if (prev == EnvelopeStage::DECAY && env.state == EnvelopeStage::ATTACK) cycles++;
			prev = env.state;
		}
		env.noteOff(1, snd);
		check(cycles >= 3 && !env.ignoredNoteOff && env.state == EnvelopeStage::RELEASE,
		      "EnvCycle GATE loops then releases on noteOff");
	}

	// Test 3: LOOP mode on Env 1..3 ignores noteOff and keeps cycling
	{
		TestEnvelope env;
		MockSound snd;
		snd.envelopeCycleMode[2] = EnvelopeCycleMode::LOOP;
		env.noteOn(false, 0);
		env.render(64, 30000, 30000, 0, 30000, EnvelopeCycleMode::LOOP);
		env.noteOff(2, snd);
		bool stayedActive = (env.state < EnvelopeStage::RELEASE);
		int cycles = 0;
		EnvelopeStage prev = env.state;
		for (int i = 0; i < 80; i++) {
			env.render(64, 30000, 30000, 0, 30000, EnvelopeCycleMode::LOOP);
			if (prev == EnvelopeStage::DECAY && env.state == EnvelopeStage::ATTACK) cycles++;
			prev = env.state;
		}
		check(stayedActive && cycles >= 3 && env.state < EnvelopeStage::RELEASE,
		      "EnvCycle LOOP on Env2 ignores noteOff");
	}

	// Test 4: LOOP mode on Env 0 still releases on noteOff so voices don't hang
	{
		TestEnvelope env;
		MockSound snd;
		snd.envelopeCycleMode[0] = EnvelopeCycleMode::LOOP;
		env.noteOn(false, 536870912);
		env.noteOff(0, snd);
		check(env.state == EnvelopeStage::RELEASE, "EnvCycle LOOP on Env0 still releases on noteOff");
	}

	// Test 5: Smooth bounce from smoothedSustain > 0 on DECAY -> ATTACK
	{
		TestEnvelope env;
		int32_t sus = 1073741824; // 0.5
		env.noteOn(true, sus);
		// Force decay end in one step
		env.pos = 8388600;
		env.render(16, 1000, 1000, sus, 1000, EnvelopeCycleMode::GATE);
		int32_t afterBounce = 2147483647 - mockDecay4(env.pos);
		int32_t diff = std::abs(afterBounce - sus);
		char buf[96];
		std::snprintf(buf, sizeof(buf), "sus=%d, bounceVal=%d, diff=%d", sus, afterBounce, diff);
		check(env.state == EnvelopeStage::ATTACK && env.pos > 0 && diff < 2000,
		      "EnvCycle smooth sustain bounce on DECAY->ATTACK", buf);
	}
}

// ============================================================================
// 2. Velocity Layers & Round-Robin (src/deluge/processing/source.cpp)
// ============================================================================
struct MockRange {
	int16_t topNote = 32767;
	uint8_t topVelocity = 127;
	int id = 0;
};

struct MockSource {
	std::vector<MockRange> ranges;
	int32_t defaultRangeI = 0;
	uint8_t roundRobinCounter = 0;

	// Binary search matching Deluge MultiRangeArray::search(note, GREATER_OR_EQUAL)
	int32_t searchGreaterOrEqual(int32_t note) const {
		int32_t lo = 0, hi = static_cast<int32_t>(ranges.size());
		while (lo < hi) {
			int32_t mid = lo + (hi - lo) / 2;
			if (ranges[mid].topNote < note) lo = mid + 1;
			else hi = mid;
		}
		return lo;
	}

	// Exact logic from src/deluge/processing/source.cpp:144-197
	MockRange* getRange(int32_t note, int32_t velocity = 127) {
		int32_t numRanges = static_cast<int32_t>(ranges.size());
		if (numRanges == 1) {
			return &ranges[0];
		}
		else if (numRanges == 0) {
			return nullptr;
		}
		else {
			int32_t idx = searchGreaterOrEqual(note);
			if (idx == numRanges) {
				idx--;
			}
			int16_t targetNote = ranges[idx].topNote;

			int32_t start = idx;
			while (start > 0 && ranges[start - 1].topNote == targetNote) {
				start--;
			}
			int32_t end = idx + 1;
			while (end < numRanges && ranges[end].topNote == targetNote) {
				end++;
			}

			if (end - start == 1) {
				defaultRangeI = start;
				return &ranges[start];
			}

			int32_t vIdx = start;
			while (vIdx < end - 1 && ranges[vIdx].topVelocity < velocity) {
				vIdx++;
			}
			uint8_t targetVel = ranges[vIdx].topVelocity;

			int32_t rrStart = vIdx;
			while (rrStart > start && ranges[rrStart - 1].topVelocity == targetVel) {
				rrStart--;
			}
			int32_t rrEnd = vIdx + 1;
			while (rrEnd < end && ranges[rrEnd].topVelocity == targetVel) {
				rrEnd++;
			}

			int32_t chosen = rrStart;
			int32_t rrCount = rrEnd - rrStart;
			if (rrCount > 1) {
				chosen = rrStart + (roundRobinCounter++ % rrCount);
			}
			defaultRangeI = chosen;
			return &ranges[chosen];
		}
	}
};

void testVelocityLayersAndRoundRobin() {
	// Test 1: 0 and 1 range edge cases
	{
		MockSource empty;
		check(empty.getRange(60, 100) == nullptr, "Source::getRange 0 ranges returns nullptr");
		MockSource single;
		single.ranges = {{32767, 127, 42}};
		check(single.getRange(12, 1)->id == 42 && single.getRange(120, 127)->id == 42,
		      "Source::getRange 1 range always returns element 0");
	}

	// Test 2: Backwards-compatible legacy multisample (distinct topNote, default topVelocity=127)
	{
		MockSource s;
		s.ranges = {{48, 127, 0}, {72, 127, 1}, {96, 127, 2}};
		bool ok = s.getRange(36, 10)->id == 0 && s.getRange(48, 127)->id == 0 && s.getRange(49, 64)->id == 1 &&
		          s.getRange(72, 1)->id == 1 && s.getRange(73, 127)->id == 2 && s.getRange(120, 127)->id == 2;
		check(ok, "Source::getRange legacy note-only multisample compatibility");
	}

	// Test 3: Velocity layers boundary checks within one note range
	{
		MockSource s;
		s.ranges = {{60, 40, 10}, {60, 90, 11}, {60, 127, 12}, {84, 60, 20}, {84, 127, 21}};
		bool ok = s.getRange(60, 0)->id == 10 && s.getRange(60, 40)->id == 10 && s.getRange(60, 41)->id == 11 &&
		          s.getRange(60, 90)->id == 11 && s.getRange(60, 91)->id == 12 && s.getRange(60, 127)->id == 12 &&
		          s.getRange(72, 60)->id == 20 && s.getRange(72, 61)->id == 21;
		check(ok, "Source::getRange velocity layer boundaries");
	}

	// Test 4: Round-robin cycles cleanly across equal topVelocity ranges
	{
		MockSource s;
		s.ranges = {{60, 80, 100}, {60, 80, 101}, {60, 80, 102}, {60, 127, 200}, {60, 127, 201}};
		int seq[6];
		for (int i = 0; i < 6; i++) seq[i] = s.getRange(60, 50)->id;
		bool rr3Ok = (seq[0] == 100 && seq[1] == 101 && seq[2] == 102 && seq[3] == 100 && seq[4] == 101 && seq[5] == 102);

		int hiSeq[4];
		for (int i = 0; i < 4; i++) hiSeq[i] = s.getRange(60, 120)->id;
		bool rr2Ok = (hiSeq[0] == 200 && hiSeq[1] == 201 && hiSeq[2] == 200 && hiSeq[3] == 201);
		check(rr3Ok && rr2Ok, "Source::getRange round-robin 3-way and 2-way cycling");
	}

	// Test 5: Notes above highest topNote clamp to last note group and still pick velocity layer
	{
		MockSource s;
		s.ranges = {{48, 60, 1}, {48, 127, 2}, {72, 50, 3}, {72, 127, 4}};
		bool ok = s.getRange(100, 40)->id == 3 && s.getRange(100, 100)->id == 4;
		check(ok, "Source::getRange above max topNote clamps & keeps velocity layers");
	}
}

// ============================================================================
// 3. RING_AM_FILTER (verbatim from src/deluge/model/voice/voice.cpp:2506-2609)
// ============================================================================
struct RingAmState {
	uint32_t oscPos = 0;
	float serialLpL = 0.0f;
	float serialBpL = 0.0f;
	float serialLpR = 0.0f;
	float serialBpR = 0.0f;
};

void processRingAmFilter(RingAmState& srcState, int32_t* oscBuffer, int32_t numSamples, bool stereoBuffer,
                         uint32_t phaseIncrement, int32_t waveIndexParam, int32_t pwParam, int32_t charParam,
                         int32_t sourceAmplitude, int32_t amplitudeIncrement) {
	uint32_t phase = srcState.oscPos;

	float waveNorm =
	    std::clamp(static_cast<float>(waveIndexParam) * (1.0f / 2147483648.0f) * 0.5f + 0.5f, 0.0f, 1.0f);
	float ringAmt = 0.0f;
	bool isBipolarRing = false;
	if (waveNorm > 0.67f) {
		ringAmt = (waveNorm - 0.67f) * 3.030303f;
		isBipolarRing = true;
	}
	else if (waveNorm > 0.33f) {
		ringAmt = (waveNorm - 0.33f) * 2.941176f;
	}

	float pwNorm = static_cast<float>(pwParam) * (1.0f / 2147483648.0f);
	float baseW = static_cast<float>(phaseIncrement) * (6.2831853f / 4294967296.0f);
	float cutoffScale = exp2f(pwNorm * 4.0f);
	float f = std::clamp(baseW * cutoffScale, 0.01f, 0.85f);

	float charNorm = static_cast<float>(charParam) * (1.0f / 2147483648.0f);
	int svfMode = 0; // 0=LP, 1=BP, 2=HP
	float resNorm = 0.0f;
	if (charNorm < -0.33f) {
		svfMode = 0;
		resNorm = (charNorm + 1.0f) * 1.492537f;
	}
	else if (charNorm <= 0.33f) {
		svfMode = 1;
		resNorm = (charNorm + 0.33f) * 1.515151f;
	}
	else {
		svfMode = 2;
		resNorm = (charNorm - 0.33f) * 1.492537f;
	}
	float q = std::clamp(1.0f - 0.88f * resNorm, 0.10f, 1.0f);

	float wet = std::clamp(static_cast<float>(sourceAmplitude) * (1.0f / 536870912.0f), 0.0f, 1.0f);
	float wetInc = static_cast<float>(amplitudeIncrement) * (1.0f / 536870912.0f);

	float lpL = srcState.serialLpL;
	float bpL = srcState.serialBpL;
	float lpR = srcState.serialLpR;
	float bpR = srcState.serialBpR;

	constexpr float kInvQ31 = 1.0f / 2147483648.0f;
	constexpr float kQ31Scale = 2147483647.0f;

	for (int32_t i = 0; i < numSamples; i++) {
		phase += phaseIncrement;
		float pNorm = static_cast<float>(static_cast<int32_t>(phase)) * kInvQ31;
		float carrier = 4.0f * pNorm * (1.0f - std::abs(pNorm));
		float modGain = isBipolarRing ? ((1.0f - ringAmt) + ringAmt * carrier)
		                              : ((1.0f - ringAmt) + ringAmt * (0.5f + 0.5f * carrier));

		if (stereoBuffer) {
			float dryL = static_cast<float>(oscBuffer[(i << 1)]) * kInvQ31;
			float dryR = static_cast<float>(oscBuffer[(i << 1) + 1]) * kInvQ31;
			float inL = dryL * modGain;
			float inR = dryR * modGain;

			float hpL = inL - lpL - q * bpL;
			bpL += f * hpL;
			lpL += f * bpL;
			float hpR = inR - lpR - q * bpR;
			bpR += f * hpR;
			lpR += f * bpR;

			float filtL = (svfMode == 0) ? lpL : ((svfMode == 1) ? bpL : hpL);
			float filtR = (svfMode == 0) ? lpR : ((svfMode == 1) ? bpR : hpR);

			float outL = std::clamp(dryL * (1.0f - wet) + filtL * wet, -0.999f, 0.999f);
			float outR = std::clamp(dryR * (1.0f - wet) + filtR * wet, -0.999f, 0.999f);
			oscBuffer[(i << 1)] = static_cast<int32_t>(outL * kQ31Scale);
			oscBuffer[(i << 1) + 1] = static_cast<int32_t>(outR * kQ31Scale);
		}
		else {
			float dry = static_cast<float>(oscBuffer[i]) * kInvQ31;
			float in = dry * modGain;
			float hp = in - lpL - q * bpL;
			bpL += f * hp;
			lpL += f * bpL;
			float filt = (svfMode == 0) ? lpL : ((svfMode == 1) ? bpL : hp);
			float out = std::clamp(dry * (1.0f - wet) + filt * wet, -0.999f, 0.999f);
			oscBuffer[i] = static_cast<int32_t>(out * kQ31Scale);
		}
		wet = std::clamp(wet + wetInc, 0.0f, 1.0f);
	}

	srcState.oscPos = phase;
	srcState.serialLpL = lpL;
	srcState.serialBpL = bpL;
	srcState.serialLpR = lpR;
	srcState.serialBpR = bpR;
}

float rmsStereoL(const std::vector<int32_t>& buf, int skip = 0) {
	double sum = 0.0;
	int n = static_cast<int>(buf.size()) / 2;
	int cnt = 0;
	for (int i = skip; i < n; i++) {
		double v = static_cast<double>(buf[i * 2]) / 2147483648.0;
		sum += v * v;
		cnt++;
	}
	return static_cast<float>(std::sqrt(sum / std::max(1, cnt)));
}

float rmsMono(const std::vector<int32_t>& buf, int skip = 0) {
	double sum = 0.0;
	int cnt = 0;
	for (int i = skip; i < static_cast<int>(buf.size()); i++) {
		double v = static_cast<double>(buf[i]) / 2147483648.0;
		sum += v * v;
		cnt++;
	}
	return static_cast<float>(std::sqrt(sum / std::max(1, cnt)));
}

void testRingAmFilter() {
	constexpr int N = 512;
	constexpr double SR = 44100.0;
	uint32_t carrierInc = static_cast<uint32_t>((440.0 / SR) * 4294967296.0);

	// Test 1: wet == 0 leaves stereo buffer bit-exact
	{
		std::vector<int32_t> buf(N * 2);
		for (int i = 0; i < N; i++) {
			int32_t v = static_cast<int32_t>(std::sin(2.0 * M_PI * 300.0 * i / SR) * 0.5 * 2147483647.0);
			buf[i * 2] = v;
			buf[i * 2 + 1] = -v;
		}
		auto orig = buf;
		RingAmState st;
		processRingAmFilter(st, buf.data(), N, true, carrierInc, INT32_MAX, 0, -1000000000, 0, 0);
		int32_t maxDiff = 0;
		for (size_t i = 0; i < buf.size(); i++) {
			maxDiff = std::max(maxDiff, std::abs(buf[i] - orig[i]));
		}
		char bufDiff[64];
		std::snprintf(bufDiff, sizeof(bufDiff), "maxDiff=%d LSB", maxDiff);
		check(maxDiff <= 64, "RING_AM_FILTER wet=0 preserves buffer within float round-trip", bufDiff);
	}

	// Test 2: Unipolar AM vs Bipolar Ring on DC input (filter bypassed via wide LP)
	{
		std::vector<int32_t> amBuf(N, static_cast<int32_t>(0.5 * 2147483647.0));
		std::vector<int32_t> ringBuf(N, static_cast<int32_t>(0.5 * 2147483647.0));
		RingAmState stAm, stRing;
		// waveIndex=INT32_MAX -> bipolar ring (waveNorm=1.0); waveIndex=0 -> unipolar AM (waveNorm=0.5)
		processRingAmFilter(stAm, amBuf.data(), N, false, carrierInc, 0, INT32_MAX / 2, -2000000000, 536870912, 0);
		processRingAmFilter(stRing, ringBuf.data(), N, false, carrierInc, INT32_MAX, INT32_MAX / 2, -2000000000,
		                    536870912, 0);

		bool ringGoesNeg = false, amGoesNeg = false;
		for (int i = 128; i < N; i++) {
			if (ringBuf[i] < -10000000) ringGoesNeg = true;
			if (amBuf[i] < -10000000) amGoesNeg = true;
		}
		check(ringGoesNeg && !amGoesNeg, "RING_AM_FILTER bipolar Ring inverts DC while unipolar AM stays positive");
	}

	// Test 3: SVF LP vs HP frequency selectivity (ring off: waveIndex = INT32_MIN)
	{
		auto makeTone = [&](double freq) {
			std::vector<int32_t> b(N * 2);
			for (int i = 0; i < N; i++) {
				int32_t v = static_cast<int32_t>(std::sin(2.0 * M_PI * freq * i / SR) * 0.4 * 2147483647.0);
				b[i * 2] = v;
				b[i * 2 + 1] = v;
			}
			return b;
		};

		auto lowLp = makeTone(150.0);
		auto highLp = makeTone(9000.0);
		auto lowHp = makeTone(150.0);
		auto highHp = makeTone(9000.0);

		RingAmState s1, s2, s3, s4;
		// carrierInc ~ 440Hz, pw=0 -> f ~ 0.062 rad/sample (~440Hz)
		int32_t charLp = static_cast<int32_t>(-0.8 * 2147483648.0);
		int32_t charHp = static_cast<int32_t>(0.8 * 2147483648.0);
		processRingAmFilter(s1, lowLp.data(), N, true, carrierInc, INT32_MIN, 0, charLp, 536870912, 0);
		processRingAmFilter(s2, highLp.data(), N, true, carrierInc, INT32_MIN, 0, charLp, 536870912, 0);
		processRingAmFilter(s3, lowHp.data(), N, true, carrierInc, INT32_MIN, 0, charHp, 536870912, 0);
		processRingAmFilter(s4, highHp.data(), N, true, carrierInc, INT32_MIN, 0, charHp, 536870912, 0);

		float rLowLp = rmsStereoL(lowLp, 128);
		float rHighLp = rmsStereoL(highLp, 128);
		float rLowHp = rmsStereoL(lowHp, 128);
		float rHighHp = rmsStereoL(highHp, 128);
		char buf[128];
		std::snprintf(buf, sizeof(buf), "LP=%.4f/%.4f, HP=%.4f/%.4f", rLowLp, rHighLp, rLowHp, rHighHp);
		check(rLowLp > rHighLp * 5.0f && rHighHp > rLowHp * 3.0f, "RING_AM_FILTER SVF LP/HP selectivity", buf);
	}

	// Test 4: SVF BP peaks in midband vs low/high
	{
		auto makeToneMono = [&](double freq) {
			std::vector<int32_t> b(N);
			for (int i = 0; i < N; i++) {
				b[i] = static_cast<int32_t>(std::sin(2.0 * M_PI * freq * i / SR) * 0.4 * 2147483647.0);
			}
			return b;
		};
		auto lowBp = makeToneMono(80.0);
		auto midBp = makeToneMono(440.0);
		auto highBp = makeToneMono(9000.0);
		RingAmState s1, s2, s3;
		processRingAmFilter(s1, lowBp.data(), N, false, carrierInc, INT32_MIN, 0, 0, 536870912, 0);
		processRingAmFilter(s2, midBp.data(), N, false, carrierInc, INT32_MIN, 0, 0, 536870912, 0);
		processRingAmFilter(s3, highBp.data(), N, false, carrierInc, INT32_MIN, 0, 0, 536870912, 0);
		float rLow = rmsMono(lowBp, 128), rMid = rmsMono(midBp, 128), rHigh = rmsMono(highBp, 128);
		char buf[128];
		std::snprintf(buf, sizeof(buf), "BP low=%.4f mid=%.4f high=%.4f", rLow, rMid, rHigh);
		check(rMid > rLow * 2.0f && rMid > rHigh * 5.0f, "RING_AM_FILTER SVF BP peaks at center frequency", buf);
	}
}

} // namespace

int main() {
	testCyclingEnvelopes();
	testVelocityLayersAndRoundRobin();
	testRingAmFilter();
	std::printf("\nSummary: %d passed, %d failed\n", g_passed, g_failed);
	return g_failed == 0 ? 0 : 1;
}
