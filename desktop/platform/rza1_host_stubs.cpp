// Bare-metal RZ/A1 hardware, task-manager, USB, NE10, and FatFS::* stubs for the true -m32 desktop UI runner.
// Keeps src/ untouched; all non-hardware firmware code (hid, gui, model, playback, processing, modulation,
// storage, util, dsp, memory) is linked directly from its real compiled .o files.

#include "OSLikeStuff/scheduler_api.h"
#include "definitions_cxx.hpp"
#include "extern.h"
#include "fatfs/fatfs.hpp"
#include "gui/ui/ui.h"
#include "hid/display/display.h"
#include "hid/display/seven_segment.h"
#include "model/song/song.h"
#include "processing/engines/audio_engine.h"
#include "storage/storage_manager.h"
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

// Contiguous virtual SDRAM / heap / stack arena symbols expected by GeneralMemoryAllocator
alignas(64) static uint8_t g_virtual_sdram[48 * 1024 * 1024];
extern "C" {
uint8_t __heap_start[1];
uint8_t __sdram_bss_end[1];
uint8_t __frunk_bss_end[1];
uint8_t __frunk_slack_end[1];
uint8_t program_stack_start[1];
}

// Globals normally defined in src/deluge/deluge.cpp (skipped because it includes hardware pic.h directly)
Song* currentSong = nullptr;
Song* preLoadedSong = nullptr;
bool sdRoutineLock = false;
bool allowSomeUserActionsEvenWhenInCardRoutine = false;
extern "C" uint8_t currentlyAccessingCard = 0;
uint32_t picFirmwareVersion = 37;
uint16_t batteryMV = 4000;
bool spiBusCurrentlySending = false;
uint32_t oledFrameQueueReadPos = 0;
uint32_t oledFrameQueueWritePos = 0;
bool oledWaitingForMessage = false;
bool usbInitializationPeriodComplete = true;
uint8_t midiTxBuffer[1024]{};
uint32_t triggerClockRisingEdgeTimes[16]{};
uint32_t triggerClockRisingEdgesProcessed = 0;
uint32_t triggerClockRisingEdgesReceived = 0;
void* uartItems[8]{};
void* g_p_usb_pipe[16]{};
uint16_t g_usb_hmidi_tmp_ep_tbl[16]{};
uint8_t g_usb_peri_connected = 0;
uint8_t g_usb_usbmode = 0;
uint8_t intc_func_active = 0;

// C++ globals & top-level helpers from deluge.cpp
void batteryLEDBlink() {}
void inputRoutine() {}
bool readButtonsAndPads() { return false; }
__attribute__((weak)) void deleteOldSongBeforeLoadingNew() {}
void setupBlankSong() {}
__attribute__((weak)) void setUIForLoadedSong(Song*) {}
bool isShortPress(uint32_t) { return true; }
namespace Deluge {
void factoryReset() {}
} // namespace Deluge

// Virtual host clock (advances deterministically in tests)
static double g_host_system_time = 0.0;

