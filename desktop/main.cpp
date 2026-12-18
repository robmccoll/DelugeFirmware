#include "fatfs_posix/ff.h"
// Headless desktop Deluge runner (hardware-accurate 0..50 UI parameter paths):
//   - Mounts a host directory as the emulated SD card via POSIX FatFs shim
//   - Initializes a simulated 64 MB SDRAM pool
//   - Runs REAL linked Deluge objects:
//       * renderSuperSaw / renderWavefolder (dsp/oscillators/custom_oscillators.cpp)
//       * SVFilter + LpLadderFilter (dsp/filter/svf.cpp, lpladder.cpp)
//       * SendBusMatrix + 4 real bus FX (BLOOM, TREMOLO, OTT, WHAMMY)
//   - Drives parameters using exact hardware 0..50 UI scaling & asserts round-trip fidelity
//   - Writes stereo 16-bit WAV output through FatFs (f_open/f_write/f_close)
#include "dsp/filter/lpladder.h"
#include "dsp/filter/svf.h"
#include "dsp/oscillators/custom_oscillators.h"
#include "dsp/send_bus_matrix.h"
#include "dsp/send_bus_ui.h"
#include "platform/rza1_stubs.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace {

constexpr int32_t kBlockFrames = 128;
constexpr int32_t kNumBlocks = 690; // ~2.0 seconds

struct WavHeader {
	char riff[4]{'R', 'I', 'F', 'F'};
	uint32_t chunkSize{0};
	char wave[4]{'W', 'A', 'V', 'E'};
	char fmt[4]{'f', 'm', 't', ' '};
	uint32_t fmtSize{16};
	uint16_t audioFormat{1};
	uint16_t numChannels{2};
	uint32_t sampleRate{static_cast<uint32_t>(kSampleRate)};
	uint32_t byteRate{static_cast<uint32_t>(kSampleRate * 4)};
	uint16_t blockAlign{4};
	uint16_t bitsPerSample{16};
	char data[4]{'d', 'a', 't', 'a'};
	uint32_t dataSize{0};
};

// --- Exact hardware 0..50 UI parameter mapping helpers (mirrors bus_fx_menus.h) ---
int32_t uiDepthToRaw(int32_t ui0to50) {
	return static_cast<int32_t>((static_cast<int64_t>(std::clamp(ui0to50, 0, 50)) * 1052266988LL) / 50LL);
}
int32_t rawDepthToUi(int32_t raw) {
	return std::clamp<int32_t>(
	    static_cast<int32_t>(std::lround(std::clamp(static_cast<double>(raw) / 1052266988.0, 0.0, 1.0) * 50.0)), 0, 50);
}
int32_t uiSignedToRaw(int32_t ui0to50) {
	return static_cast<int32_t>((static_cast<int64_t>(std::clamp(ui0to50, 0, 50)) * 4294967295LL) / 50LL - 2147483648LL);
}
int32_t rawSignedToUi(int32_t raw) {
	const double unit = std::clamp((static_cast<double>(raw) + 2147483648.0) / 4294967295.0, 0.0, 1.0);
	return std::clamp<int32_t>(static_cast<int32_t>(std::lround(unit * 50.0)), 0, 50);
}
uint32_t uiPulseWidthToHybrid(int32_t ui0to50) {
	// Matches LOCAL_OSC_A/B_PHASE_WIDTH after lshiftAndSaturate<1>: [0 .. 2^31-1]
	return static_cast<uint32_t>((static_cast<uint64_t>(std::clamp(ui0to50, 0, 50)) * 2147483647ULL) / 50ULL);
}
int32_t uiWaveIndexToHybrid(int32_t ui0to50) {
	// Matches signed hybrid range [-2^30 .. +2^30]
	return static_cast<int32_t>(((static_cast<int64_t>(std::clamp(ui0to50, 0, 50)) - 25LL) * 1073741824LL) / 25LL);
}

bool verifyUiRoundTrips() {
	for (int32_t v = 0; v <= 50; ++v) {
		if (rawDepthToUi(uiDepthToRaw(v)) != v) {
			std::fprintf(stderr, "FAIL: Depth UI round-trip mismatch at %d\n", v);
			return false;
		}
		if (rawSignedToUi(uiSignedToRaw(v)) != v) {
			std::fprintf(stderr, "FAIL: Offset/Feedback UI round-trip mismatch at %d\n", v);
			return false;
		}
	}
	std::printf("Hardware 0..50 UI round-trip checks: Depth 51/51 OK, Offset/Feedback 51/51 OK\n");
	return true;
}

deluge::dsp::sends::BusFXSlot g_busSlots[deluge::dsp::sends::kNumSendBuses]{};

