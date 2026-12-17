#pragma once
#include <cstdint>
#include <cstdlib>
inline void* delugeAlloc(size_t n, bool = false) { return std::malloc(n); }
inline void delugeDealloc(void* p) { std::free(p); }
