// Single-knob 0 vs 50 isolation test for all 9 custom oscillators and 32 active ModFX modes.
// Holds all other knobs at midpoint (25) and verifies:
//   - Each knob produces a real audible/numeric change (no dead/unwired knobs)
//   - Depth=0 proximity to dry bypass
//   - 0 and 50 extremes stay non-silent and non-exploding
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
#include <vector>

namespace {

constexpr int32_t kBlockFrames = 128;

int32_t uiDepthToRaw(int32_t ui0to50) {
	return static_cast<int32_t>((static_cast<int64_t>(std::clamp(ui0to50, 0, 50)) * 1052266988LL) / 50LL);
}
int32_t uiRateToRaw(int32_t ui0to50) {
	const double octaves = (static_cast<double>(std::clamp(ui0to50, 0, 50)) / 50.0) * 16.0 - 8.0;
	return static_cast<int32_t>(std::lround(121739.0 * std::exp2(octaves)));
}
int32_t uiSignedToRaw(int32_t ui0to50) {
	return static_cast<int32_t>((static_cast<int64_t>(std::clamp(ui0to50, 0, 50)) * 4294967295LL) / 50LL - 2147483648LL);
}
uint32_t uiPulseWidthToHybrid(int32_t ui0to50) {
	return static_cast<uint32_t>((static_cast<uint64_t>(std::clamp(ui0to50, 0, 50)) * 2147483647ULL) / 50ULL);
}
int32_t uiWaveIndexToHybrid(int32_t ui0to50) {
	return static_cast<int32_t>(((static_cast<int64_t>(std::clamp(ui0to50, 0, 50)) - 25LL) * 1073741824LL) / 25LL);
}

struct Stats {
	double peak{0.0};
	double rms{0.0};
	double clipFrac{0.0};
};

Stats stats(const std::vector<int32_t>& buf, double scale) {
	Stats s{};
	if (buf.empty()) {
		return s;
	}
	double sumSq = 0.0;
	size_t clipped = 0;
	const double inv = 1.0 / scale;
	for (int32_t x : buf) {
		const double v = static_cast<double>(x) * inv;
		const double av = std::fabs(v);
		s.peak = std::max(s.peak, av);
		sumSq += v * v;
		if (av >= 0.999) {
			++clipped;
		}
	}
	s.rms = std::sqrt(sumSq / static_cast<double>(buf.size()));
	s.clipFrac = static_cast<double>(clipped) / static_cast<double>(buf.size());
	return s;
}

double rmsDiff(const std::vector<int32_t>& a, const std::vector<int32_t>& b, double scale) {
	double sumSq = 0.0;
	const double inv = 1.0 / scale;
	for (size_t i = 0; i < a.size(); ++i) {
		const double d = (static_cast<double>(a[i]) - static_cast<double>(b[i])) * inv;
		sumSq += d * d;
	}
	return std::sqrt(sumSq / static_cast<double>(a.size()));
}

template <typename RenderFn>
void testOscKnobs(const char* name, RenderFn fn, std::vector<std::string>& flags) {
	constexpr int32_t kN = 8192;
	constexpr double kScale = 2147483648.0;
	const int32_t amp = 1 << 28;
	const uint32_t inc = static_cast<uint32_t>((220.0 / kSampleRate) * 4294967296.0);

	auto render = [&](int32_t pw, int32_t m) {
		std::vector<int32_t> buf(kN, 0);
		fn(buf.data(), kN, amp, inc, pw, m);
		return buf;
	};

	const auto pw0 = render(0, 25);
	const auto pw50 = render(50, 25);
	const auto m0 = render(25, 0);
	const auto m50 = render(25, 50);

	const double pwDiff = rmsDiff(pw0, pw50, kScale);
	const double mDiff = rmsDiff(m0, m50, kScale);
	const auto spw0 = stats(pw0, kScale);
	const auto spw50 = stats(pw50, kScale);
	const auto sm0 = stats(m0, kScale);
	const auto sm50 = stats(m50, kScale);

	std::printf("  %-16s pw0v50=%.4f (pk %.2f->%.2f)  m0v50=%.4f (pk %.2f->%.2f)\n", name, pwDiff, spw0.peak, spw50.peak,
	            mDiff, sm0.peak, sm50.peak);

	if (pwDiff < 1e-4) {
		flags.push_back(std::string("OSC ") + name + ": PW knob appears dead (0 vs 50 diff=" + std::to_string(pwDiff) + ")");
	}
	if (mDiff < 1e-4) {
		flags.push_back(std::string("OSC ") + name + ": Morph knob appears dead (0 vs 50 diff=" + std::to_string(mDiff) + ")");
	}
	for (auto [lbl, st] : std::array<std::pair<const char*, Stats>, 4>{
	         {{"pw=0", spw0}, {"pw=50", spw50}, {"m=0", sm0}, {"m=50", sm50}}}) {
		if (st.peak < 0.005) {
			flags.push_back(std::string("OSC ") + name + " " + lbl + ": silent (peak=" + std::to_string(st.peak) + ")");
		}
		if (st.clipFrac > 0.10) {
			flags.push_back(std::string("OSC ") + name + " " + lbl + ": heavy clip");
		}
	}
}

struct ModFXEntry {
	ModFXType type;
	const char* name;
	bool usesBus24;
};

constexpr std::array<ModFXEntry, 32> kModFXList{{
    {ModFXType::FLANGER, "FLANGER", false},
    {ModFXType::CHORUS, "CHORUS", false},
    {ModFXType::PHASER, "PHASER", false},
    {ModFXType::CHORUS_STEREO, "CHORUS_STEREO", false},
    {ModFXType::WARBLE, "WARBLE", false},
    {ModFXType::DIMENSION, "DIMENSION", false},
    {ModFXType::TAPE, "TAPE", true},
    {ModFXType::VINYL, "VINYL", true},
    {ModFXType::WIDENER, "WIDENER", true},
    {ModFXType::AUTOWAH, "AUTOWAH", true},
    {ModFXType::TRANSIENT, "TRANSIENT", true},
    {ModFXType::LOFI_CRUSH, "LOFI_CRUSH", true},
    {ModFXType::ROTARY, "ROTARY", true},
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
    {ModFXType::FREEZE, "FREEZE", false},
    {ModFXType::WHAMMY, "WHAMMY", false},
}};

std::vector<int32_t> runModFX(ModFXProcessor& fx, const ModFXEntry& e, const std::vector<float>& inStereo, int32_t rUi,
                              int32_t dUi, int32_t oUi, int32_t fUi) {
	const double scale = e.usesBus24 ? 8388608.0 : 2147483648.0;
	std::vector<int32_t> buf(inStereo.size());
	for (size_t i = 0; i < inStereo.size(); ++i) {
		buf[i] = static_cast<int32_t>(std::lround(inStereo[i] * 0.28 * scale));
	}
	fx.resetMemory();
	fx.setupBuffer();
	int32_t postFXVol = 1 << 30;
	const int32_t frames = static_cast<int32_t>(inStereo.size() / 2);
	const int32_t rate = uiRateToRaw(rUi);
	const int32_t depth = uiDepthToRaw(dUi);
	const int32_t offset = uiSignedToRaw(oUi);
	const int32_t feedback = uiSignedToRaw(fUi);
	for (int32_t pos = 0; pos < frames; pos += kBlockFrames) {
		const int32_t n = std::min(kBlockFrames, frames - pos);
		// Let GLITCH_STUT fill its 512-sample ring buffer before latching
		const int32_t effDepth = (e.type == ModFXType::GLITCH_STUT && pos < 512) ? 0 : depth;
		std::span<StereoSample> span{reinterpret_cast<StereoSample*>(buf.data() + pos * 2), static_cast<size_t>(n)};
		fx.processModFX(span, e.type, rate, effDepth, &postFXVol, nullptr, true, offset, feedback, true);
	}
	return buf;
}

} // namespace

