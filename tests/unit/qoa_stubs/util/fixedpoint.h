#pragma once
#include <algorithm>
#include <cstdint>
template <int Bits>
inline int32_t signed_saturate(int32_t v) {
	constexpr int32_t kMax = (1 << (Bits - 1)) - 1;
	constexpr int32_t kMin = -(1 << (Bits - 1));
	return std::clamp(v, kMin, kMax);
}
