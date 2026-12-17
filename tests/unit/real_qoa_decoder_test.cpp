#include "model/sample/qoa_decoder.h"
#include "model/sample/sample.h"
#include "storage/audio/audio_file_manager.h"
#include "storage/cluster/cluster.h"
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <vector>

AudioFileManager audioFileManager;

Cluster* AudioFileManager::getClusterFromIndex(Sample* s, uint32_t idx, int32_t, uint32_t*, int32_t) {
	if (!s || idx >= static_cast<uint32_t>(s->clusters.items.size())) {
		return nullptr;
	}
	return s->clusters.items[idx].cluster;
}

using namespace deluge::model::sample;

static void writeBE32(uint8_t* p, uint32_t v) {
	p[0] = (v >> 24) & 0xff;
	p[1] = (v >> 16) & 0xff;
	p[2] = (v >> 8) & 0xff;
	p[3] = v & 0xff;
}

static void writeBE64(uint8_t* p, uint64_t v) {
	for (int i = 0; i < 8; i++) {
		p[i] = (v >> ((7 - i) * 8)) & 0xff;
	}
}

static void testRealParseQoaHeader() {
	uint8_t hdr[16]{};
	writeBE32(hdr, kQoaMagic);
	writeBE32(hdr + 4, 44100);
	uint64_t fhdr = (uint64_t(2) << 56) | (uint64_t(44100) << 32) | (uint64_t(5120) << 16) | qoaFrameSizeBytes(2);
	writeBE64(hdr + 8, fhdr);

	QoaHeaderInfo info{};
	assert(parseQoaHeader(hdr, sizeof(hdr), info));
	assert(info.totalSamples == 44100);
	assert(info.sampleRate == 44100);
	assert(info.numChannels == 2);

	// Too short
	assert(!parseQoaHeader(hdr, 12, info));
	// Bad magic
	hdr[0] = 'X';
	assert(!parseQoaHeader(hdr, sizeof(hdr), info));
	hdr[0] = 'q';
	// 0 samples (streaming) rejected
	writeBE32(hdr + 4, 0);
	assert(!parseQoaHeader(hdr, sizeof(hdr), info));
	writeBE32(hdr + 4, 100);
	// 3 channels rejected
	uint64_t badCh = (uint64_t(3) << 56) | (uint64_t(44100) << 32);
	writeBE64(hdr + 8, badCh);
	assert(!parseQoaHeader(hdr, sizeof(hdr), info));
	std::cout << "PASS: testRealParseQoaHeader\n";
}

static void testRealDecodeSliceChannel() {
	int32_t h[kQoaLmsLen]{0, 0, 0, 0};
	int32_t w[kQoaLmsLen]{0, 0, -8192, 16384};
	// sf = 0 -> dequantTab[0] = {1, -1, 3, -3, 5, -5, 7, -7}, all quantized = 0 -> residual = +1
	uint64_t slice = 0;
	int16_t out[kQoaSliceLen]{};
	qoaDecodeSliceChannel(slice, h, w, out, kQoaSliceLen, 1);
	assert(out[0] == 1);
	// History & weights updated non-trivially
	assert(h[3] == out[kQoaSliceLen - 1]);
	assert(out[19] != 0);
	std::cout << "PASS: testRealDecodeSliceChannel\n";
}

