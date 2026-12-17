#pragma once
#include <cstdint>
class Cluster;
class Sample;
struct AudioFileManager {
	uint32_t clusterSize{32768};
	uint32_t clusterSizeMagnitude{15};
	Cluster* getClusterFromIndex(Sample* s, uint32_t idx, int32_t loadStyle, uint32_t* outIdx, int32_t prio);
	void removeReasonFromCluster(Cluster& c, const char*) {
		if (c.numReasonsToBeLoaded > 0) c.numReasonsToBeLoaded--;
	}
};
extern AudioFileManager audioFileManager;
constexpr int32_t CLUSTER_ENQUEUE = 0;
constexpr int32_t CLUSTER_LOAD_IMMEDIATELY = 1;
constexpr int32_t CLUSTER_DONT_LOAD = 2;
