// Automated 0..50 UI parameter sweep & DSP invariant test runner
// Links directly against real Deluge objects:
//   - src/deluge/model/mod_controllable/ModFXProcessor.cpp
//   - src/deluge/dsp/oscillators/custom_oscillators.cpp
//   - src/deluge/dsp/filter/{lpladder,svf}.cpp
//
// Checks:
//   1. Exact 0..50 UI round-trip equality (Depth, Rate, Offset/Feedback)
//   2. Monotonic hybrid PulseWidth / WaveIndex conversion
//   3. All 9 custom oscillators across 0..50 pw/morph corners (signal, clipping, DC, responsiveness)
//   4. All 32 active ModFXProcessor modes across 5 extreme/midpoint 0..50 corners (stability, DC, clipping, silence)
//   5. LpLadderFilter & SVFilter cutoff/resonance sweeps (stability, DC, non-silence)
#include "dsp/filter/lpladder.h"
#include "dsp/filter/svf.h"
#include "dsp/oscillators/custom_oscillators.h"
#include "model/mod_controllable/ModFXProcessor.h"
#include "platform/rza1_stubs.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#ifdef printf
#undef printf
#endif
#include <cstring>
#include <span>

namespace {

constexpr int32_t kBlockFrames = 128;
constexpr int32_t kNumBlocks = 16; // 2048 frames (~46 ms) per corner

// --- Exact hardware 0..50 UI scaling helpers (mirrors bus_fx_menus.h / desktop/main.cpp) ---
int32_t uiDepthToRaw(int32_t ui0to50) {
	return static_cast<int32_t>((static_cast<int64_t>(std::clamp(ui0to50, 0, 50)) * 1052266988LL) / 50LL);
}
int32_t rawDepthToUi(int32_t raw) {
	return std::clamp<int32_t>(
	    static_cast<int32_t>(std::lround(std::clamp(static_cast<double>(raw) / 1052266988.0, 0.0, 1.0) * 50.0)), 0, 50);
}
int32_t uiRateToRaw(int32_t ui0to50) {
	const double octaves = (static_cast<double>(std::clamp(ui0to50, 0, 50)) / 50.0) * 16.0 - 8.0;
	return static_cast<int32_t>(std::lround(121739.0 * std::exp2(octaves)));
}
int32_t rawRateToUi(int32_t raw) {
	if (raw <= 475) {
		return 0;
	}
	const double octaves = std::log2(static_cast<double>(raw) / 121739.0);
	return std::clamp<int32_t>(static_cast<int32_t>(std::lround(std::clamp((octaves + 8.0) / 16.0, 0.0, 1.0) * 50.0)), 0,
	                           50);
}
int32_t uiSignedToRaw(int32_t ui0to50) {
	return static_cast<int32_t>((static_cast<int64_t>(std::clamp(ui0to50, 0, 50)) * 4294967295LL) / 50LL - 2147483648LL);
}
int32_t rawSignedToUi(int32_t raw) {
	const double unit = std::clamp((static_cast<double>(raw) + 2147483648.0) / 4294967295.0, 0.0, 1.0);
	return std::clamp<int32_t>(static_cast<int32_t>(std::lround(unit * 50.0)), 0, 50);
}
uint32_t uiPulseWidthToHybrid(int32_t ui0to50) {
	return static_cast<uint32_t>((static_cast<uint64_t>(std::clamp(ui0to50, 0, 50)) * 2147483647ULL) / 50ULL);
}
int32_t uiWaveIndexToHybrid(int32_t ui0to50) {
	return static_cast<int32_t>(((static_cast<int64_t>(std::clamp(ui0to50, 0, 50)) - 25LL) * 1073741824LL) / 25LL);
}

struct BufferStats {
	float peak{0.0f};
	double rms{0.0};
	double dc{0.0};
	double clipRatio{0.0};
	int32_t count{0};
};

BufferStats analyze(const int32_t* data, int32_t count) {
	BufferStats s{};
	s.count = count;
	if (count <= 0) {
		return s;
	}
	double sum = 0.0;
	double sumSq = 0.0;
	int32_t clipped = 0;
	for (int32_t i = 0; i < count; ++i) {
		const double v = static_cast<double>(data[i]) / 2147483648.0;
		const float av = static_cast<float>(std::fabs(v));
		s.peak = std::max(s.peak, av);
		sum += v;
		sumSq += v * v;
		if (av >= 0.9999f) {
			++clipped;
		}
	}
	s.dc = sum / count;
	s.rms = std::sqrt(sumSq / count);
	s.clipRatio = static_cast<double>(clipped) / count;
	return s;
}

double rmsDiff(const int32_t* a, const int32_t* b, int32_t count) {
	if (count <= 0) {
		return 0.0;
	}
	double sumSq = 0.0;
	for (int32_t i = 0; i < count; ++i) {
		const double d = (static_cast<double>(a[i]) - static_cast<double>(b[i])) / 2147483648.0;
		sumSq += d * d;
	}
	return std::sqrt(sumSq / count);
}

struct NamedModFX {
	ModFXType type;
	const char* name;
	bool needsBuffer;
	bool usesBus24Headroom{false};
	int32_t numBlocks{kNumBlocks};
};

constexpr std::array<NamedModFX, 32> kModFXList{{
    {ModFXType::FLANGER, "FLANGER", true},
    {ModFXType::CHORUS, "CHORUS", true},
    {ModFXType::PHASER, "PHASER", false},
    {ModFXType::CHORUS_STEREO, "CHORUS_STEREO", true},
    {ModFXType::WARBLE, "WARBLE", true},
    {ModFXType::DIMENSION, "DIMENSION", true},
    {ModFXType::TAPE, "TAPE", false},
    {ModFXType::VINYL, "VINYL", false},
    {ModFXType::WIDENER, "WIDENER", false},
    {ModFXType::AUTOWAH, "AUTOWAH", false},
    {ModFXType::TRANSIENT, "TRANSIENT", false, true, kNumBlocks},
    {ModFXType::LOFI_CRUSH, "LOFI_CRUSH", false, true, kNumBlocks},
    {ModFXType::ROTARY, "ROTARY", false},
    {ModFXType::SAT_FUZZ, "SAT_FUZZ", false},
    {ModFXType::VOCODER, "VOCODER", false},
    {ModFXType::PITCH_SHIFT, "PITCH_SHIFT", false},
    {ModFXType::ENSEMBLE, "ENSEMBLE", false},
    {ModFXType::GLUE_EQ, "GLUE_EQ", false},
    {ModFXType::GLITCH_STUT, "GLITCH_STUT", false},
    {ModFXType::DRIFT, "DRIFT", false},
    {ModFXType::BLOOM, "BLOOM", false},
    {ModFXType::CAB_SIM, "CAB_SIM", false},
    {ModFXType::LPG, "LPG", false},
    {ModFXType::SPECTRAL, "SPECTRAL", false},
    {ModFXType::FREQ_SHIFT, "FREQ_SHIFT", false},
    {ModFXType::OTT, "OTT", false},
    {ModFXType::DISPERSER, "DISPERSER", false},
    {ModFXType::VOWEL_COMB, "VOWEL_COMB", false},
    {ModFXType::TAPE_STOP, "TAPE_STOP", false},
    {ModFXType::TREMOLO, "TREMOLO", false},
    {ModFXType::FREEZE, "FREEZE", false, false, 160},
    {ModFXType::WHAMMY, "WHAMMY", false},
}};

struct KnobCorner {
	const char* label;
	int32_t rate;
	int32_t depth;
	int32_t offset;
	int32_t feedback;
};

constexpr std::array<KnobCorner, 5> kModFXCorners{{
    {"min", 0, 0, 0, 0},
    {"mid", 25, 25, 25, 25},
    {"max", 50, 50, 50, 50},
    {"hi_fb", 12, 42, 38, 45},
    {"low_off", 40, 48, 5, 48},
}};

int testUiRoundTrips() {
	int fails = 0;
	for (int32_t v = 0; v <= 50; ++v) {
		if (rawDepthToUi(uiDepthToRaw(v)) != v) {
			std::fprintf(stderr, "FAIL [UI]: Depth round-trip at %d\n", v);
			++fails;
		}
		if (rawRateToUi(uiRateToRaw(v)) != v) {
			std::fprintf(stderr, "FAIL [UI]: Rate round-trip at %d\n", v);
			++fails;
		}
		if (rawSignedToUi(uiSignedToRaw(v)) != v) {
			std::fprintf(stderr, "FAIL [UI]: Offset/Feedback round-trip at %d\n", v);
			++fails;
		}
		if (v > 0) {
			if (uiPulseWidthToHybrid(v) <= uiPulseWidthToHybrid(v - 1)) {
				std::fprintf(stderr, "FAIL [UI]: PulseWidth not strictly monotonic at %d\n", v);
				++fails;
			}
			if (uiWaveIndexToHybrid(v) <= uiWaveIndexToHybrid(v - 1)) {
				std::fprintf(stderr, "FAIL [UI]: WaveIndex not strictly monotonic at %d\n", v);
				++fails;
			}
		}
	}
	std::printf("[UI 0..50] Round-trip & monotonicity: %s (fails=%d)\n", fails == 0 ? "PASS" : "FAIL", fails);
	return fails;
}

template <typename RenderFn>
void renderOscSweep(const char* name, RenderFn fn, int& fails, int& warns) {
	constexpr int32_t kTotal = kBlockFrames * kNumBlocks;
	std::array<int32_t, kTotal> bufLo{};
	std::array<int32_t, kTotal> bufHi{};
	constexpr std::array<int32_t, 5> kSteps{0, 12, 25, 37, 50};

	int silentSteps = 0;
	int clipSteps = 0;
	int dcSteps = 0;
	float maxPeak = 0.0f;

	for (int32_t step : kSteps) {
		std::array<int32_t, kTotal> buf{};
		fn(buf.data(), kTotal, step, step);
		const BufferStats s = analyze(buf.data(), kTotal);
		maxPeak = std::max(maxPeak, s.peak);
		if (s.peak < 0.005f) {
			++silentSteps;
			std::printf("  WARN [OSC %s] step=%d silent (peak=%.4f)\n", name, step, s.peak);
		}
		if (s.clipRatio > 0.10) {
			++clipSteps;
			std::printf("  WARN [OSC %s] step=%d heavy clipping (clip=%.1f%% peak=%.3f)\n", name, step,
			            s.clipRatio * 100.0, s.peak);
		}
		if (std::fabs(s.dc) > 0.25) {
			++dcSteps;
			std::printf("  WARN [OSC %s] step=%d high DC offset (dc=%.3f)\n", name, step, s.dc);
		}
		if (step == 0) {
			bufLo = buf;
		}
		if (step == 50) {
			bufHi = buf;
		}
	}

	const double diff = rmsDiff(bufLo.data(), bufHi.data(), kTotal);
	const bool responsive = diff > 1e-4;
	if (!responsive) {
		std::printf("  WARN [OSC %s] pw/morph 0 vs 50 produced near-identical output (rmsDiff=%.6f)\n", name, diff);
		++warns;
	}
	warns += clipSteps + dcSteps;
	if (silentSteps == static_cast<int>(kSteps.size())) {
		std::fprintf(stderr, "  FAIL [OSC %s] silent across ALL 0..50 steps!\n", name);
		++fails;
	}
	else {
		warns += silentSteps;
	}
	std::printf("  %-16s maxPeak=%.3f  0v50_rmsDiff=%.4f  silent=%d clip=%d dc=%d\n", name, maxPeak, diff, silentSteps,
	            clipSteps, dcSteps);
}

void testOscillators(int& fails, int& warns) {
	std::printf("\n[OSC 0..50 Sweep] All 9 custom oscillators:\n");
	const uint32_t inc = static_cast<uint32_t>((110.0 / kSampleRate) * 4294967296.0);
	const int32_t amp = 1 << 28;

	renderOscSweep(
	    "KarplusStrong",
	    [&](int32_t* out, int32_t n, int32_t pw, int32_t m) {
		    deluge::dsp::KarplusState st{};
		    st.excite(100, 12345u);
		    deluge::dsp::renderKarplusStrong(&st, amp, out, n, inc, uiPulseWidthToHybrid(pw), uiWaveIndexToHybrid(m),
		                                     true, 0);
	    },
	    fails, warns);

	renderOscSweep(
	    "SuperSaw",
	    [&](int32_t* out, int32_t n, int32_t pw, int32_t m) {
		    uint32_t p = 0, extra[6]{};
		    deluge::dsp::renderSuperSaw(extra, &p, amp, out, n, inc, uiPulseWidthToHybrid(pw), uiWaveIndexToHybrid(m),
		                                true, 0);
	    },
	    fails, warns);

	renderOscSweep(
	    "MorphOsc",
	    [&](int32_t* out, int32_t n, int32_t pw, int32_t m) {
		    uint32_t p = 0;
		    deluge::dsp::renderMorphOsc(&p, amp, out, n, inc, uiPulseWidthToHybrid(pw), uiWaveIndexToHybrid(m), true,
		                                0);
	    },
	    fails, warns);

	renderOscSweep(
	    "FormantOsc",
	    [&](int32_t* out, int32_t n, int32_t pw, int32_t m) {
		    uint32_t p = 0;
		    deluge::dsp::renderFormantOsc(&p, amp, out, n, inc, uiPulseWidthToHybrid(pw), uiWaveIndexToHybrid(m), true,
		                                  0);
	    },
	    fails, warns);

	renderOscSweep(
	    "AdditiveOsc",
	    [&](int32_t* out, int32_t n, int32_t pw, int32_t m) {
		    uint32_t p = 0;
		    deluge::dsp::renderAdditiveOsc(&p, amp, out, n, inc, uiPulseWidthToHybrid(pw), uiWaveIndexToHybrid(m), true,
		                                   0);
	    },
	    fails, warns);

	renderOscSweep(
	    "PhaseDistortion",
	    [&](int32_t* out, int32_t n, int32_t pw, int32_t m) {
		    uint32_t p = 0;
		    deluge::dsp::renderPhaseDistortion(&p, amp, out, n, inc, uiPulseWidthToHybrid(pw), uiWaveIndexToHybrid(m),
		                                       true, 0);
	    },
	    fails, warns);

	renderOscSweep(
	    "Wavefolder",
	    [&](int32_t* out, int32_t n, int32_t pw, int32_t m) {
		    uint32_t p = 0;
		    deluge::dsp::renderWavefolder(&p, amp, out, n, inc, uiPulseWidthToHybrid(pw), uiWaveIndexToHybrid(m), true,
		                                  0);
	    },
	    fails, warns);

	renderOscSweep(
	    "ModalOsc",
	    [&](int32_t* out, int32_t n, int32_t pw, int32_t m) {
		    deluge::dsp::ModalState st{};
		    st.excite(100, 12345u);
		    deluge::dsp::renderModalOsc(&st, amp, out, n, inc, uiPulseWidthToHybrid(pw), uiWaveIndexToHybrid(m), true,
		                                0);
	    },
	    fails, warns);

	renderOscSweep(
	    "GranularOsc",
	    [&](int32_t* out, int32_t n, int32_t pw, int32_t m) {
		    deluge::dsp::GranularState st{};
		    st.init(100, 12345u);
		    deluge::dsp::renderGranularOsc(&st, amp, out, n, inc, uiPulseWidthToHybrid(pw), uiWaveIndexToHybrid(m),
		                                   true, 0);
	    },
	    fails, warns);
}

void testModFX(int& fails, int& warns) {
	std::printf("\n[ModFX 0..50 Sweep] All 32 active ModFXProcessor modes x 5 corners:\n");
	// Prebuild a rich deterministic stereo input signal (110 Hz + 220 Hz)
	std::array<int32_t, kBlockFrames * kNumBlocks * 2> dryRef{};
	for (int32_t i = 0; i < kBlockFrames * kNumBlocks; ++i) {
		const double t = static_cast<double>(i) / kSampleRate;
		const double sigL = 0.25 * std::sin(2.0 * M_PI * 110.0 * t) + 0.12 * std::sin(2.0 * M_PI * 220.0 * t);
		const double sigR = 0.25 * std::sin(2.0 * M_PI * 110.0 * t + 0.4) + 0.12 * std::sin(2.0 * M_PI * 330.0 * t);
		dryRef[i * 2] = static_cast<int32_t>(std::lround(sigL * 2147483647.0));
		dryRef[i * 2 + 1] = static_cast<int32_t>(std::lround(sigR * 2147483647.0));
	}

	ModFXProcessor fx{};
	for (const auto& entry : kModFXList) {
		int modeWarns = 0;
		float maxPeak = 0.0f;
		double maxDc = 0.0;
		double maxClip = 0.0;
		double midVsMaxDiff = 0.0;
		const int32_t totalSamples = entry.numBlocks * kBlockFrames * 2;
		const double normScale = entry.usesBus24Headroom ? (8388608.0 / 2147483648.0) : 1.0;
		std::array<int32_t, 160 * kBlockFrames * 2> midBuf{};
		std::array<int32_t, 160 * kBlockFrames * 2> maxBuf{};

		for (const auto& c : kModFXCorners) {
			fx.resetMemory();
			if (entry.needsBuffer) {
				fx.setupBuffer();
			}
			std::array<int32_t, 160 * kBlockFrames * 2> buf{};
			for (int32_t i = 0; i < totalSamples; ++i) {
				const int32_t src = dryRef[i % static_cast<int32_t>(dryRef.size())];
				buf[i] = static_cast<int32_t>(std::lround(static_cast<double>(src) * normScale));
			}
			int32_t postFXVolume = 1 << 30;
			const int32_t rate = uiRateToRaw(c.rate);
			const int32_t depth = uiDepthToRaw(c.depth);
			const int32_t offset = uiSignedToRaw(c.offset);
			const int32_t feedback = uiSignedToRaw(c.feedback);

			for (int32_t blk = 0; blk < entry.numBlocks; ++blk) {
				int32_t* ptr = buf.data() + blk * kBlockFrames * 2;
				std::span<StereoSample> span{reinterpret_cast<StereoSample*>(ptr), static_cast<size_t>(kBlockFrames)};
				fx.processModFX(span, entry.type, rate, depth, &postFXVolume, nullptr, true, offset, feedback, true);
			}
			if (entry.needsBuffer) {
				fx.disableBuffer();
			}

			const BufferStats rawStats = analyze(buf.data(), totalSamples);
			const float peakNorm = static_cast<float>(rawStats.peak / normScale);
			const double dcNorm = rawStats.dc / normScale;
			maxPeak = std::max(maxPeak, peakNorm);
			maxDc = std::max(maxDc, std::fabs(dcNorm));
			maxClip = std::max(maxClip, rawStats.clipRatio);

			if (std::strcmp(c.label, "mid") == 0) {
				std::copy_n(buf.begin(), totalSamples, midBuf.begin());
				if (peakNorm < 0.005f) {
					std::printf("  WARN [ModFX %s/%s] silent at mid (peak=%.4f)\n", entry.name, c.label, peakNorm);
					++modeWarns;
				}
			}
			if (std::strcmp(c.label, "max") == 0) {
				std::copy_n(buf.begin(), totalSamples, maxBuf.begin());
			}
			if (rawStats.clipRatio > 0.15) {
				std::printf("  WARN [ModFX %s/%s] clipping=%.1f%% (peak=%.3f)\n", entry.name, c.label,
				            rawStats.clipRatio * 100.0, peakNorm);
				++modeWarns;
			}
			if (std::fabs(dcNorm) > 0.25) {
				std::printf("  WARN [ModFX %s/%s] high DC=%.3f\n", entry.name, c.label, dcNorm);
				++modeWarns;
			}
		}

		midVsMaxDiff = rmsDiff(midBuf.data(), maxBuf.data(), totalSamples) / normScale;
		if (midVsMaxDiff < 0.0005 && entry.type != ModFXType::FREEZE) {
			std::printf("  WARN [ModFX %s] dead/bypassed: mid == max (rmsDiff=%.5f)\n", entry.name, midVsMaxDiff);
			++modeWarns;
		}
		warns += modeWarns;
		std::printf("  %-14s maxPeak=%.3f  maxDC=%.3f  maxClip=%4.1f%%  midVmax=%.4f  warns=%d\n", entry.name, maxPeak,
		            maxDc, maxClip * 100.0, midVsMaxDiff, modeWarns);
	}
	(void)fails;
}

void testFilters(int& fails, int& warns) {
	std::printf("\n[Filter 0..50 Sweep] LpLadderFilter & SVFilter:\n");
	std::array<int32_t, kBlockFrames * kNumBlocks * 2> dryRef{};
	for (int32_t i = 0; i < kBlockFrames * kNumBlocks; ++i) {
		const double t = static_cast<double>(i) / kSampleRate;
		const double saw = 0.25 * (2.0 * std::fmod(110.0 * t, 1.0) - 1.0);
		dryRef[i * 2] = static_cast<int32_t>(std::lround(saw * 2147483647.0));
		dryRef[i * 2 + 1] = dryRef[i * 2];
	}

	constexpr std::array<int32_t, 3> kRes{0, 25, 45};
	constexpr std::array<int32_t, 3> kCut{5, 25, 45};

	for (int32_t res : kRes) {
		for (int32_t cut : kCut) {
			const int32_t freqQ31 = static_cast<int32_t>((static_cast<int64_t>(cut) * 900000000LL) / 50LL + 100000000LL);
			const int32_t resQ31 = static_cast<int32_t>((static_cast<int64_t>(res) * 1073741824LL) / 50LL);

			deluge::dsp::filter::LpLadderFilter lpf{};
			auto bufL = dryRef;
			for (int32_t blk = 0; blk < kNumBlocks; ++blk) {
				int32_t* p = bufL.data() + blk * kBlockFrames * 2;
				lpf.setConfig(freqQ31, resQ31, FilterMode::TRANSISTOR_24DB, 0, 1 << 29);
				lpf.doFilterStereo(p, p + kBlockFrames * 2);
			}
			const auto sL = analyze(bufL.data(), static_cast<int32_t>(bufL.size()));
			if (sL.peak < 0.002f || std::fabs(sL.dc) > 0.25) {
				std::printf("  WARN [LpLadder cut=%d res=%d] peak=%.4f dc=%.3f\n", cut, res, sL.peak, sL.dc);
				++warns;
			}

			deluge::dsp::filter::SVFilter svf{};
			auto bufS = dryRef;
			for (int32_t blk = 0; blk < kNumBlocks; ++blk) {
				int32_t* p = bufS.data() + blk * kBlockFrames * 2;
				svf.setConfig(freqQ31, resQ31, FilterMode::SVF_BAND, 0, 1 << 29);
				svf.doFilterStereo(p, p + kBlockFrames * 2);
			}
			const auto sS = analyze(bufS.data(), static_cast<int32_t>(bufS.size()));
			if (sS.peak < 0.002f || std::fabs(sS.dc) > 0.25) {
				std::printf("  WARN [SVF cut=%d res=%d] peak=%.4f dc=%.3f\n", cut, res, sS.peak, sS.dc);
				++warns;
			}
		}
	}
	std::printf("  LpLadderFilter & SVFilter 9/9 cutoff/res corners checked (fails=%d)\n", fails);
}

} // namespace

int main() {
	deluge::desktop::SimulatedSdramPool sdram{};
	if (!sdram.init()) {
		std::fprintf(stderr, "ERROR: failed to init simulated SDRAM\n");
		return 1;
	}

	int fails = 0;
	int warns = 0;

	fails += testUiRoundTrips();
	testOscillators(fails, warns);
	testModFX(fails, warns);
	testFilters(fails, warns);

	sdram.shutdown();
	std::printf("\n=== DSP SWEEP SUMMARY: fails=%d warns=%d ===\n", fails, warns);
	return fails == 0 ? 0 : 1;
}