static void testRealStreamForwardReverseAndRange() {
	// Build a valid 1-frame mono QOA file (1280 samples = 64 slices) inside a Cluster
	constexpr uint32_t numSamples = 1280;
	constexpr uint32_t frameBytes = qoaFrameSizeBytes(1);
	constexpr uint32_t fileBytes = kQoaFileHeaderSize + frameBytes;
	assert(fileBytes <= 32768);

	Cluster c;
	std::memset(c.data, 0, sizeof(c.data));
	writeBE32(c.data, kQoaMagic);
	writeBE32(c.data + 4, numSamples);
	uint64_t fhdr = (uint64_t(1) << 56) | (uint64_t(44100) << 32) | (uint64_t(numSamples) << 16) | frameBytes;
	writeBE64(c.data + 8, fhdr);
	// Initial LMS weights (4x int16 BE after 4x int16 BE history)
	uint8_t* wptr = c.data + 16 + 8;
	int16_t initW[4] = {0, 0, -8192, 16384};
	for (int i = 0; i < 4; i++) {
		wptr[i * 2] = (uint8_t)((uint16_t)initW[i] >> 8);
		wptr[i * 2 + 1] = (uint8_t)((uint16_t)initW[i] & 0xff);
	}
	// Fill slices with distinct sf/quantized patterns so forward vs reverse match is non-trivial
	uint8_t* sptr = c.data + 16 + 16;
	for (uint32_t s = 0; s < 64; s++) {
		uint64_t sl = (uint64_t(s & 0x3) << 60);
		for (int i = 0; i < 20; i++) {
			sl |= uint64_t((s + i) & 0x7) << (60 - 3 * (i + 1));
		}
		writeBE64(sptr + s * 8, sl);
	}

	Sample sample;
	sample.lengthInSamples = numSamples;
	sample.numChannels = 1;
	sample.audioDataStartPosBytes = kQoaFileHeaderSize;
	sample.audioDataLengthBytes = frameBytes;
	sample.qoaFileSizeBytes = fileBytes;
	sample.qoaFrameSizeBytes = frameBytes;
	sample.isQoa = true;
	sample.clusters.items.push_back(SampleCluster{&c});

	Cluster* clusters[2]{&c, nullptr};

	// Decode full range using qoaDecodeSampleRange
	std::vector<int16_t> rangePcm(numSamples, 0);
	uint32_t decoded = qoaDecodeSampleRange(&sample, 0, numSamples, rangePcm.data(), true);
	assert(decoded == numSamples);

	// Stream forward sample-by-sample and verify bit-exact match
	QoaStreamState st;
	st.reset();
	for (uint32_t i = 0; i < numSamples; i++) {
		int16_t l = 0, r = 0;
		assert(st.readNextSample(&sample, 1, 1, clusters, 0, 0, l, r));
		assert(l == rangePcm[i] && r == rangePcm[i]);
	}

	// Stream reverse across checkpoint boundary (slice 32) and verify bit-exact match
	st.reset();
	st.currentSamplePos = numSamples - 1;
	for (int32_t i = static_cast<int32_t>(numSamples) - 1; i >= 0; i--) {
		int16_t l = 0, r = 0;
		assert(st.readNextSample(&sample, 1, -1, clusters, 0, 0, l, r));
		assert(l == rangePcm[i] && r == rangePcm[i]);
	}
	std::cout << "PASS: testRealStreamForwardReverseAndRange\n";
}


