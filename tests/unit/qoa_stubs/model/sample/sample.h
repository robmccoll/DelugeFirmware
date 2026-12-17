#pragma once
#include <cstdint>
#include <vector>
#include "storage/cluster/cluster.h"

struct SampleCluster {
	Cluster* cluster{nullptr};
	Cluster* getCluster(class Sample*, uint32_t, int32_t, int32_t = 0) { return cluster; }
};

class Sample {
public:
	bool isQoa{true};
	uint32_t lengthInSamples{0};
	uint32_t numChannels{1};
	uint32_t audioDataStartPosBytes{0};
	uint32_t audioDataLengthBytes{0};
	uint32_t qoaFileSizeBytes{0};
	uint32_t qoaFrameSizeBytes{0};
	uint32_t byteDepth{2};
	struct ClusterArray {
		std::vector<SampleCluster> items;
		int32_t getNumElements() const { return static_cast<int32_t>(items.size()); }
		SampleCluster* getElement(int32_t i) { return (i >= 0 && i < (int32_t)items.size()) ? &items[i] : nullptr; }
	} clusters;
};
