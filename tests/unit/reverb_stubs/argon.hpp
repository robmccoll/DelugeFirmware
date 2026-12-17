#pragma once
// Minimal scalar 2-lane replacement for ARM NEON ArgonHalf<float> when host-compiling reverb headers.
#include <array>
#include <cstddef>

template <typename T>
struct ArgonHalf {
	std::array<T, 2> v{T{}, T{}};

	constexpr ArgonHalf() = default;
	constexpr ArgonHalf(T scalar) : v{scalar, scalar} {}
	constexpr ArgonHalf(T a, T b) : v{a, b} {}

	static constexpr ArgonHalf Load(const T* p) { return ArgonHalf(p[0], p[1]); }
	constexpr size_t size() const { return 2; }
	constexpr T& operator[](size_t i) { return v[i]; }
	constexpr const T& operator[](size_t i) const { return v[i]; }

	template <typename Fn>
	ArgonHalf each_lane_with_index(Fn&& fn) const {
		ArgonHalf out = *this;
		fn(out.v[0], 0);
		fn(out.v[1], 1);
		return out;
	}

	constexpr ArgonHalf operator+(const ArgonHalf& o) const { return {v[0] + o.v[0], v[1] + o.v[1]}; }
	constexpr ArgonHalf operator-(const ArgonHalf& o) const { return {v[0] - o.v[0], v[1] - o.v[1]}; }
	constexpr ArgonHalf operator*(const ArgonHalf& o) const { return {v[0] * o.v[0], v[1] * o.v[1]}; }

	friend constexpr ArgonHalf operator+(T s, const ArgonHalf& a) { return {s + a.v[0], s + a.v[1]}; }
	friend constexpr ArgonHalf operator-(T s, const ArgonHalf& a) { return {s - a.v[0], s - a.v[1]}; }
	friend constexpr ArgonHalf operator*(T s, const ArgonHalf& a) { return {s * a.v[0], s * a.v[1]}; }
};
