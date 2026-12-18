// Force-included ONLY by desktop x86_64 builds (-include desktop/platform/desktop_compat.h).
// Keeps src/ free of host-compiler/stdlib workarounds.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdlib>

// Satisfy legacy bare min() in dx/env.cpp under libc++
using std::min;

// src/lib/printf.h aliases snprintf to snprintf_ for bare-metal firmware.
#ifndef snprintf_
#define snprintf_ snprintf
#endif