int main() {
	deluge::desktop::SimulatedSdramPool sdram{};
	if (!sdram.init()) {
		return 1;
	}

	std::vector<std::string> flags;

	std::printf("=== 1. CUSTOM OSCILLATORS SINGLE-KNOB ISOLATION (0 vs 50) ===\n");
	testOscKnobs(
	    "KarplusStrong",
	    [](int32_t* out, int32_t n, int32_t amp, uint32_t inc, int32_t pw, int32_t m) {
		    deluge::dsp::KarplusState st{};
		    st.excite(100, 12345u);
		    deluge::dsp::renderKarplusStrong(&st, amp, out, n, inc, uiPulseWidthToHybrid(pw), uiWaveIndexToHybrid(m),
		                                     true, 0);
	    },
	    flags);
	testOscKnobs(
	    "SuperSaw",
	    [](int32_t* out, int32_t n, int32_t amp, uint32_t inc, int32_t pw, int32_t m) {
		    uint32_t p = inc * static_cast<uint32_t>(n), extra[6]{};
		    deluge::dsp::renderSuperSaw(extra, &p, amp, out, n, inc, uiPulseWidthToHybrid(pw), uiWaveIndexToHybrid(m),
		                                true, 0);
	    },
	    flags);
	testOscKnobs(
	    "MorphOsc",
	    [](int32_t* out, int32_t n, int32_t amp, uint32_t inc, int32_t pw, int32_t m) {
		    uint32_t p = inc * static_cast<uint32_t>(n);
		    deluge::dsp::renderMorphOsc(&p, amp, out, n, inc, uiPulseWidthToHybrid(pw), uiWaveIndexToHybrid(m), true,
		                                0);
	    },
	    flags);
	testOscKnobs(
	    "FormantOsc",
	    [](int32_t* out, int32_t n, int32_t amp, uint32_t inc, int32_t pw, int32_t m) {
		    uint32_t p = inc * static_cast<uint32_t>(n);
		    deluge::dsp::renderFormantOsc(&p, amp, out, n, inc, uiPulseWidthToHybrid(pw), uiWaveIndexToHybrid(m), true,
		                                  0);
	    },
	    flags);
	testOscKnobs(
	    "AdditiveOsc",
	    [](int32_t* out, int32_t n, int32_t amp, uint32_t inc, int32_t pw, int32_t m) {
		    uint32_t p = inc * static_cast<uint32_t>(n);
		    deluge::dsp::renderAdditiveOsc(&p, amp, out, n, inc, uiPulseWidthToHybrid(pw), uiWaveIndexToHybrid(m), true,
		                                   0);
	    },
	    flags);
	testOscKnobs(
	    "PhaseDistortion",
	    [](int32_t* out, int32_t n, int32_t amp, uint32_t inc, int32_t pw, int32_t m) {
		    uint32_t p = inc * static_cast<uint32_t>(n);
		    deluge::dsp::renderPhaseDistortion(&p, amp, out, n, inc, uiPulseWidthToHybrid(pw), uiWaveIndexToHybrid(m),
		                                       true, 0);
	    },
	    flags);
	testOscKnobs(
	    "Wavefolder",
	    [](int32_t* out, int32_t n, int32_t amp, uint32_t inc, int32_t pw, int32_t m) {
		    uint32_t p = inc * static_cast<uint32_t>(n);
		    deluge::dsp::renderWavefolder(&p, amp, out, n, inc, uiPulseWidthToHybrid(pw), uiWaveIndexToHybrid(m), true,
		                                  0);
	    },
	    flags);
	testOscKnobs(
	    "ModalOsc",
	    [](int32_t* out, int32_t n, int32_t amp, uint32_t inc, int32_t pw, int32_t m) {
		    deluge::dsp::ModalState st{};
		    st.excite(100, 12345u);
		    deluge::dsp::renderModalOsc(&st, amp, out, n, inc, uiPulseWidthToHybrid(pw), uiWaveIndexToHybrid(m), true,
		                                0);
	    },
	    flags);
	testOscKnobs(
	    "GranularOsc",
	    [](int32_t* out, int32_t n, int32_t amp, uint32_t inc, int32_t pw, int32_t m) {
		    deluge::dsp::GranularState st{};
		    st.init(100, 12345u);
		    deluge::dsp::renderGranularOsc(&st, amp, out, n, inc, uiPulseWidthToHybrid(pw), uiWaveIndexToHybrid(m),
		                                   true, 0);
	    },
	    flags);

	std::printf("\n=== 2. ModFX SINGLE-KNOB ISOLATION (0 vs 50, others @ 25) ===\n");
	std::printf("  %-14s %7s %7s %7s %7s  %7s  %6s\n", "Mode", "Rate", "Depth", "Offset", "Fdbk", "DryvD0", "MaxPk");

	constexpr int32_t kFrames = 22050; // 0.5 s
	std::vector<float> inStereo(kFrames * 2);
	uint32_t rng = 0x12345678u;
	for (int32_t i = 0; i < kFrames; ++i) {
		const double t = static_cast<double>(i) / kSampleRate;
		const double env = (i < 11025) ? 1.0 : 0.25; // step envelope for dynamics/freeze/bloom
		rng ^= rng << 13;
		rng ^= rng >> 17;
		rng ^= rng << 5;
		const double n = (static_cast<int32_t>(rng) / 2147483648.0) * 0.15;
		const float sL = static_cast<float>(env * (0.55 * std::sin(2.0 * M_PI * 110.0 * t) + 0.30 * std::sin(2.0 * M_PI * 330.0 * t) + n));
		const float sR = static_cast<float>(env * (0.55 * std::sin(2.0 * M_PI * 110.0 * t + 0.3) + 0.30 * std::sin(2.0 * M_PI * 220.0 * t) + n));
		inStereo[i * 2] = sL;
		inStereo[i * 2 + 1] = sR;
	}

	ModFXProcessor fx{};
	for (const auto& e : kModFXList) {
		const double scale = e.usesBus24 ? 8388608.0 : 2147483648.0;
		std::vector<int32_t> dry(inStereo.size());
		for (size_t i = 0; i < inStereo.size(); ++i) {
			dry[i] = static_cast<int32_t>(std::lround(inStereo[i] * 0.28 * scale));
		}

		const auto r0 = runModFX(fx, e, inStereo, 0, 25, 25, 25);
		const auto r50 = runModFX(fx, e, inStereo, 50, 25, 25, 25);
		const auto d0 = runModFX(fx, e, inStereo, 25, 0, 25, 25);
		const auto d50 = runModFX(fx, e, inStereo, 25, 50, 25, 25);
		const auto o0 = runModFX(fx, e, inStereo, 25, 25, 0, 25);
		const auto o50 = runModFX(fx, e, inStereo, 25, 25, 50, 25);
		const auto f0 = runModFX(fx, e, inStereo, 25, 25, 25, 0);
		const auto f50 = runModFX(fx, e, inStereo, 25, 25, 25, 50);

		const double rDiff = rmsDiff(r0, r50, scale);
		const double dDiff = rmsDiff(d0, d50, scale);
		const double oDiff = rmsDiff(o0, o50, scale);
		const double fDiff = rmsDiff(f0, f50, scale);
		const double dryD0 = rmsDiff(dry, d0, scale);

		double maxPk = 0.0;
		const std::array<std::pair<const char*, const std::vector<int32_t>*>, 8> all{{
		    {"r=0", &r0}, {"r=50", &r50}, {"d=0", &d0}, {"d=50", &d50},
		    {"o=0", &o0}, {"o=50", &o50}, {"f=0", &f0}, {"f=50", &f50},
		}};
		for (auto [lbl, buf] : all) {
			const auto st = stats(*buf, scale);
			maxPk = std::max(maxPk, st.peak);
			if (st.peak < 0.005) {
				flags.push_back(std::string("FX ") + e.name + " " + lbl + ": silent (pk=" + std::to_string(st.peak) + ")");
			}
			if (st.clipFrac > 0.01) {
				flags.push_back(std::string("FX ") + e.name + " " + lbl + ": clip=" + std::to_string(st.clipFrac * 100.0) + "%");
			}
		}

		std::printf("  %-14s %7.4f %7.4f %7.4f %7.4f  %7.4f  %6.2f\n", e.name, rDiff, dDiff, oDiff, fDiff, dryD0, maxPk);

		if (rDiff < 0.0005) {
			flags.push_back(std::string("FX ") + e.name + ": DEAD Rate knob (0 vs 50 diff=" + std::to_string(rDiff) + ")");
		}
		if (dDiff < 0.0005) {
			flags.push_back(std::string("FX ") + e.name + ": DEAD Depth knob (0 vs 50 diff=" + std::to_string(dDiff) + ")");
		}
		if (oDiff < 0.0005) {
			flags.push_back(std::string("FX ") + e.name + ": DEAD Offset knob (0 vs 50 diff=" + std::to_string(oDiff) + ")");
		}
		if (fDiff < 0.0005) {
			flags.push_back(std::string("FX ") + e.name + ": DEAD Feedback knob (0 vs 50 diff=" + std::to_string(fDiff) + ")");
		}
	}
	fx.disableBuffer();
	sdram.shutdown();

	std::printf("\n=== FLAGGED ITEMS (%zu) ===\n", flags.size());
	for (const auto& fl : flags) {
		std::printf(" - %s\n", fl.c_str());
	}
	return 0;
}
