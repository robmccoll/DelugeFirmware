// Headless desktop Deluge prototype runner:
//   - Mounts a host directory as the emulated SD card via the POSIX FatFs shim
//   - Initializes a simulated 64 MB SDRAM pool
//   - Runs real firmware SendBusMatrix + ModFX DSP (BLOOM, TREMOLO, OTT, WHAMMY)
//   - Writes stereo 16-bit WAV output through FatFs (f_open/f_write/f_close)
#include "dsp/send_bus_matrix.h"
#include "dsp/send_bus_ui.h"
#include "fatfs_posix/ff.h"
#include "platform/rza1_stubs.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace {

constexpr int32_t kSampleRate = 44100;
constexpr int32_t kBlockFrames = 128;
constexpr int32_t kNumBlocks = 690; // ~2.0 seconds
constexpr float kTwoPi = 6.2831853071795864769f;

struct WavHeader {
	char riff[4]{'R', 'I', 'F', 'F'};
	uint32_t chunkSize{0};
	char wave[4]{'W', 'A', 'V', 'E'};
	char fmt[4]{'f', 'm', 't', ' '};
	uint32_t fmtSize{16};
	uint16_t audioFormat{1}; // PCM
	uint16_t numChannels{2};
	uint32_t sampleRate{static_cast<uint32_t>(kSampleRate)};
	uint32_t byteRate{static_cast<uint32_t>(kSampleRate * 4)};
	uint16_t blockAlign{4};
	uint16_t bitsPerSample{16};
	char data[4]{'d', 'a', 't', 'a'};
	uint32_t dataSize{0};
};

deluge::dsp::sends::BusFXSlot g_busSlots[deluge::dsp::sends::kNumSendBuses]{};

void processBus(int32_t busIdx, int32_t* interleavedLR, int32_t numFrames) {
	if (busIdx >= 0 && busIdx < deluge::dsp::sends::kNumSendBuses) {
		g_busSlots[busIdx].process(interleavedLR, numFrames);
	}
}

void listEmulatedDir(const char* path) {
	DIR d{};
	if (f_opendir(&d, path) != FR_OK) {
		std::printf("  (cannot open %s)\n", path);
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

	// 1. Mount emulated SD root via POSIX FatFs shim
	if (fatfs_posix_set_root(sdRoot) != FR_OK) {
		std::fprintf(stderr, "ERROR: SD root directory not found: %s\n", sdRoot);
		return 1;
	}
	FATFS fs{};
	if (f_mount(&fs, "0:/", 1) != FR_OK) {
		std::fprintf(stderr, "ERROR: f_mount failed\n");
		return 1;
	}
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

	// 3. Configure 4 real Deluge send buses
	deluge::dsp::sends::SendBusMatrix matrix{};
	g_busSlots[0].params = {deluge::dsp::sends::BusFXKind::BLOOM, 0.35f, 0.80f, 0.50f, 0.55f};
	g_busSlots[1].params = {deluge::dsp::sends::BusFXKind::TREMOLO, 0.50f, 0.85f, 0.70f, 0.45f};
	g_busSlots[2].params = {deluge::dsp::sends::BusFXKind::OTT, 0.25f, 0.75f, 0.50f, 0.50f};
	g_busSlots[3].params = {deluge::dsp::sends::BusFXKind::WHAMMY, 0.15f, 0.90f, 0.95f, 0.40f};
	for (auto& sl : g_busSlots) {
		sl.resetState();
	}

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

	std::array<int32_t, kBlockFrames * 2> src{};
	std::array<int32_t, kBlockFrames * 2> master{};
	std::array<int16_t, kBlockFrames * 2> pcm{};

	uint32_t totalBytes = 0;
	double phase = 0.0;
	float globalPeak = 0.0f;

	for (int32_t blk = 0; blk < kNumBlocks; ++blk) {
		matrix.beginBlock(kBlockFrames);
		std::fill(master.begin(), master.end(), 0);

		const double freq = (blk % 172 < 86) ? 220.0 : 329.6276;
		const double inc = kTwoPi * freq / kSampleRate;
		for (int32_t i = 0; i < kBlockFrames; ++i) {
			float env = std::exp(-static_cast<float>((blk % 86) * kBlockFrames + i) / 7000.0f);
			float s = static_cast<float>(std::sin(phase) + 0.35 * std::sin(2.0 * phase)) * env * 0.4f;
			phase += inc;
			int32_t q = static_cast<int32_t>(std::clamp(s, -1.0f, 1.0f) * 2147483647.0f);
			src[i * 2] = q;
			src[i * 2 + 1] = q;
			master[i * 2] = q / 2;
			master[i * 2 + 1] = q / 2;
		}

		// Route send amounts across all 4 buses
		const float sends[4]{0.65f, 0.40f, 0.35f, 0.25f};
		matrix.addSourceAllBuses(src.data(), kBlockFrames, sends);
		matrix.renderAndMixToMaster(master.data(), kBlockFrames, processBus);

		for (int32_t i = 0; i < kBlockFrames * 2; ++i) {
			float v = std::clamp(static_cast<float>(master[i]) / 2147483647.0f, -1.0f, 1.0f);
			globalPeak = std::max(globalPeak, std::fabs(v));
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

	// 5. Case-insensitive FatFs stat verification (e.g., "render.wav" -> "RENDER.WAV")
	FILINFO st{};
	if (f_stat("render.wav", &st) != FR_OK) {
		std::fprintf(stderr, "ERROR: case-insensitive f_stat failed\n");
		sdram.shutdown();
		return 1;
	}
	std::printf("Wrote %s via FatFs POSIX shim: %llu bytes (matched case-insensitively as '%s'), peak=%.3f\n", outWav,
	            static_cast<unsigned long long>(st.fsize), st.fname, globalPeak);

	sdram.shutdown();
	return 0;
}
