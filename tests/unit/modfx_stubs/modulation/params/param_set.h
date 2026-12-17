#pragma once
#include "definitions_cxx.hpp"
#include "modulation/params/param.h"
#include <cstdint>

class UnpatchedParamSet {
public:
	int32_t values[128]{};
	int32_t getValue(int32_t p) const { return (p >= 0 && p < 128) ? values[p] : 0; }
	void setValue(int32_t p, int32_t v) {
		if (p >= 0 && p < 128) {
			values[p] = v;
		}
	}
};
