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

int main() {
	testRealParseQoaHeader();
	testRealDecodeSliceChannel();
	testRealStreamForwardReverseAndRange();
	std::cout << "ALL REAL qoa_decoder.cpp TESTS PASSED!\n";
	return 0;
}