static void testRealStereoCrossClusterAndUnloaded() {
	// Stereo QOA frame size = 8 + (4*4*2) + (256*8*2) = 4136 bytes.
	// 8 full frames = 8 * 4136 = 33088 bytes > 32768 cluster size!
	// So frame 7 straddles the 32768-byte Cluster boundary!
	constexpr uint32_t numFrames = 8;
	constexpr uint32_t numSamples = numFrames * kQoaFrameLen;
	constexpr uint32_t frameBytes = qoaFrameSizeBytes(2);
	constexpr uint32_t fileBytes = kQoaFileHeaderSize + numFrames * frameBytes;
	static_assert(fileBytes > Cluster::size, "Must span at least 2 clusters");
	static_assert(fileBytes <= 2 * Cluster::size, "Fits in 2 clusters");

	std::vector<uint8_t> fileBuf(fileBytes, 0);
	writeBE32(fileBuf.data(), kQoaMagic);
	writeBE32(fileBuf.data() + 4, numSamples);
	for (uint32_t fr = 0; fr < numFrames; fr++) {
		uint8_t* fp = fileBuf.data() + kQoaFileHeaderSize + fr * frameBytes;
		uint64_t fhdr = (uint64_t(2) << 56) | (uint64_t(44100) << 32) | (uint64_t(kQoaFrameLen) << 16) | frameBytes;
		writeBE64(fp, fhdr);
		// LMS history (0) & weights for L and R
		int16_t initW[4] = {0, 0, -8192, 16384};
		for (int ch = 0; ch < 2; ch++) {
			uint8_t* wptr = fp + 8 + ch * 16 + 8;
			for (int i = 0; i < 4; i++) {
				wptr[i * 2] = (uint8_t)((uint16_t)initW[i] >> 8);
				wptr[i * 2 + 1] = (uint8_t)((uint16_t)initW[i] & 0xff);
			}
		}
		uint8_t* sptr = fp + 8 + 32;
		for (uint32_t s = 0; s < kQoaSlicesPerFrame; s++) {
			for (int ch = 0; ch < 2; ch++) {
				uint64_t sl = uint64_t((fr + s + ch) & 0x3) << 60;
				for (int i = 0; i < 20; i++) {
					sl |= uint64_t((fr * 3 + s + i + ch * 2) & 0x7) << (60 - 3 * (i + 1));
				}
				writeBE64(sptr + (s * 2 + ch) * 8, sl);
			}
		}
	}

	Cluster c0, c1;
	c0.clusterIndex = 0;
	c1.clusterIndex = 1;
	std::memcpy(c0.data, fileBuf.data(), Cluster::size);
	std::memcpy(c1.data, fileBuf.data() + Cluster::size, fileBytes - Cluster::size);

	Sample sample;
	sample.isQoa = true;
	sample.lengthInSamples = numSamples;
	sample.numChannels = 2;
	sample.audioDataStartPosBytes = kQoaFileHeaderSize;
	sample.audioDataLengthBytes = numFrames * frameBytes;
	sample.qoaFileSizeBytes = fileBytes;
	sample.qoaFrameSizeBytes = frameBytes;
	sample.clusters.items.push_back(SampleCluster{&c0});
	sample.clusters.items.push_back(SampleCluster{&c1});

	// Decode the last 2 frames (straddling the 32768-byte cluster boundary) via qoaDecodeSampleRange
	constexpr uint32_t testStart = (numFrames - 2) * kQoaFrameLen;
	constexpr uint32_t testLen = 2 * kQoaFrameLen;
	std::vector<int16_t> rangePcm(testLen * 2, 0);
	uint32_t decoded = qoaDecodeSampleRange(&sample, testStart, testLen, rangePcm.data(), true);
	assert(decoded == testLen);

	// Stream forward across the frame & cluster boundary and verify bit-exact L/R match
	Cluster* clusters[2]{&c0, &c1};
	QoaStreamState st;
	st.reset();
	st.currentSamplePos = testStart;
	for (uint32_t i = 0; i < testLen; i++) {
		int16_t l = 0, r = 0;
		assert(st.readNextSample(&sample, 2, 1, clusters, 1, 0, l, r));
		assert(l == rangePcm[i * 2] && r == rangePcm[i * 2 + 1]);
	}

	// Out-of-bounds sample request must return false
	int16_t l = 0, r = 0;
	assert(!st.getSample(&sample, 2, numSamples, 1, clusters, 1, 0, l, r));
	assert(!st.getSample(&sample, 2, numSamples + 500, 1, clusters, 1, 0, l, r));

	// Stream reverse across the cluster boundary & frame boundary and verify bit-exact L/R match
	st.reset();
	st.currentSamplePos = numSamples - 1;
	for (int32_t i = static_cast<int32_t>(testLen) - 1; i >= 0; i--) {
		assert(st.readNextSample(&sample, 2, -1, clusters, 1, 0, l, r));
		assert(l == rangePcm[i * 2] && r == rangePcm[i * 2 + 1]);
	}

	// Unloaded cluster 1 must return false cleanly when reading the tail frame
	c1.loaded = false;
	st.reset();
	Cluster* clustersUnloaded[2]{&c0, &c1};
	assert(!st.getSample(&sample, 2, numSamples - 10, 1, clustersUnloaded, 1, 0, l, r));
	// While cluster 0 samples still decode cleanly
	assert(st.getSample(&sample, 2, 100, 1, clustersUnloaded, 1, 0, l, r));

	std::cout << "PASS: testRealStereoCrossClusterAndUnloaded\n";
}

int main() {
	testRealParseQoaHeader();
	testRealDecodeSliceChannel();
	testRealStreamForwardReverseAndRange();
	testRealStereoCrossClusterAndUnloaded();
	std::cout << "ALL REAL qoa_decoder.cpp TESTS PASSED!\n";
	return 0;
}