// C / scheduler / hardware / USB / NE10 / FatFS stubs
extern "C" {
void ENTER_CRITICAL_SECTION() {}
void EXIT_CRITICAL_SECTION() {}
int8_t addOnceTask(TaskHandle, uint8_t, double, const char*, ResourceID) { return 0; }
void unblockTask(int8_t) {}
void yield(RunCondition) {}
bool yieldWithTimeout(RunCondition, double) { return true; }
void runTask(int8_t) {}
double getAverageRunTimeForTask(int8_t) { return 0.0; }
void ignoreForStats() {}

double getSystemTime() { return g_host_system_time; }
uint32_t getSystemTicks() { return static_cast<uint32_t>(g_host_system_time * 1000.0); }
void delayMS(uint32_t ms) { g_host_system_time += static_cast<double>(ms) * 0.001; }
uint32_t msToSlowTimerCount(uint32_t ms) { return ms * 33; }

int32_t R_INTC_Enable(uint16_t) { return 0; }
void R_RSPI_SendBasic32(uint32_t, uint32_t) {}
int32_t R_SFLASH_ByteProgram(uint32_t, uint8_t*, int32_t, uint32_t, uint32_t, uint8_t, uint8_t) { return 0; }
int32_t R_SFLASH_ByteRead(uint32_t, uint8_t*, int32_t, int32_t, int32_t, int32_t, int32_t) { return 0; }
int32_t R_SFLASH_EraseSector(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) { return 0; }

void enableInputBuffer(uint8_t, uint8_t) {}
void setPinAsInput(uint8_t, uint8_t) {}
void setPinAsOutput(uint8_t, uint8_t) {}
void setPinMux(uint8_t, uint8_t, uint8_t) {}
uint8_t readInput(uint8_t, uint8_t) { return 1; }
void setOutputState(uint8_t, uint8_t, bool) {}
void setIRQInterruptBothEdges(uint8_t) {}
void clearIRQInterrupt(uint8_t) {}
void setupAndEnableInterrupt(void (*)(uint32_t), uint16_t, uint8_t) {}
void invalidate_range_all_caches(uintptr_t, uintptr_t) {}

void change_destination_of_send_pipe(int, int, int, int) {}
void enqueueCVMessage(int32_t, uint32_t) {}
void enqueueOLEDFrame(int32_t) {}
void oledRoutine() {}
void routineForSD() {}

void uartFlushIfNotSending(int32_t) {}
bool uartGetChar(int32_t, char*) { return false; }
uint32_t* uartGetCharWithTiming(int32_t, char*) { return nullptr; }
int32_t uartGetTxBufferFullnessByItem(int32_t) { return 0; }
int32_t uartGetTxBufferSpace(int32_t) { return 4096; }
alignas(64) static int32_t g_virtual_ssi_tx[SSI_TX_BUFFER_NUM_SAMPLES * NUM_MONO_OUTPUT_CHANNELS]{};
alignas(64) static int32_t g_virtual_ssi_rx[SSI_RX_BUFFER_NUM_SAMPLES * NUM_MONO_INPUT_CHANNELS]{};
static size_t g_virtual_tx_read_frame = 0;
static size_t g_virtual_rx_write_frame = 0;

void* getRxBufferCurrentPlace() {
	return &g_virtual_ssi_rx[g_virtual_rx_write_frame * NUM_MONO_INPUT_CHANNELS];
}
void* getRxBufferEnd() {
	return &g_virtual_ssi_rx[SSI_RX_BUFFER_NUM_SAMPLES * NUM_MONO_INPUT_CHANNELS];
}
void* getRxBufferStart() { return &g_virtual_ssi_rx[0]; }
void* getTxBufferCurrentPlace() {
	return &g_virtual_ssi_tx[g_virtual_tx_read_frame * NUM_MONO_OUTPUT_CHANNELS];
}
void* getTxBufferEnd() {
	return &g_virtual_ssi_tx[SSI_TX_BUFFER_NUM_SAMPLES * NUM_MONO_OUTPUT_CHANNELS];
}
void* getTxBufferStart() { return &g_virtual_ssi_tx[0]; }
void uartPrint(char const*) {}
void uartPrintln(char const*) {}
void uartPrintNumber(int32_t) {}
void uartPrintlnFloat(float) {}

void usb_cstd_usb_task() {}
uint32_t usb_hstd_get_usb_ip_adr(uint16_t) { return 0; }
void usb_receive_start_rohan_midi(int32_t) {}
void usb_send_start_rohan(int32_t, int32_t, int32_t, int32_t) {}

void* ne10_fft_alloc_r2c_int32(int32_t) { return nullptr; }
void ne10_fft_c2r_1d_int32_neon(void*, void*, void*, int32_t) {}
void ne10_fft_r2c_1d_int32_neon(void*, void*, void*, int32_t) {}
void neon_fm_kernel(int32_t,int32_t,int32_t,int32_t,int32_t,int32_t,int32_t,int32_t) {}

// FatFS internal low-level disk symbols referenced by storage_manager.cpp / audio_file_manager.cpp
int disk_read_without_streaming_first(uint8_t, uint8_t*, uint32_t, uint32_t) { return 0; }
int disk_status(uint8_t) { return 0; }
int disk_write(uint8_t, const uint8_t*, uint32_t, uint32_t) { return 0; }
DWORD clst2sect(FATFS*, DWORD) { return 0; }
FRESULT create_name(DIR*, const TCHAR**) { return FR_OK; }
FRESULT dir_find(DIR*) { return FR_NO_FILE; }
DWORD get_fat_from_fs(FATFS*, DWORD) { return 0; }
DWORD ld_clust(FATFS*, const BYTE*) { return 0; }
DWORD ld_dword(const BYTE*) { return 0; }
FRESULT f_rename(const TCHAR*, const TCHAR*) { return FR_OK; }
FRESULT f_unlink(const TCHAR*) { return FR_OK; }
FRESULT f_utime(const TCHAR*, const FILINFO*) { return FR_OK; }
} // extern "C"

// Real POSIX-backed FatFS::* wrapper implementations (delegates to desktop/fatfs_posix/ff_posix.cpp,
// which serves either a native host directory or Emscripten MEMFS synced via Web File System Access API / OPFS).
extern "C" uint32_t fatfs_posix_register_dir_entry(DIR* dp, const char* fname);

