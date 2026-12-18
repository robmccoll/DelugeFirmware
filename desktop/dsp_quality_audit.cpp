// Canonical-signal DSP quality audit renderer (float32 captures for Python FFT/STFT analysis)
// Links directly against real Deluge objects:
//   - src/deluge/dsp/oscillators/custom_oscillators.cpp (all 9 custom oscillators)
//   - src/deluge/model/mod_controllable/ModFXProcessor.cpp (all 32 active ModFX modes)
//   - src/deluge/dsp/filter/{lpladder,hpladder,ms20,svf,comb,morph}.cpp (all 6 filter classes)
#include "dsp/filter/comb.h"
#include "dsp/filter/hpladder.h"
#include "dsp/filter/lpladder.h"
#include "dsp/filter/morph.h"
#include "dsp/filter/ms20.h"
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
#include <string>
#include <sys/stat.h>
#include <vector>

namespace {

constexpr int32_t kBlockFrames = 128;
constexpr const char* kOutDir = "/tmp/dsp_audit";

// Exact hardware 0..50 UI scaling helpers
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

void writeF32(const std::string& name, const std::vector<float>& data) {
	std::string path = std::string(kOutDir) + "/" + name + ".f32";
	FILE* f = std::fopen(path.c_str(), "wb");
	if (!f) {
		std::fprintf(stderr, "ERROR: cannot write %s\n", path.c_str());
		return;
	}
	std::fwrite(data.data(), sizeof(float), data.size(), f);
	std::fclose(f);
}

std::vector<float> int32ToFloat(const std::vector<int32_t>& buf, double scale) {
	std::vector<float> out(buf.size());
	const double inv = 1.0 / scale;
	for (size_t i = 0; i < buf.size(); ++i) {
		out[i] = static_cast<float>(static_cast<double>(buf[i]) * inv);
	}
	return out;
}

// Deterministic xorshift32 noise in [-1, 1]
float nextNoise(uint32_t& s) {
	s ^= s << 13;
	s ^= s >> 17;
	s ^= s << 5;
	return static_cast<float>(static_cast<int32_t>(s)) / 2147483648.0f;
}

// --- Oscillators ---
template <typename RenderFn>
void auditOsc(const char* name, RenderFn fn) {
	constexpr int32_t kN = 16384; // ~371 ms at 44.1 kHz
	const int32_t amp = 1 << 28;

	// 1. 220 Hz low/mid, morph=0 and morph=50
	for (int32_t morph : {0, 50}) {
		std::vector<int32_t> buf(kN, 0);
		uint32_t inc = static_cast<uint32_t>((220.0 / kSampleRate) * 4294967296.0);
		fn(buf.data(), kN, amp, inc, 25, morph, inc * static_cast<uint32_t>(kN));
		writeF32(std::string("osc_") + name + "_220_m" + std::to_string(morph), int32ToFloat(buf, 2147483648.0));
	}
	// 2. 3520 Hz high note (aliasing check)
	{
		std::vector<int32_t> buf(kN, 0);
		uint32_t inc = static_cast<uint32_t>((3520.0 / kSampleRate) * 4294967296.0);
		fn(buf.data(), kN, amp, inc, 25, 37, inc * static_cast<uint32_t>(kN));
		writeF32(std::string("osc_") + name + "_3520_m37", int32ToFloat(buf, 2147483648.0));
	}
	// 3. Live 0->50 morph ramp in 128-frame blocks at 220 Hz (zipper noise check, phase continuous)
	{
		constexpr int32_t kBlocks = 128; // 16384 frames
		std::vector<int32_t> buf(kBlocks * kBlockFrames, 0);
		uint32_t inc = static_cast<uint32_t>((220.0 / kSampleRate) * 4294967296.0);
		uint32_t phase = 0;
		for (int32_t b = 0; b < kBlocks; ++b) {
			phase += inc * static_cast<uint32_t>(kBlockFrames);
			int32_t morph = (b * 50) / (kBlocks - 1);
			fn(buf.data() + b * kBlockFrames, kBlockFrames, amp, inc, 25, morph, phase);
		}
		writeF32(std::string("osc_") + name + "_ramp", int32ToFloat(buf, 2147483648.0));
	}
}

void auditAllOscillators() {
	auditOsc("KarplusStrong", [](int32_t* out, int32_t n, int32_t amp, uint32_t inc, int32_t pw, int32_t m, uint32_t endPhase) {
		(void)endPhase;
		deluge::dsp::KarplusState st{};
		st.excite(100, 12345u);
		deluge::dsp::renderKarplusStrong(&st, amp, out, n, inc, uiPulseWidthToHybrid(pw), uiWaveIndexToHybrid(m), true,
		                                 0);
	});
	auditOsc("SuperSaw", [](int32_t* out, int32_t n, int32_t amp, uint32_t inc, int32_t pw, int32_t m, uint32_t endPhase) {
		uint32_t p = endPhase, extra[6]{};
		deluge::dsp::renderSuperSaw(extra, &p, amp, out, n, inc, uiPulseWidthToHybrid(pw), uiWaveIndexToHybrid(m), true,
		                            0);
	});
	auditOsc("MorphOsc", [](int32_t* out, int32_t n, int32_t amp, uint32_t inc, int32_t pw, int32_t m, uint32_t endPhase) {
		uint32_t p = endPhase;
		deluge::dsp::renderMorphOsc(&p, amp, out, n, inc, uiPulseWidthToHybrid(pw), uiWaveIndexToHybrid(m), true, 0);
	});
	auditOsc("FormantOsc", [](int32_t* out, int32_t n, int32_t amp, uint32_t inc, int32_t pw, int32_t m, uint32_t endPhase) {
		uint32_t p = endPhase;
		deluge::dsp::renderFormantOsc(&p, amp, out, n, inc, uiPulseWidthToHybrid(pw), uiWaveIndexToHybrid(m), true, 0);
	});
	auditOsc("AdditiveOsc", [](int32_t* out, int32_t n, int32_t amp, uint32_t inc, int32_t pw, int32_t m, uint32_t endPhase) {
		uint32_t p = endPhase;
		deluge::dsp::renderAdditiveOsc(&p, amp, out, n, inc, uiPulseWidthToHybrid(pw), uiWaveIndexToHybrid(m), true, 0);
	});
	auditOsc("PhaseDistortion", [](int32_t* out, int32_t n, int32_t amp, uint32_t inc, int32_t pw, int32_t m, uint32_t endPhase) {
		uint32_t p = endPhase;
		deluge::dsp::renderPhaseDistortion(&p, amp, out, n, inc, uiPulseWidthToHybrid(pw), uiWaveIndexToHybrid(m),
		                                   true, 0);
	});
	auditOsc("Wavefolder", [](int32_t* out, int32_t n, int32_t amp, uint32_t inc, int32_t pw, int32_t m, uint32_t endPhase) {
		uint32_t p = endPhase;
		deluge::dsp::renderWavefolder(&p, amp, out, n, inc, uiPulseWidthToHybrid(pw), uiWaveIndexToHybrid(m), true, 0);
	});
	auditOsc("ModalOsc", [](int32_t* out, int32_t n, int32_t amp, uint32_t inc, int32_t pw, int32_t m, uint32_t endPhase) {
		(void)endPhase;
		deluge::dsp::ModalState st{};
		st.excite(100, 12345u);
		deluge::dsp::renderModalOsc(&st, amp, out, n, inc, uiPulseWidthToHybrid(pw), uiWaveIndexToHybrid(m), true, 0);
	});
	auditOsc("GranularOsc", [](int32_t* out, int32_t n, int32_t amp, uint32_t inc, int32_t pw, int32_t m, uint32_t endPhase) {
		(void)endPhase;
		deluge::dsp::GranularState st{};
		st.init(100, 12345u);
		deluge::dsp::renderGranularOsc(&st, amp, out, n, inc, uiPulseWidthToHybrid(pw), uiWaveIndexToHybrid(m), true, 0);
	});
}

// --- Filters ---
template <typename FilterT>
void auditFilter(const char* name, FilterMode mode) {
	constexpr int32_t kN = 16384;
	std::vector<int32_t> noise(kN * 2);
	uint32_t rng = 0x13579BDFu;
	for (int32_t i = 0; i < kN; ++i) {
		int32_t s = static_cast<int32_t>(std::lround(nextNoise(rng) * 0.25f * 2147483647.0f));
		noise[i * 2] = s;
		noise[i * 2 + 1] = s;
	}
	for (int32_t cut : {10, 25, 42}) {
		FilterT flt{};
		auto buf = noise;
		// curveFrequency() applies lshiftAndSaturate<5>, so real range is 0..67,108,863 (~20 Hz..20 kHz)
		const int32_t freqQ31 = static_cast<int32_t>(std::lround(1500000.0 * std::pow(35.0, static_cast<double>(cut) / 50.0)));
		// raw res is 0..536,870,896 (4*res < ONE_Q31)
		const int32_t resQ31 = static_cast<int32_t>((20LL * 500000000LL) / 50LL);
		for (int32_t pos = 0; pos < kN; pos += kBlockFrames) {
			int32_t* p = buf.data() + pos * 2;
			flt.setConfig(freqQ31, resQ31, mode, 0, 1 << 29);
			flt.doFilterStereo(p, p + kBlockFrames * 2);
		}
		writeF32(std::string("flt_") + name + "_c" + std::to_string(cut), int32ToFloat(buf, 2147483648.0));
	}
}

void auditAllFilters() {
	auditFilter<deluge::dsp::filter::LpLadderFilter>("LpLadder24", FilterMode::TRANSISTOR_24DB);
	auditFilter<deluge::dsp::filter::HpLadderFilter>("HpLadder", FilterMode::HPLADDER);
	auditFilter<deluge::dsp::filter::MS20Filter>("MS20_LPF", FilterMode::MS20_LPF);
	auditFilter<deluge::dsp::filter::MS20Filter>("MS20_HPF", FilterMode::MS20_HPF);
	auditFilter<deluge::dsp::filter::SVFilter>("SVF_BAND", FilterMode::SVF_BAND);
	auditFilter<deluge::dsp::filter::SVFilter>("SVF_NOTCH", FilterMode::SVF_NOTCH);
	auditFilter<deluge::dsp::filter::CombFilter>("Comb", FilterMode::COMB);
	auditFilter<deluge::dsp::filter::MorphFilter>("Morph", FilterMode::MORPH);
}

// --- ModFX ---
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

void runModFXSignal(ModFXProcessor& fx, const ModFXEntry& e, const std::vector<float>& inStereo, int32_t rateUi,
                    int32_t depthUi, int32_t offUi, int32_t fbUi, const char* tag, bool rampDepth = false) {
	const double scale = e.usesBus24 ? 8388608.0 : 2147483648.0;
	const int32_t frames = static_cast<int32_t>(inStereo.size() / 2);
	std::vector<int32_t> buf(inStereo.size());
	for (size_t i = 0; i < inStereo.size(); ++i) {
		buf[i] = static_cast<int32_t>(std::lround(inStereo[i] * 0.35 * scale));
	}
	fx.resetMemory();
	fx.setupBuffer();
	int32_t postFXVol = 1 << 30;
	const int32_t rate = uiRateToRaw(rateUi);
	const int32_t offset = uiSignedToRaw(offUi);
	const int32_t feedback = uiSignedToRaw(fbUi);

	for (int32_t pos = 0; pos < frames; pos += kBlockFrames) {
		const int32_t n = std::min(kBlockFrames, frames - pos);
		int32_t dUi = depthUi;
		if (rampDepth) {
			dUi = static_cast<int32_t>((static_cast<int64_t>(pos) * 50LL) / std::max(1, frames - 1));
		}
		std::span<StereoSample> span{reinterpret_cast<StereoSample*>(buf.data() + pos * 2), static_cast<size_t>(n)};
		fx.processModFX(span, e.type, rate, uiDepthToRaw(dUi), &postFXVol, nullptr, true, offset, feedback, true);
	}
	writeF32(std::string("fx_") + e.name + "_" + tag, int32ToFloat(buf, scale));
}

void auditAllModFX() {
	constexpr int32_t kSineFrames = 22050;  // 0.5 s
	constexpr int32_t kBurstFrames = 33075; // 0.25 s burst + 0.5 s silence
	constexpr int32_t kNoiseFrames = 22050; // 0.5 s

	std::vector<float> sine440(kSineFrames * 2);
	for (int32_t i = 0; i < kSineFrames; ++i) {
		float v = std::sin(2.0f * static_cast<float>(M_PI) * 440.0f * static_cast<float>(i) / kSampleRate);
		sine440[i * 2] = v;
		sine440[i * 2 + 1] = v;
	}
	std::vector<float> burst(kBurstFrames * 2, 0.0f);
	for (int32_t i = 0; i < 11025; ++i) {
		float env = 1.0f;
		if (i < 128) {
			env = static_cast<float>(i) / 128.0f;
		}
		else if (i > 10897) {
			env = static_cast<float>(11025 - i) / 128.0f;
		}
		float v = env * std::sin(2.0f * static_cast<float>(M_PI) * 220.0f * static_cast<float>(i) / kSampleRate);
		burst[i * 2] = v;
		burst[i * 2 + 1] = v;
	}
	std::vector<float> noise(kNoiseFrames * 2);
	uint32_t rng = 0xDEADBEEFu;
	for (int32_t i = 0; i < kNoiseFrames; ++i) {
		float v = nextNoise(rng);
		noise[i * 2] = v;
		noise[i * 2 + 1] = nextNoise(rng);
	}

	ModFXProcessor fx{};
	for (const auto& e : kModFXList) {
		// Standard musical test point: rate=25, depth=35, offset=30 (latches FREEZE if >=25), feedback=28
		runModFXSignal(fx, e, sine440, 25, 35, 30, 28, "sine");
		runModFXSignal(fx, e, burst, 25, 35, 30, 28, "burst");
		runModFXSignal(fx, e, noise, 25, 35, 30, 28, "noise");
		runModFXSignal(fx, e, sine440, 25, 0, 30, 28, "ramp", true);
	}
	fx.disableBuffer();
}

} // namespace

int main() {
	mkdir(kOutDir, 0755);
	deluge::desktop::SimulatedSdramPool sdram{};
	if (!sdram.init()) {
		std::fprintf(stderr, "ERROR: SDRAM init failed\n");
		return 1;
	}
	auditAllOscillators();
	auditAllFilters();
	auditAllModFX();
	sdram.shutdown();
	std::printf("Wrote DSP quality audit captures to %s\n", kOutDir);
	return 0;
}
