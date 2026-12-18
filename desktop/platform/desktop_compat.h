// Force-included ONLY by desktop host builds (-include desktop/platform/desktop_compat.h).
// Keeps src/ free of host-compiler/stdlib workarounds.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <ranges>
#include <utility>

// Satisfy legacy bare min() in dx/env.cpp under libc++
using std::min;

// src/lib/printf.h aliases snprintf to snprintf_ for bare-metal firmware.
#ifndef snprintf_
#define snprintf_ snprintf
#endif

// Backfill C++23 ranges algorithms missing in Debian bookworm's libstdc++ 12 (firmware uses GCC 14).
#if !defined(_LIBCPP_VERSION) && !defined(__cpp_lib_ranges_contains)
namespace std::ranges {
template <typename R, typename T>
constexpr bool contains(R&& r, const T& value) {
	return std::ranges::find(std::forward<R>(r), value) != std::ranges::end(r);
}
} // namespace std::ranges
#endif

#if !defined(_LIBCPP_VERSION) && !defined(__cpp_lib_ranges_fold)
namespace std::ranges {
template <typename R, typename T, typename F>
constexpr T fold_left(R&& r, T init, F f) {
	for (auto&& elem : r) {
		init = f(std::move(init), std::forward<decltype(elem)>(elem));
	}
	return init;
}
} // namespace std::ranges
#endif

#if !defined(_LIBCPP_VERSION) && !defined(__cpp_lib_ranges_zip)
#include <tuple>
namespace std::ranges::views {
template <typename R1, typename R2>
struct DesktopZip2 {
	R1& r1;
	R2& r2;
	using It1 = decltype(std::begin(r1));
	using It2 = decltype(std::begin(r2));
	struct Iter {
		It1 it1;
		It2 it2;
		bool operator!=(const Iter& o) const { return it1 != o.it1 && it2 != o.it2; }
		Iter& operator++() {
			++it1;
			++it2;
			return *this;
		}
		auto operator*() const { return std::tuple<decltype(*it1), decltype(*it2)>(*it1, *it2); }
	};
	Iter begin() const { return {std::begin(r1), std::begin(r2)}; }
	Iter end() const { return {std::end(r1), std::end(r2)}; }
};
template <typename R1, typename R2>
constexpr auto zip(R1& r1, R2& r2) {
	return DesktopZip2<R1, R2>{r1, r2};
}
} // namespace std::ranges::views
#endif