namespace FatFS {
static std::string toNullTerm(std::string_view sv) { return std::string(sv); }
static Error mapFR(FRESULT r) { return static_cast<Error>(r); }

#if !defined(_LIBCPP_VERSION) && __cplusplus >= 202302L
detail_desktop::ExpectedWithTransformError<bool, Error> Filesystem::mount(BYTE opt, char const* path) {
	FRESULT r = f_mount(nullptr, path ? path : "", opt);
	if (r != FR_OK) return std::expected<bool, Error>{std::unexpected(mapFR(r))};
	free_clst = 65536;
	return std::expected<bool, Error>{true};
}
#else
std::expected<bool, Error> Filesystem::mount(BYTE opt, char const* path) {
	FRESULT r = f_mount(nullptr, path ? path : "", opt);
	if (r != FR_OK) return std::unexpected(mapFR(r));
	free_clst = 65536;
	return true;
}
#endif

std::expected<File, Error> File::open(std::string_view path, FileAccessMode mode) {
	File f{};
	std::string p = toNullTerm(path);
	FRESULT r = f_open(&f.file_, p.c_str(), mode);
	if (r != FR_OK) return std::unexpected(mapFR(r));
	return f;
}
std::expected<void, Error> File::close() {
	FRESULT r = f_close(&file_);
	if (r != FR_OK) return std::unexpected(mapFR(r));
	return {};
}
std::expected<std::span<std::byte>, Error> File::read(std::span<std::byte> buffer) {
	UINT br = 0;
	FRESULT r = f_read(&file_, buffer.data(), static_cast<UINT>(buffer.size()), &br);
	if (r != FR_OK) return std::unexpected(mapFR(r));
	return buffer.subspan(0, br);
}
std::expected<unsigned int, Error> File::write(std::span<std::byte> buf) {
	UINT bw = 0;
	FRESULT r = f_write(&file_, buf.data(), static_cast<UINT>(buf.size()), &bw);
	if (r != FR_OK) return std::unexpected(mapFR(r));
	return static_cast<unsigned int>(bw);
}
std::expected<void, Error> File::lseek(size_t offset) {
	FRESULT r = f_lseek(&file_, static_cast<FSIZE_t>(offset));
	if (r != FR_OK) return std::unexpected(mapFR(r));
	return {};
}
std::expected<void, Error> File::truncate() {
	FRESULT r = f_truncate(&file_);
	if (r != FR_OK) return std::unexpected(mapFR(r));
	return {};
}
std::expected<Directory, Error> Directory::open(std::string_view path) {
	Directory d{};
	std::string p = toNullTerm(path);
	FRESULT r = f_opendir(&d.dir_, p.c_str());
	if (r != FR_OK) return std::unexpected(mapFR(r));
	return d;
}
std::expected<void, Error> Directory::close() {
	FRESULT r = f_closedir(&dir_);
	if (r != FR_OK) return std::unexpected(mapFR(r));
	return {};
}
std::expected<FileInfo, Error> Directory::read() {
	FileInfo fno{};
	FRESULT r = f_readdir(&dir_, &fno);
	if (r != FR_OK) return std::unexpected(mapFR(r));
	if (fno.fname[0] == '\0') return std::unexpected(Error::NO_FILE);
	return fno;
}
std::expected<std::pair<FileInfo, FilePointer>, Error> Directory::read_and_get_filepointer() {
	auto res = read();
	if (!res) return std::unexpected(res.error());
	FilePointer fp{};
	fp.sclust = fatfs_posix_register_dir_entry(&dir_, res->fname);
	fp.objsize = res->fsize;
	return std::make_pair(*res, fp);
}
std::expected<void, Error> mkdir(std::string_view path) {
	std::string p = toNullTerm(path);
	FRESULT r = f_mkdir(p.c_str());
	if (r != FR_OK) return std::unexpected(mapFR(r));
	return {};
}
std::expected<FileInfo, Error> stat(std::string_view path) {
	FileInfo fno{};
	std::string p = toNullTerm(path);
	FRESULT r = f_stat(p.c_str(), &fno);
	if (r != FR_OK) return std::unexpected(mapFR(r));
	return fno;
}
} // namespace FatFS

// Expose host clock setter for deterministic UI tests
namespace deluge::desktop {
void setHostSystemTimeMs(uint32_t ms) { g_host_system_time = static_cast<double>(ms) * 0.001; }
void* virtualSdramBase() { return g_virtual_sdram; }
size_t virtualSdramSize() { return sizeof(g_virtual_sdram); }
int32_t* virtualTxBufferStart() { return g_virtual_ssi_tx; }
size_t virtualTxReadFrame() { return g_virtual_tx_read_frame; }
void setVirtualTxReadFrame(size_t frame) { g_virtual_tx_read_frame = frame % SSI_TX_BUFFER_NUM_SAMPLES; }
void advanceVirtualTxReadFrame(size_t frames) {
	g_virtual_tx_read_frame = (g_virtual_tx_read_frame + frames) % SSI_TX_BUFFER_NUM_SAMPLES;
	g_virtual_rx_write_frame = (g_virtual_rx_write_frame + frames) % SSI_RX_BUFFER_NUM_SAMPLES;
}
} // namespace deluge::desktop

