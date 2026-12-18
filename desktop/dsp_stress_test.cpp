// Multi-knob corner stress test, conditional-knob verification, burst->silence tail/DC audit,
// and hot mode-switching stability test for all 9 custom oscillators and 32 active ModFX modes.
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
#include <string>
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
	double mean{0.0};
	double clipFrac{0.0};
	double maxStep{0.0};
};

Stats calcStats(const int32_t* data, size_t n, double scale, bool stereo) {
	Stats s{};
	if (n == 0) {
		return s;
	}
	double sum = 0.0;
	double sumSq = 0.0;
	size_t clipped = 0;
	const double inv = 1.0 / scale;
	const size_t stride = stereo ? 2 : 1;
	for (size_t i = 0; i < n; ++i) {
		const double v = static_cast<double>(data[i]) * inv;
		const double av = std::fabs(v);
		s.peak = std::max(s.peak, av);
		sum += v;
		sumSq += v * v;
		if (av >= 0.999) {
			++clipped;
		}
		if (i >= stride) {
			const double prev = static_cast<double>(data[i - stride]) * inv;
			s.maxStep = std::max(s.maxStep, std::fabs(v - prev));
		}
	}
	s.mean = sum / static_cast<double>(n);
	s.rms = std::sqrt(sumSq / static_cast<double>(n));
	s.clipFrac = static_cast<double>(clipped) / static_cast<double>(n);
	return s;
}

double rmsDiff(const std::vector<int32_t>& a, const std::vector<int32_t>& b, double scale) {
	double sumSq = 0.0;
	const double inv = 1.0 / scale;
	const size_t n = std::min(a.size(), b.size());
	for (size_t i = 0; i < n; ++i) {
		const double d = (static_cast<double>(a[i]) - static_cast<double>(b[i])) * inv;
		sumSq += d * d;
	}
	return std::sqrt(sumSq / static_cast<double>(n));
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
                              int32_t dUi, int32_t oUi, int32_t fUi, bool reset = true) {
	const double scale = e.usesBus24 ? 8388608.0 : 2147483648.0;
	std::vector<int32_t> buf(inStereo.size());
	for (size_t i = 0; i < inStereo.size(); ++i) {
		buf[i] = static_cast<int32_t>(std::lround(inStereo[i] * 0.28 * scale));
	}
	if (reset) {
		fx.resetMemory();
		fx.setupBuffer();
	}
	int32_t postFXVol = 1 << 30;
	const int32_t frames = static_cast<int32_t>(inStereo.size() / 2);
	const int32_t rate = uiRateToRaw(rUi);
	const int32_t depth = uiDepthToRaw(dUi);
	const int32_t offset = uiSignedToRaw(oUi);
	const int32_t feedback = uiSignedToRaw(fUi);
	for (int32_t pos = 0; pos < frames; pos += kBlockFrames) {
		const int32_t n = std::min(kBlockFrames, frames - pos);
		const int32_t effDepth = (e.type == ModFXType::GLITCH_STUT && pos < 512) ? 0 : depth;
		std::span<StereoSample> span{reinterpret_cast<StereoSample*>(buf.data() + pos * 2), static_cast<size_t>(n)};
		fx.processModFX(span, e.type, rate, effDepth, &postFXVol, nullptr, true, offset, feedback, true);
	}
	return buf;
}

std::vector<float> makeRichSignal(int32_t frames) {
	std::vector<float> out(frames * 2);
	uint32_t rng = 0xCAFEBABEu;
	for (int32_t i = 0; i < frames; ++i) {
		const double t = static_cast<double>(i) / kSampleRate;
		const double beatEnv = (i % 11025 < 1024) ? 1.0 : 0.35;
		rng ^= rng << 13;
		rng ^= rng >> 17;
		rng ^= rng << 5;
		const double n = (static_cast<int32_t>(rng) / 2147483648.0) * 0.12;
		const double sL = beatEnv * (0.45 * std::sin(2.0 * M_PI * 110.0 * t) + 0.30 * std::sin(2.0 * M_PI * 277.18 * t) +
		                             0.20 * std::sin(2.0 * M_PI * 659.25 * t) + n);
		const double sR = beatEnv * (0.45 * std::sin(2.0 * M_PI * 110.0 * t + 0.25) +
		                             0.30 * std::sin(2.0 * M_PI * 329.63 * t) +
		                             0.20 * std::sin(2.0 * M_PI * 554.37 * t) + n);
		out[i * 2] = static_cast<float>(sL);
		out[i * 2 + 1] = static_cast<float>(sR);
	}
	return out;
}

} // namespace