void processBus(int32_t busIdx, int32_t* interleavedLR, int32_t numFrames) {
	if (busIdx >= 0 && busIdx < deluge::dsp::sends::kNumSendBuses) {
		g_busSlots[busIdx].process(interleavedLR, numFrames);
	}
}

void listEmulatedDir(const char* path) {
	DIR d{};
	if (f_opendir(&d, path) != FR_OK) {
		return;
	}
	FILINFO fno{};
	while (f_readdir(&d, &fno) == FR_OK && fno.fname[0] != '\0') {
		std::printf("  [%s] %s (%llu bytes)\n", (fno.fattrib & AM_DIR) ? "DIR" : "FILE", fno.fname,
		            static_cast<unsigned long long>(fno.fsize));
	}
	f_closedir(&d);
}

} // namespace

int main(int argc, char** argv) {
	const char* sdRoot = "/tmp/deluge_sim_sd";
	const char* outWav = "RENDER.WAV";
	for (int i = 1; i < argc; ++i) {
		if (std::strcmp(argv[i], "--sd") == 0 && i + 1 < argc) {
			sdRoot = argv[++i];
		}
		else if (std::strcmp(argv[i], "--out") == 0 && i + 1 < argc) {
			outWav = argv[++i];
		}
	}

	if (!verifyUiRoundTrips()) {
		return 1;
	}

	// 1. Mount emulated SD root via POSIX FatFs shim
	if (fatfs_posix_set_root(sdRoot) != FR_OK) {
		std::fprintf(stderr, "ERROR: SD root directory not found: %s\n", sdRoot);
		return 1;
	}
	FATFS fs{};
	f_mount(&fs, "0:/", 1);
	std::printf("Mounted emulated SD root: %s\n", fatfs_posix_get_root());
	listEmulatedDir("0:/");

	// 2. Initialize simulated 64 MB SDRAM pool
	deluge::desktop::SimulatedSdramPool sdram{};
	if (!sdram.init()) {
		std::fprintf(stderr, "ERROR: failed to allocate simulated SDRAM\n");
		return 1;
	}
	std::printf("Simulated SDRAM pool ready: %zu MB (sizeof(void*)=%zu)\n", sdram.capacity / (1024 * 1024),
	            sizeof(void*));

	// 3. Instantiate REAL Deluge oscillators, filters, and send buses
	uint32_t superSawPhase = 0;
	uint32_t superSawExtra[6]{};
	uint32_t wavefoldPhase = 0;
	deluge::dsp::filter::LpLadderFilter ladderFilter{};
	deluge::dsp::filter::SVFilter svFilter{};
	deluge::dsp::sends::SendBusMatrix matrix{};

	// Configure send buses via 0..50 UI units converted to unit floats
	const auto setBus = [](int idx, deluge::dsp::sends::BusFXKind k, int r, int d, int o, int f) {
		g_busSlots[idx].params = {k, r / 50.0f, d / 50.0f, o / 50.0f, f / 50.0f};
		g_busSlots[idx].resetState();
	};
	setBus(0, deluge::dsp::sends::BusFXKind::BLOOM, 18, 40, 25, 28);
	setBus(1, deluge::dsp::sends::BusFXKind::TREMOLO, 25, 42, 35, 22);
	setBus(2, deluge::dsp::sends::BusFXKind::OTT, 12, 38, 25, 25);
	setBus(3, deluge::dsp::sends::BusFXKind::WHAMMY, 8, 45, 48, 20);

	// 4. Open output WAV through FatFs
	FIL wavFile{};
	if (f_open(&wavFile, outWav, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) {
		std::fprintf(stderr, "ERROR: f_open(%s) failed\n", outWav);
		sdram.shutdown();
		return 1;
	}
	WavHeader hdr{};
	UINT bw = 0;
	f_write(&wavFile, &hdr, sizeof(hdr), &bw);

	std::array<int32_t, kBlockFrames> monoOscA{};
	std::array<int32_t, kBlockFrames> monoOscB{};
	std::array<int32_t, kBlockFrames * 2> srcStereo{};
	std::array<int32_t, kBlockFrames * 2> master{};
	std::array<int16_t, kBlockFrames * 2> pcm{};

	uint32_t totalBytes = 0;
	float oscAPeak = 0.0f;
	float oscBPeak = 0.0f;
	float ladderPeak = 0.0f;
	float svfPeak = 0.0f;
	float masterPeak = 0.0f;

	for (int32_t blk = 0; blk < kNumBlocks; ++blk) {
		matrix.beginBlock(kBlockFrames);
		std::fill(monoOscA.begin(), monoOscA.end(), 0);
		std::fill(monoOscB.begin(), monoOscB.end(), 0);

		const double tNorm = static_cast<double>(blk) / static_cast<double>(kNumBlocks);
		// Sweep hardware 0..50 UI values over 2 seconds
		const int32_t uiPw = static_cast<int32_t>(std::lround(5.0 + 40.0 * tNorm));        // 5 -> 45
		const int32_t uiMorph = static_cast<int32_t>(std::lround(5.0 + 45.0 * tNorm));     // 5 -> 50
		const int32_t uiCutoff = static_cast<int32_t>(std::lround(12.0 + 30.0 * tNorm));   // 12 -> 42
		const int32_t uiRes = 24;

		const double noteHz = (blk % 172 < 86) ? 110.0 : 164.8138;
		const uint32_t phaseInc = static_cast<uint32_t>((noteHz / kSampleRate) * 4294967296.0);

		// Render REAL SuperSaw + Wavefolder through hardware hybrid parameter scaling
		deluge::dsp::renderSuperSaw(superSawExtra, &superSawPhase, 1 << 28, monoOscA.data(), kBlockFrames, phaseInc,
		                            uiPulseWidthToHybrid(uiPw), uiWaveIndexToHybrid(uiMorph), true, 0);
		deluge::dsp::renderWavefolder(&wavefoldPhase, 1 << 28, monoOscB.data(), kBlockFrames, phaseInc * 2,
		                              uiPulseWidthToHybrid(uiPw), uiWaveIndexToHybrid(uiMorph), true, 0);

		// Build stereo source (Osc A left, Osc B right)
		for (int32_t i = 0; i < kBlockFrames; ++i) {
			oscAPeak = std::max(oscAPeak, std::fabs(monoOscA[i] / 2147483648.0f));
			oscBPeak = std::max(oscBPeak, std::fabs(monoOscB[i] / 2147483648.0f));
			srcStereo[i * 2] = monoOscA[i];
			srcStereo[i * 2 + 1] = monoOscB[i];
		}

		// Configure and run REAL LpLadderFilter (stereo) on first half, SVFilter on second half
		const int32_t freqQ31 = static_cast<int32_t>((static_cast<int64_t>(uiCutoff) * 900000000LL) / 50LL + 100000000LL);
		const int32_t resQ31 = static_cast<int32_t>((static_cast<int64_t>(uiRes) * 1073741824LL) / 50LL);
		if (blk < kNumBlocks / 2) {
			ladderFilter.setConfig(freqQ31, resQ31, FilterMode::TRANSISTOR_24DB, 0, 1 << 29);
			ladderFilter.doFilterStereo(srcStereo.data(), srcStereo.data() + kBlockFrames * 2);
			for (int32_t i = 0; i < kBlockFrames * 2; ++i) {
				ladderPeak = std::max(ladderPeak, std::fabs(srcStereo[i] / 2147483648.0f));
			}
		}
		else {
			svFilter.setConfig(freqQ31, resQ31, FilterMode::SVF_BAND, 0, 1 << 29);
			svFilter.doFilterStereo(srcStereo.data(), srcStereo.data() + kBlockFrames * 2);
			for (int32_t i = 0; i < kBlockFrames * 2; ++i) {
				svfPeak = std::max(svfPeak, std::fabs(srcStereo[i] / 2147483648.0f));
			}
		}

		std::copy(srcStereo.begin(), srcStereo.end(), master.begin());
		const float sends[4]{0.55f, 0.35f, 0.30f, 0.20f};
		matrix.addSourceAllBuses(srcStereo.data(), kBlockFrames, sends);
		matrix.renderAndMixToMaster(master.data(), kBlockFrames, processBus);

		for (int32_t i = 0; i < kBlockFrames * 2; ++i) {
			float v = std::clamp(static_cast<float>(master[i]) / 2147483647.0f, -1.0f, 1.0f);
			masterPeak = std::max(masterPeak, std::fabs(v));
			pcm[i] = static_cast<int16_t>(std::lround(v * 32767.0f));
		}
		f_write(&wavFile, pcm.data(), static_cast<UINT>(pcm.size() * sizeof(int16_t)), &bw);
		totalBytes += bw;
	}

	hdr.dataSize = totalBytes;
	hdr.chunkSize = 36 + totalBytes;
	f_lseek(&wavFile, 0);
	f_write(&wavFile, &hdr, sizeof(hdr), &bw);
	f_close(&wavFile);

	std::printf("Real DSP peaks: SuperSaw=%.3f Wavefolder=%.3f LpLadder=%.3f SVF=%.3f Master=%.3f\n", oscAPeak, oscBPeak,
	            ladderPeak, svfPeak, masterPeak);
	std::printf("Wrote %s via FatFs POSIX shim: %u bytes\n", outWav, totalBytes + 44u);

	sdram.shutdown();
	return (oscAPeak > 0.01f && oscBPeak > 0.01f && ladderPeak > 0.01f && svfPeak > 0.01f && masterPeak > 0.01f) ? 0 : 2;
}
