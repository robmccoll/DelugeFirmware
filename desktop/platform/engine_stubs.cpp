// Minimal host-only stubs for linking real Deluge DSP object files into the headless binary.
// Real lookuptables.cpp and waves.cpp link directly; only hardware/utility symbols not yet
// brought into the headless target are stubbed here.
#include <cmath>
#include <cstdint>

namespace AudioEngine {
int32_t cpuDireness = 0;
} // namespace AudioEngine

// Matches src/deluge/util/functions.cpp PRNG seed & math helpers used by Deluge filters.
uint32_t jcong = 380116160u;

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
