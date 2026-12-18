// Host-safe replacements for bare-metal RZ/A1 linker sections and SDRAM pool.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#ifndef PLACE_SDRAM_BSS
#define PLACE_SDRAM_BSS
#endif
#ifndef PLACE_SDRAM_DATA
#define PLACE_SDRAM_DATA
#endif
#ifndef PLACE_INTERNAL_RAM
#define PLACE_INTERNAL_RAM
#endif

namespace deluge::desktop {

static constexpr size_t kSimulatedSdramBytes = 64u * 1024u * 1024u; // 64 MB

struct SimulatedSdramPool {
	uint8_t* base{nullptr};
	size_t capacity{kSimulatedSdramBytes};
	size_t used{0};

	bool init() {
		if (!base) {
			base = static_cast<uint8_t*>(std::calloc(1, capacity));
		}
		used = 0;
		return base != nullptr;
	}

	void* alloc(size_t bytes, size_t align = 16) {
		if (!base && !init()) {
			return nullptr;
		}
		size_t aligned = (used + (align - 1)) & ~(align - 1);
		if (aligned + bytes > capacity) {
			return nullptr;
		}
		void* ptr = base + aligned;
		used = aligned + bytes;
		return ptr;
	}

	void shutdown() {
		std::free(base);
		base = nullptr;
		used = 0;
	}
};

} // namespace deluge::desktop
