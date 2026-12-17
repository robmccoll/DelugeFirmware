#pragma once
#include <cstddef>
#include <cstdint>
#include <cstdlib>
class GeneralMemoryAllocator {
public:
	static GeneralMemoryAllocator& get() {
		static GeneralMemoryAllocator inst;
		return inst;
	}
	void* allocMaxSpeed(uint32_t size, void* = nullptr) { return std::malloc(size); }
	void* allocStealable(uint32_t size, void* = nullptr) { return std::malloc(size); }
	void* allocExternal(size_t size) { return std::malloc(size); }
	void deallocExternal(void* p) { std::free(p); }
	void dealloc(void* p) { std::free(p); }
};
