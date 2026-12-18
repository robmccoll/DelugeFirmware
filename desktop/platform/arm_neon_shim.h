// Desktop override for src/arm_neon_shim.h: routes directly to SIMDe on non-ARM hosts
// so clang-19 does not redefine float16_t as __fp16 against SIMDe's _Float16.
#pragma once
#include "arm_neon.h"
