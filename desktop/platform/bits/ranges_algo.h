// Desktop shim: on libc++, redirect accidental libstdc++-internal <bits/ranges_algo.h> includes to <algorithm>.
// On libstdc++, forward directly to the real header.
#pragma once
#if defined(_LIBCPP_VERSION)
#include <algorithm>
#else
#include_next <bits/ranges_algo.h>
#endif