int main() {
	deluge::desktop::SimulatedSdramPool sdram{};
	if (!sdram.init()) {
		return 1;
	}

	std::vector<std::string> flags;

	// -------------------------------------------------------------------------
	// 1. Conditional Knob Verification (knobs gated by another knob)
	// -------------------------------------------------------------------------
	std::printf("=== 1. CONDITIONAL KNOB VERIFICATION ===\n");
	{
		constexpr int32_t kN = 8192;
		constexpr double kScale = 2147483648.0;
		const int32_t amp = 1 << 28;
		const uint32_t inc = static_cast<uint32_t>((220.0 / kSampleRate) * 4294967296.0);

		// MorphOsc PW @ morph=45 (seg=2 Saw->Square/PWM)
		std::vector<int32_t> mPw0(kN, 0), mPw50(kN, 0);
		uint32_t p0 = inc * kN, p1 = inc * kN;
		deluge::dsp::renderMorphOsc(&p0, amp, mPw0.data(), kN, inc, uiPulseWidthToHybrid(0), uiWaveIndexToHybrid(45),
		                            true, 0);
		deluge::dsp::renderMorphOsc(&p1, amp, mPw50.data(), kN, inc, uiPulseWidthToHybrid(50), uiWaveIndexToHybrid(45),
		                            true, 0);
		const double morphPwDiff = rmsDiff(mPw0, mPw50, kScale);
		std::printf("  MorphOsc PW @ morph=45:      diff=%.4f\n", morphPwDiff);
		if (morphPwDiff < 1e-3) {
			flags.push_back("COND MorphOsc PW @ morph=45 appears dead");
		}

		// GranularOsc Morph @ 0 vs 50 over 32768 samples (multiple grain wraps)
		constexpr int32_t kGN = 32768;
		std::vector<int32_t> g0(kGN, 0), g50(kGN, 0);
		deluge::dsp::GranularState gs0{}, gs1{};
		gs0.init(100, 12345u);
		gs1.init(100, 12345u);
		deluge::dsp::renderGranularOsc(&gs0, amp, g0.data(), kGN, inc, uiPulseWidthToHybrid(25), uiWaveIndexToHybrid(0),
		                               true, 0);
		deluge::dsp::renderGranularOsc(&gs1, amp, g50.data(), kGN, inc, uiPulseWidthToHybrid(25),
		                               uiWaveIndexToHybrid(50), true, 0);
		const double granDiff = rmsDiff(g0, g50, kScale);
		std::printf("  GranularOsc Morph (32k smp): diff=%.4f\n", granDiff);
		if (granDiff < 1e-3) {
			flags.push_back("COND GranularOsc Morph (32k smp) appears dead (periodic source buffer?)");
		}

		// FREQ_SHIFT Rate @ offset=45 (off midpoint)
		ModFXProcessor fx{};
		const auto sig = makeRichSignal(16384);
		ModFXEntry fsEntry{ModFXType::FREQ_SHIFT, "FREQ_SHIFT", false};
		const auto fs0 = runModFX(fx, fsEntry, sig, 0, 40, 45, 25);
		const auto fs50 = runModFX(fx, fsEntry, sig, 50, 40, 45, 25);
		const double fsDiff = rmsDiff(fs0, fs50, kScale);
		std::printf("  FREQ_SHIFT Rate @ off=45:    diff=%.4f\n", fsDiff);
		if (fsDiff < 1e-3) {
			flags.push_back("COND FREQ_SHIFT Rate @ offset=45 appears dead");
		}

		// TAPE_STOP Feedback (spin-up restart) when Depth drops 50 -> 0
		ModFXEntry tsEntry{ModFXType::TAPE_STOP, "TAPE_STOP", false};
		auto runTapeStopRestart = [&](int32_t fUi) {
			const double scale = kScale;
			std::vector<int32_t> buf(sig.size());
			for (size_t i = 0; i < sig.size(); ++i) {
				buf[i] = static_cast<int32_t>(std::lround(sig[i] * 0.28 * scale));
			}
			fx.resetMemory();
			fx.setupBuffer();
			int32_t postFXVol = 1 << 30;
			const int32_t frames = static_cast<int32_t>(sig.size() / 2);
			for (int32_t pos = 0; pos < frames; pos += kBlockFrames) {
				const int32_t n = std::min(kBlockFrames, frames - pos);
				const int32_t dUi = (pos < frames / 2) ? 50 : 0; // trigger stop, then restart!
				std::span<StereoSample> span{reinterpret_cast<StereoSample*>(buf.data() + pos * 2),
				                             static_cast<size_t>(n)};
				fx.processModFX(span, tsEntry.type, uiRateToRaw(25), uiDepthToRaw(dUi), &postFXVol, nullptr, true,
				                uiSignedToRaw(25), uiSignedToRaw(fUi), true);
			}
			return buf;
		};
		const auto ts0 = runTapeStopRestart(0);
		const auto ts50 = runTapeStopRestart(50);
		const double tsDiff = rmsDiff(ts0, ts50, kScale);
		std::printf("  TAPE_STOP Fdbk (50->0 drop): diff=%.4f\n", tsDiff);
		if (tsDiff < 1e-3) {
			flags.push_back("COND TAPE_STOP Feedback on Depth 50->0 restart appears dead");
		}
		fx.disableBuffer();
	}

	// -------------------------------------------------------------------------
	// 2. All 4-corner (0/50) Stress Test for Custom Oscillators
	// -------------------------------------------------------------------------
	std::printf("\n=== 2. CUSTOM OSCILLATOR 4-CORNER STRESS TEST (pw,m in {0,50}) ===\n");
	{
		constexpr int32_t kN = 8192;
		constexpr double kScale = 2147483648.0;
		const int32_t amp = 1 << 28;
		const uint32_t inc = static_cast<uint32_t>((220.0 / kSampleRate) * 4294967296.0);

		auto stressOsc = [&](const char* name, auto fn) {
			double maxPk = 0.0, maxClip = 0.0, maxDc = 0.0;
			int worstPw = 0, worstM = 0;
			for (int pw : {0, 50}) {
				for (int m : {0, 50}) {
					std::vector<int32_t> buf(kN, 0);
					fn(buf.data(), kN, amp, inc, pw, m);
					const auto st = calcStats(buf.data(), buf.size(), kScale, false);
					if (st.peak > maxPk) {
						maxPk = st.peak;
						worstPw = pw;
						worstM = m;
					}
					maxClip = std::max(maxClip, st.clipFrac);
					maxDc = std::max(maxDc, std::fabs(st.mean));
					if (st.peak < 0.005) {
						flags.push_back(std::string("OSC_CORNER ") + name + " pw=" + std::to_string(pw) +
						                " m=" + std::to_string(m) + " silent");
					}
					if (st.clipFrac > 0.15) {
						flags.push_back(std::string("OSC_CORNER ") + name + " pw=" + std::to_string(pw) +
						                " m=" + std::to_string(m) + " heavy clip=" + std::to_string(st.clipFrac * 100.0) +
						                "%");
					}
					if (std::fabs(st.mean) > 0.08) {
						flags.push_back(std::string("OSC_CORNER ") + name + " pw=" + std::to_string(pw) +
						                " m=" + std::to_string(m) + " DC=" + std::to_string(st.mean));
					}
				}
			}
			std::printf("  %-16s maxPk=%.3f (@%d,%d)  maxClip=%.2f%%  max|DC|=%.4f\n", name, maxPk, worstPw, worstM,
			            maxClip * 100.0, maxDc);
		};

		stressOsc("KarplusStrong", [](int32_t* o, int32_t n, int32_t a, uint32_t i, int32_t pw, int32_t m) {
			deluge::dsp::KarplusState st{};
			st.excite(100, 12345u);
			deluge::dsp::renderKarplusStrong(&st, a, o, n, i, uiPulseWidthToHybrid(pw), uiWaveIndexToHybrid(m), true, 0);
		});
		stressOsc("SuperSaw", [](int32_t* o, int32_t n, int32_t a, uint32_t i, int32_t pw, int32_t m) {
			uint32_t p = i * n, ex[6]{};
			deluge::dsp::renderSuperSaw(ex, &p, a, o, n, i, uiPulseWidthToHybrid(pw), uiWaveIndexToHybrid(m), true, 0);
		});
		stressOsc("MorphOsc", [](int32_t* o, int32_t n, int32_t a, uint32_t i, int32_t pw, int32_t m) {
			uint32_t p = i * n;
			deluge::dsp::renderMorphOsc(&p, a, o, n, i, uiPulseWidthToHybrid(pw), uiWaveIndexToHybrid(m), true, 0);
		});
		stressOsc("FormantOsc", [](int32_t* o, int32_t n, int32_t a, uint32_t i, int32_t pw, int32_t m) {
			uint32_t p = i * n;
			deluge::dsp::renderFormantOsc(&p, a, o, n, i, uiPulseWidthToHybrid(pw), uiWaveIndexToHybrid(m), true, 0);
		});
		stressOsc("AdditiveOsc", [](int32_t* o, int32_t n, int32_t a, uint32_t i, int32_t pw, int32_t m) {
			uint32_t p = i * n;
			deluge::dsp::renderAdditiveOsc(&p, a, o, n, i, uiPulseWidthToHybrid(pw), uiWaveIndexToHybrid(m), true, 0);
		});
		stressOsc("PhaseDistortion", [](int32_t* o, int32_t n, int32_t a, uint32_t i, int32_t pw, int32_t m) {
			uint32_t p = i * n;
			deluge::dsp::renderPhaseDistortion(&p, a, o, n, i, uiPulseWidthToHybrid(pw), uiWaveIndexToHybrid(m), true,
			                                   0);
		});
		stressOsc("Wavefolder", [](int32_t* o, int32_t n, int32_t a, uint32_t i, int32_t pw, int32_t m) {
			uint32_t p = i * n;
			deluge::dsp::renderWavefolder(&p, a, o, n, i, uiPulseWidthToHybrid(pw), uiWaveIndexToHybrid(m), true, 0);
		});
		stressOsc("ModalOsc", [](int32_t* o, int32_t n, int32_t a, uint32_t i, int32_t pw, int32_t m) {
			deluge::dsp::ModalState st{};
			st.excite(100, 12345u);
			deluge::dsp::renderModalOsc(&st, a, o, n, i, uiPulseWidthToHybrid(pw), uiWaveIndexToHybrid(m), true, 0);
		});
		stressOsc("GranularOsc", [](int32_t* o, int32_t n, int32_t a, uint32_t i, int32_t pw, int32_t m) {
			deluge::dsp::GranularState st{};
			st.init(100, 12345u);
			deluge::dsp::renderGranularOsc(&st, a, o, n, i, uiPulseWidthToHybrid(pw), uiWaveIndexToHybrid(m), true, 0);
		});
	}

	// -------------------------------------------------------------------------
	// 3. All 16-corner (0/50) Stress Test for 32 ModFX Modes
	// -------------------------------------------------------------------------
	std::printf("\n=== 3. ModFX 16-CORNER STRESS TEST (r,d,o,f in {0,50}) ===\n");
	std::printf("  %-14s %6s %7s %7s %7s  %s\n", "Mode", "MaxPk", "MaxRMS", "MaxClip", "Max|DC|", "WorstCorner(r,d,o,f)");
	{
		const auto sig = makeRichSignal(11025); // 0.25 s per corner
		ModFXProcessor fx{};
		for (const auto& e : kModFXList) {
			const double scale = e.usesBus24 ? 8388608.0 : 2147483648.0;
			double maxPk = 0.0, maxRms = 0.0, maxClip = 0.0, maxDc = 0.0;
			int wr = 0, wd = 0, wo = 0, wf = 0;
			for (int r : {0, 50}) {
				for (int d : {0, 50}) {
					for (int o : {0, 50}) {
						for (int f : {0, 50}) {
							const auto out = runModFX(fx, e, sig, r, d, o, f);
							const auto st = calcStats(out.data(), out.size(), scale, true);
							if (st.peak > maxPk) {
								maxPk = st.peak;
								wr = r;
								wd = d;
								wo = o;
								wf = f;
							}
							maxRms = std::max(maxRms, st.rms);
							maxClip = std::max(maxClip, st.clipFrac);
							maxDc = std::max(maxDc, std::fabs(st.mean));
							if (d == 50 && st.peak < 0.002) {
								flags.push_back(std::string("FX_CORNER ") + e.name + " (" + std::to_string(r) + "," +
								                std::to_string(d) + "," + std::to_string(o) + "," + std::to_string(f) +
								                ") SILENT (pk=" + std::to_string(st.peak) + ")");
							}
							if (st.clipFrac > 0.05) {
								flags.push_back(std::string("FX_CORNER ") + e.name + " (" + std::to_string(r) + "," +
								                std::to_string(d) + "," + std::to_string(o) + "," + std::to_string(f) +
								                ") CLIP=" + std::to_string(st.clipFrac * 100.0) + "%");
							}
							if (st.rms > 0.70) {
								flags.push_back(std::string("FX_CORNER ") + e.name + " (" + std::to_string(r) + "," +
								                std::to_string(d) + "," + std::to_string(o) + "," + std::to_string(f) +
								                ") RUNAWAY_RMS=" + std::to_string(st.rms));
							}
							if (std::fabs(st.mean) > 0.05) {
								flags.push_back(std::string("FX_CORNER ") + e.name + " (" + std::to_string(r) + "," +
								                std::to_string(d) + "," + std::to_string(o) + "," + std::to_string(f) +
								                ") DC=" + std::to_string(st.mean));
							}
						}
					}
				}
			}
			std::printf("  %-14s %6.3f %7.3f %6.2f%% %7.4f  (%d,%d,%d,%d)\n", e.name, maxPk, maxRms, maxClip * 100.0,
			            maxDc, wr, wd, wo, wf);
		}
		fx.disableBuffer();
	}

	// -------------------------------------------------------------------------
	// 4. Burst -> Silence Tail Decay & DC Drift Test
	// -------------------------------------------------------------------------
	std::printf("\n=== 4. BURST -> SILENCE TAIL DECAY & DC DRIFT (100ms burst + 500ms silence) ===\n");
	std::printf("  %-14s %8s %8s %8s %8s\n", "Mode", "TailStart", "TailEnd", "|DC_end|", "MaxStep");
	{
		constexpr int32_t kBurst = 4410;
		constexpr int32_t kSil = 22050;
		constexpr int32_t kTotal = kBurst + kSil;
		std::vector<float> sig(kTotal * 2, 0.0f);
		const auto burst = makeRichSignal(kBurst);
		std::copy(burst.begin(), burst.end(), sig.begin());

		ModFXProcessor fx{};
		for (const auto& e : kModFXList) {
			const double scale = e.usesBus24 ? 8388608.0 : 2147483648.0;
			const auto out = runModFX(fx, e, sig, 30, 45, 35, 45);
			const auto tailStart = calcStats(out.data() + kBurst * 2, 4410 * 2, scale, true);
			const auto tailEnd = calcStats(out.data() + (kTotal - 4410) * 2, 4410 * 2, scale, true);
			std::printf("  %-14s %8.4f %8.4f %8.5f %8.4f\n", e.name, tailStart.rms, tailEnd.rms,
			            std::fabs(tailEnd.mean), tailEnd.maxStep);
			if (tailEnd.rms > 0.05 && e.type != ModFXType::FREEZE && e.type != ModFXType::GLITCH_STUT) {
				flags.push_back(std::string("TAIL ") + e.name + ": hot tail after 500ms silence (rms=" +
				                std::to_string(tailEnd.rms) + ")");
			}
			if (std::fabs(tailEnd.mean) > 0.01) {
				flags.push_back(std::string("TAIL ") + e.name + ": residual DC drift=" + std::to_string(tailEnd.mean));
			}
		}
		fx.disableBuffer();
	}

	// -------------------------------------------------------------------------
	// 5. Hot Mode-Switching Test (no resetMemory between modes)
	// -------------------------------------------------------------------------
	std::printf("\n=== 5. HOT MODE-SWITCHING TEST (first block after switch, no resetMemory) ===\n");
	{
		const auto sig = makeRichSignal(8192);
		ModFXProcessor fx{};
		fx.resetMemory();
		fx.setupBuffer();
		int32_t postFXVol = 1 << 30;
		double maxSwitchPk = 0.0;
		const char* worstPair = "";
		for (size_t i = 0; i < kModFXList.size(); ++i) {
			const auto& a = kModFXList[i];
			const auto& b = kModFXList[(i + 1) % kModFXList.size()];
			// Skip cross-scale switches between bus24 and Q31 for peak comparison
			if (a.usesBus24 != b.usesBus24) {
				continue;
			}
			const double scale = a.usesBus24 ? 8388608.0 : 2147483648.0;
			std::vector<int32_t> buf(sig.size());
			for (size_t k = 0; k < sig.size(); ++k) {
				buf[k] = static_cast<int32_t>(std::lround(sig[k] * 0.28 * scale));
			}
			// Warm up mode A for half the buffer
			const int32_t half = static_cast<int32_t>(sig.size() / 4);
			for (int32_t pos = 0; pos < half; pos += kBlockFrames) {
				const int32_t n = std::min(kBlockFrames, half - pos);
				std::span<StereoSample> span{reinterpret_cast<StereoSample*>(buf.data() + pos * 2),
				                             static_cast<size_t>(n)};
				fx.processModFX(span, a.type, uiRateToRaw(35), uiDepthToRaw(40), &postFXVol, nullptr, true,
				                uiSignedToRaw(35), uiSignedToRaw(40), true);
			}
			// Hot switch to mode B on the very next block
			std::span<StereoSample> firstB{reinterpret_cast<StereoSample*>(buf.data() + half * 2),
			                               static_cast<size_t>(kBlockFrames)};
			fx.processModFX(firstB, b.type, uiRateToRaw(35), uiDepthToRaw(40), &postFXVol, nullptr, true,
			                uiSignedToRaw(35), uiSignedToRaw(40), true);
			const auto st = calcStats(buf.data() + half * 2, kBlockFrames * 2, scale, true);
			if (st.peak > maxSwitchPk) {
				maxSwitchPk = st.peak;
				worstPair = b.name;
			}
			if (st.clipFrac > 0.05) {
				flags.push_back(std::string("SWITCH ") + a.name + " -> " + b.name + ": clip=" +
				                std::to_string(st.clipFrac * 100.0) + "% on first block");
			}
		}
		std::printf("  Worst first-block peak after hot switch: %.3f (entering %s)\n", maxSwitchPk, worstPair);
		fx.disableBuffer();
	}

	sdram.shutdown();

	std::printf("\n=== FLAGGED ITEMS (%zu) ===\n", flags.size());
	for (const auto& fl : flags) {
		std::printf(" - %s\n", fl.c_str());
	}
	return 0;
}
