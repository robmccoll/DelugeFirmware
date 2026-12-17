#include "model/mod_controllable/filters/filter_config.h"
#include <cassert>
#include <cstring>
#include <iostream>

int main() {
	// Verify every FilterMode round-trips cleanly through the real filter_config.cpp EnumStringMap
	const FilterMode modes[] = {
	    FilterMode::TRANSISTOR_12DB,
	    FilterMode::TRANSISTOR_24DB,
	    FilterMode::TRANSISTOR_24DB_DRIVE,
	    FilterMode::MS20_LPF,
	    FilterMode::SVF_BAND,
	    FilterMode::SVF_NOTCH,
	    FilterMode::COMB,
	    FilterMode::MORPH,
	    FilterMode::HPLADDER,
	    FilterMode::MS20_HPF,
	    FilterMode::OFF,
	};
	static_assert(sizeof(modes) / sizeof(modes[0]) == kNumFilterModes, "Must test all FilterMode values");

	for (FilterMode m : modes) {
		const char* s = lpfTypeToString(m);
		assert(s != nullptr && std::strlen(s) > 0);
		FilterMode roundTrip = stringToLPFType(s);
		assert(roundTrip == m);
	}

	// Verify all FilterRoute values round-trip cleanly
	const FilterRoute routes[] = {
	    FilterRoute::LOW_TO_HIGH,
	    FilterRoute::PARALLEL,
	    FilterRoute::HIGH_TO_LOW,
	};
	static_assert(sizeof(routes) / sizeof(routes[0]) == kNumFilterRoutes, "Must test all FilterRoute values");

	for (FilterRoute r : routes) {
		const char* s = filterRouteToString(r);
		assert(s != nullptr && std::strlen(s) > 0);
		assert(stringToFilterRoute(s) == r);
	}

	// Verify custom filter names match XML expectations
	assert(std::strcmp(lpfTypeToString(FilterMode::MS20_LPF), "MS20_LPF") == 0);
	assert(std::strcmp(lpfTypeToString(FilterMode::MS20_HPF), "MS20_HPF") == 0);
	assert(std::strcmp(lpfTypeToString(FilterMode::COMB), "Comb") == 0);
	assert(std::strcmp(lpfTypeToString(FilterMode::MORPH), "Morph") == 0);

	std::cout << "PASS: real_filter_config_test (all " << kNumFilterModes << " FilterModes + " << kNumFilterRoutes << " FilterRoutes)\n";
	return 0;
}