extern "C" int putchar(int);
extern "C" void putchar_(char c) {
	putchar(static_cast<unsigned char>(c));
}

#include "memory/general_memory_allocator.h"

extern char emptySpacesMemory[];
extern char emptySpacesMemoryInternal[];
extern char emptySpacesMemoryInternalSmall[];
extern char emptySpacesMemoryGeneral[];
extern char emptySpacesMemoryGeneralSmall[];

// Host-backed constructor: runs the REAL MemoryRegion allocator & Stealable CacheManager
// over g_virtual_sdram (48 MB) instead of hardcoded RZ/A1 physical SDRAM (0x0C000000..0x10000000).
GeneralMemoryAllocator::GeneralMemoryAllocator() : lock(false) {
	uintptr_t base = reinterpret_cast<uintptr_t>(g_virtual_sdram);
	constexpr uintptr_t kStealableSize = 24u * 1024u * 1024u;
	constexpr uintptr_t kExternalSize = 10u * 1024u * 1024u;
	constexpr uintptr_t kExternalSmallSize = 2u * 1024u * 1024u;
	constexpr uintptr_t kInternalSize = 10u * 1024u * 1024u;
	constexpr uintptr_t kInternalSmallSize = 2u * 1024u * 1024u;

	uintptr_t stealable_start = base;
	uintptr_t stealable_end = stealable_start + kStealableSize;
	uintptr_t external_start = stealable_end;
	uintptr_t external_end = external_start + kExternalSize;
	uintptr_t external_small_start = external_end;
	uintptr_t external_small_end = external_small_start + kExternalSmallSize;
	uintptr_t internal_start = external_small_end;
	uintptr_t internal_end = internal_start + kInternalSize;
	uintptr_t internal_small_start = internal_end;
	uintptr_t internal_small_end = internal_small_start + kInternalSmallSize;

	regions[MEMORY_REGION_STEALABLE].name = "stealable";
	regions[MEMORY_REGION_INTERNAL].name = "internal";
	regions[MEMORY_REGION_EXTERNAL].name = "external";
	regions[MEMORY_REGION_EXTERNAL_SMALL].name = "small external";
	regions[MEMORY_REGION_INTERNAL_SMALL].name = "small internal";

	regions[MEMORY_REGION_STEALABLE].setup(emptySpacesMemory, sizeof(EmptySpaceRecord) * 512, stealable_start,
	                                       stealable_end, &cacheManager);
	regions[MEMORY_REGION_EXTERNAL].setup(emptySpacesMemoryGeneral, sizeof(EmptySpaceRecord) * 256, external_start,
	                                      external_end, nullptr);
	regions[MEMORY_REGION_EXTERNAL_SMALL].setup(emptySpacesMemoryGeneralSmall, sizeof(EmptySpaceRecord) * 256,
	                                            external_small_start, external_small_end, nullptr);
	regions[MEMORY_REGION_EXTERNAL_SMALL].minAlign_ = 16;
	regions[MEMORY_REGION_EXTERNAL_SMALL].pivot_ = 64;
	regions[MEMORY_REGION_INTERNAL].setup(emptySpacesMemoryInternal, sizeof(EmptySpaceRecord) * 1024, internal_start,
	                                      internal_end, nullptr);
	regions[MEMORY_REGION_INTERNAL_SMALL].setup(emptySpacesMemoryInternalSmall, sizeof(EmptySpaceRecord) * 256,
	                                            internal_small_start, internal_small_end, nullptr);
	regions[MEMORY_REGION_INTERNAL_SMALL].minAlign_ = 16;
	regions[MEMORY_REGION_INTERNAL_SMALL].pivot_ = 64;
}

// Host stack guard is managed by OS/WASM runtime rather than RZ/A1 program_stack_start.
void GeneralMemoryAllocator::checkStack(char const*) {}

// Hardware timer MMIO for MIDI gate out ISR is a no-op on desktop/WASM.
namespace AudioEngine { void scheduleMidiGateOutISR(size_t) {} }

// Host-safe PRNG seeding (RZ/A1 reads MMIO *TCNT[TIMER_SYSTEM_FAST] at 0xFCFF0000).
extern uint32_t jcong;
void seedRandom() {
	uint32_t ticks = static_cast<uint32_t>(g_host_system_time * 1000000.0);
	jcong = ticks ? ticks : 0x6D2B79F5u;
}
