#pragma once
#include <cstdint>
class Cluster {
public:
	static constexpr uint32_t size_magnitude = 15;
	static constexpr uint32_t size = 1U << size_magnitude;
	uint8_t data[size]{};
	uint32_t clusterIndex{0};
	bool loaded{true};
	int32_t numReasonsToBeLoaded{1};
	void addReasonToBeLoaded() { numReasonsToBeLoaded++; }
};
