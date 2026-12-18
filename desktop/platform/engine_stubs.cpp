// Minimal host-only stubs for linking real Deluge DSP and ModFXProcessor object files
// into the headless desktop binary. Real lookuptables.cpp and waves.cpp link directly.
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>

namespace AudioEngine {
int32_t cpuDireness = 0;
bool renderInStereo = true;
} // namespace AudioEngine

int32_t instantTan(int32_t input) {
	constexpr double kScale = 3.14159265358979323846 / 4294967296.0;
	double x = std::clamp(static_cast<double>(input) * kScale, -1.5, 1.5);
	double t = std::tan(x);
	return static_cast<int32_t>(std::clamp(t * 2147483647.0, -2147483648.0, 2147483647.0));
}

int32_t quickLog(uint32_t input) {
	if (input == 0) {
		return 0;
	}
	return static_cast<int32_t>(std::llround(std::log2(static_cast<double>(input)) * (1.0 / 32.0) * 2147483647.0));
}

extern "C" {
void* delugeAlloc(unsigned int requiredSize, bool mayUseOnChipRam) {
	(void)mayUseOnChipRam;
	return std::calloc(1, requiredSize > 0 ? requiredSize : 1);
}
void delugeDealloc(void* address) {
	std::free(address);
}
int8_t addOnceTask(void (*task)(), uint8_t priority, double backOffTime, const char* name, int32_t resource) {
	(void)priority;
	(void)backOffTime;
	(void)name;
	(void)resource;
	if (task) {
		task();
	}
	return 0;
}
}
