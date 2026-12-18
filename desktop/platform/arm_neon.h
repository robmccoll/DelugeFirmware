// Forward arm_neon.h to SIMDe on non-ARM hosts (e.g. x86_64 desktop builds)
// so both direct NEON callers and Argon share the exact same SIMD types.
#pragma once

#if __has_include(<arm/neon.h>)
#ifndef SIMDE_ARM_NEON_A32V7_ENABLE_NATIVE_ALIASES
#define SIMDE_ARM_NEON_A32V7_ENABLE_NATIVE_ALIASES
#endif
#ifndef SIMDE_ARM_NEON_A32V8_ENABLE_NATIVE_ALIASES
#define SIMDE_ARM_NEON_A32V8_ENABLE_NATIVE_ALIASES
#endif
#ifndef SIMDE_ARM_NEON_A64V8_ENABLE_NATIVE_ALIASES
#define SIMDE_ARM_NEON_A64V8_ENABLE_NATIVE_ALIASES
#endif
#include <arm/neon.h>
#undef __crc32b
#undef __crc32h
#undef __crc32w
#undef __crc32d
#undef __crc32cb
#undef __crc32ch
#undef __crc32cw
#undef __crc32cd
#else
#error "SIMDe headers not found; pass -I<simde>/simde (or -DSIMDE_INCLUDE_DIR=...) for x86_64 desktop builds."
#endif
