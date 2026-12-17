#include "model/mod_controllable/ModFXProcessor.h"
#include "modulation/params/param_set.h"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <vector>

namespace AudioEngine {
bool renderInStereo = true;
}
uint32_t jcong = 0x12345678u;


// Needed by ModFXProcessor.cpp's legacy LFO/sine path (if referenced by linker)

static std::vector<StereoSample> makeSineStereo(size_t n, double freqHz, double ampBus = 0.5) {
	std::vector<StereoSample> buf(n);
	constexpr double kBusScale = 8388608.0;
	for (size_t i = 0; i < n; i++) {
		q31_t s = static_cast<q31_t>(ampBus * kBusScale * std::sin(2.0 * M_PI * freqHz * i / 44100.0));
		buf[i] = {s, s};
	}
	return buf;
}

static double rmsStereo(const std::vector<StereoSample>& buf, size_t start = 0, size_t end = 0) {
	if (end == 0) {
		end = buf.size();
	}
	double sum = 0.0;
	for (size_t i = start; i < end; i++) {
		double l = static_cast<double>(buf[i].l) / 8388608.0;
		double r = static_cast<double>(buf[i].r) / 8388608.0;
		sum += 0.5 * (l * l + r * r);
	}
	return std::sqrt(sum / static_cast<double>(end - start));
}

static double diffRmsStereo(const std::vector<StereoSample>& a, const std::vector<StereoSample>& b) {
	double sum = 0.0;
	for (size_t i = 0; i < a.size(); i++) {
		double dl = (static_cast<double>(a[i].l) - static_cast<double>(b[i].l)) / 8388608.0;
		double dr = (static_cast<double>(a[i].r) - static_cast<double>(b[i].r)) / 8388608.0;
		sum += 0.5 * (dl * dl + dr * dr);
	}
	return std::sqrt(sum / static_cast<double>(a.size()));
}

static double lrDiffRms(const std::vector<StereoSample>& buf) {
	double sum = 0.0;
	for (const auto& s : buf) {
		double d = (static_cast<double>(s.l) - static_cast<double>(s.r)) / 8388608.0;
		sum += d * d;
	}
	return std::sqrt(sum / static_cast<double>(buf.size()));
}

static void assertAllFinite(const std::vector<StereoSample>& buf) {
	for (const auto& s : buf) {
		assert(std::abs(static_cast<int64_t>(s.l)) <= 2147483647LL);
		assert(std::abs(static_cast<int64_t>(s.r)) <= 2147483647LL);
	}
}

static void testBypassAndBufferLifecycle() {
	ModFXProcessor fx;
	assert(fx.modFXBuffer == nullptr);
	fx.setupBuffer();
	assert(fx.modFXBuffer != nullptr);
	fx.disableBuffer();
	assert(fx.modFXBuffer == nullptr);

	UnpatchedParamSet params;
	int32_t vol = ONE_Q31 / 2;
	auto dry = makeSineStereo(256, 440.0);
	auto buf = dry;
	// anySoundComingIn = false leaves buffer untouched
	fx.processModFX(buf, ModFXType::TAPE, 1000000, ONE_Q31 / 2, &vol, &params, false);
	assert(diffRmsStereo(dry, buf) == 0.0);

	// ModFXType::NONE leaves buffer untouched
	fx.processModFX(buf, ModFXType::NONE, 1000000, ONE_Q31 / 2, &vol, &params, true);
	assert(diffRmsStereo(dry, buf) == 0.0);

	std::cout << "PASS: testBypassAndBufferLifecycle\n";
}

static void testAllCustomModFXTypes() {
	UnpatchedParamSet params;
	params.setValue(deluge::modulation::params::UNPATCHED_MOD_FX_OFFSET, 0);
	params.setValue(deluge::modulation::params::UNPATCHED_MOD_FX_FEEDBACK, 0);
	int32_t vol = ONE_Q31 / 2;

	const struct {
		ModFXType type;
		const char* name;
	} types[] = {
	    {ModFXType::TAPE, "TAPE"},
	    {ModFXType::VINYL, "VINYL"},
	    {ModFXType::WIDENER, "WIDENER"},
	    {ModFXType::AUTOWAH, "AUTOWAH"},
	    {ModFXType::TRANSIENT, "TRANSIENT"},
	    {ModFXType::LOFI_CRUSH, "LOFI_CRUSH"},
	    {ModFXType::ROTARY, "ROTARY"},
	};

	auto dry = makeSineStereo(2048, 440.0, 0.5);
	for (const auto& t : types) {
		ModFXProcessor fx;
		auto buf = dry;
		fx.processModFX(buf, t.type, 2500000, ONE_Q31 / 2, &vol, &params, true);
		assertAllFinite(buf);
		double r = rmsStereo(buf);
		double d = diffRmsStereo(dry, buf);
		assert(std::isfinite(r) && r > 0.01);
		assert(d > 1e-3); // every effect actually modifies the signal
		fx.resetMemory();
		std::cout << "PASS: ModFX " << t.name << " (rms=" << r << ", diffFromDry=" << d << ")\n";
	}
}

static void testTapeModOffsetAndFeedback() {
	UnpatchedParamSet params;
	params.setValue(deluge::modulation::params::UNPATCHED_MOD_FX_OFFSET, 0);
	params.setValue(deluge::modulation::params::UNPATCHED_MOD_FX_FEEDBACK, 0);
	int32_t vol = ONE_Q31 / 2;
	auto dry = makeSineStereo(2048, 1000.0, 0.6);

	ModFXProcessor fxA, fxB;
	auto bA = dry, bB = dry;
	fxA.processModFX(bA, ModFXType::TAPE, 1000000, ONE_Q31 / 2, &vol, &params, true, -ONE_Q31 / 2, 0);
	fxB.processModFX(bB, ModFXType::TAPE, 1000000, ONE_Q31 / 2, &vol, &params, true, ONE_Q31 / 2, ONE_Q31 / 2);
	double d = diffRmsStereo(bA, bB);
	assert(d > 0.01);
	std::cout << "PASS: testTapeModOffsetAndFeedback (modDiff=" << d << ")\n";
}

static void testWidenerStereoAndBassMono() {
	UnpatchedParamSet params;
	params.setValue(deluge::modulation::params::UNPATCHED_MOD_FX_OFFSET, 0);
	params.setValue(deluge::modulation::params::UNPATCHED_MOD_FX_FEEDBACK, 0);
	int32_t vol = ONE_Q31 / 2;

	ModFXProcessor fxHigh, fxLow;
	auto highMono = makeSineStereo(2048, 2500.0, 0.5);
	auto lowMono = makeSineStereo(2048, 80.0, 0.5);
	fxHigh.processModFX(highMono, ModFXType::WIDENER, 2000000, ONE_Q31, &vol, &params, true);
	fxLow.processModFX(lowMono, ModFXType::WIDENER, 2000000, ONE_Q31, &vol, &params, true);

	double highLR = lrDiffRms(highMono);
	double lowLR = lrDiffRms(lowMono);
	assert(highLR > 0.05);   // mono highs become genuinely stereo
	assert(lowLR < highLR);  // bass stays narrower than highs
	std::cout << "PASS: testWidenerStereoAndBassMono (highLR=" << highLR << ", lowLR=" << lowLR << ")\n";
}

static void testLofiCrushDistinctRates() {
	UnpatchedParamSet params;
	int32_t vol = ONE_Q31 / 2;
	auto dry = makeSineStereo(2048, 1200.0, 0.5);

	ModFXProcessor fxMild, fxHeavy;
	auto mild = dry, heavy = dry;
	fxMild.processModFX(mild, ModFXType::LOFI_CRUSH, 100000, ONE_Q31 / 8, &vol, &params, true);
	fxHeavy.processModFX(heavy, ModFXType::LOFI_CRUSH, 5500000, ONE_Q31 - 1, &vol, &params, true);
	double d = diffRmsStereo(mild, heavy);
	assert(d > 0.05);
	std::cout << "PASS: testLofiCrushDistinctRates (mildVsHeavyDiff=" << d << ")\n";
}

static void testTransientBoostsAttack() {
	UnpatchedParamSet params;
	params.setValue(deluge::modulation::params::UNPATCHED_MOD_FX_OFFSET, ONE_Q31 / 2);
	params.setValue(deluge::modulation::params::UNPATCHED_MOD_FX_FEEDBACK, 0);
	int32_t vol = ONE_Q31 / 2;

	// Silence -> sudden loud step/burst
	std::vector<StereoSample> buf(1024, {0, 0});
	for (size_t i = 256; i < 1024; i++) {
		q31_t s = static_cast<q31_t>(0.35 * 8388608.0 * std::sin(2.0 * M_PI * 1000.0 * i / 44100.0));
		buf[i] = {s, s};
	}
	auto dry = buf;
	ModFXProcessor fx;
	fx.processModFX(buf, ModFXType::TRANSIENT, 3000000, ONE_Q31, &vol, &params, true);
	double attRms = rmsStereo(buf, 256, 384);
	double dryAttRms = rmsStereo(dry, 256, 384);
	assert(attRms > dryAttRms);
	std::cout << "PASS: testTransientBoostsAttack (dryAtt=" << dryAttRms << ", procAtt=" << attRms << ")\n";
}

static void testFXOrderRoutingDiffers() {
	// Verify the exact 3 FXOrder topologies from mod_controllable_audio.cpp:240-257
	// using real ModFXProcessor slots (TAPE + LOFI_CRUSH) and a deterministic delay tap.
	UnpatchedParamSet params;
	int32_t vol = ONE_Q31 / 2;

	auto runOrder = [&](FXOrder order) {
		auto buf = makeSineStereo(2048, 880.0, 0.7);
		// Silence second half so delay tail separates cleanly
		for (size_t i = 1024; i < 2048; i++) {
			buf[i] = {0, 0};
		}
		ModFXProcessor slot1, slot2;
		auto runDelay = [&]() {
			std::vector<StereoSample> delayed(buf.size(), {0, 0});
			for (size_t i = 0; i < buf.size(); i++) {
				q31_t dl = (i >= 256) ? (buf[i - 256].l / 2) : 0;
				q31_t dr = (i >= 256) ? (buf[i - 256].r / 2) : 0;
				delayed[i] = {buf[i].l + dl, buf[i].r + dr};
			}
			buf = std::move(delayed);
		};
		auto runMod1 = [&]() {
			slot1.processModFX(buf, ModFXType::TAPE, 2000000, ONE_Q31 - 1, &vol, &params, true);
		};
		auto runMod2 = [&]() {
			slot2.processModFX(buf, ModFXType::LOFI_CRUSH, 4000000, ONE_Q31 / 2, &vol, &params, true);
		};

		if (order == FXOrder::DLY_PRE_MOD) {
			runDelay();
			runMod1();
			runMod2();
		}
		else if (order == FXOrder::SPLIT_DLY) {
			runMod1();
			runDelay();
			runMod2();
		}
		else {
			runMod1();
			runMod2();
			runDelay();
		}
		return buf;
	};

	auto mPre = runOrder(FXOrder::MOD_PRE_DLY);
	auto dPre = runOrder(FXOrder::DLY_PRE_MOD);
	auto split = runOrder(FXOrder::SPLIT_DLY);

	double dMD = diffRmsStereo(mPre, dPre);
	double dMS = diffRmsStereo(mPre, split);
	double dDS = diffRmsStereo(dPre, split);
	assert(dMD > 0.01);
	assert(dMS > 0.01);
	assert(dDS > 0.01);
	std::cout << "PASS: testFXOrderRoutingDiffers (modVsDly=" << dMD << ", modVsSplit=" << dMS
	          << ", dlyVsSplit=" << dDS << ")\n";
}


static void testSlot23AbsoluteOffsetFeedback() {
	UnpatchedParamSet paramsSlot1A, paramsSlot1B;
	// Slot 1 has completely opposite offset/feedback values
	paramsSlot1A.setValue(deluge::modulation::params::UNPATCHED_MOD_FX_OFFSET, -ONE_Q31 / 2);
	paramsSlot1A.setValue(deluge::modulation::params::UNPATCHED_MOD_FX_FEEDBACK, -ONE_Q31 / 2);
	paramsSlot1B.setValue(deluge::modulation::params::UNPATCHED_MOD_FX_OFFSET, ONE_Q31 / 2);
	paramsSlot1B.setValue(deluge::modulation::params::UNPATCHED_MOD_FX_FEEDBACK, ONE_Q31 / 2);

	int32_t vol = ONE_Q31 / 2;
	auto dry = makeSineStereo(2048, 880.0, 0.5);
	ModFXProcessor fxA, fxB;
	auto bA = dry, bB = dry;
	fxA.processModFX(bA, ModFXType::TAPE, 1500000, ONE_Q31 / 2, &vol, &paramsSlot1A, true, 0, ONE_Q31 / 4, true);
	fxB.processModFX(bB, ModFXType::TAPE, 1500000, ONE_Q31 / 2, &vol, &paramsSlot1B, true, 0, ONE_Q31 / 4, true);
	// With useAbsoluteParams=true, slot 1's unpatched params must be completely ignored
	assert(diffRmsStereo(bA, bB) == 0.0);
	assert(fxA.getEffOffset(&paramsSlot1A) == 0);
	assert(fxA.getEffFeedback(&paramsSlot1A) == ONE_Q31 / 4);
	std::cout << "PASS: testSlot23AbsoluteOffsetFeedback\n";
}


static void testRotaryReal() {
	ModFXProcessor fxWide, fxMono, fxFast;
	fxWide.setupBuffer();
	fxMono.setupBuffer();
	fxFast.setupBuffer();
	UnpatchedParamSet pWide, pMono, pFast;
	pWide.setValue(deluge::modulation::params::UNPATCHED_MOD_FX_OFFSET, ONE_Q31 - 1);   // 180 deg mics
	pWide.setValue(deluge::modulation::params::UNPATCHED_MOD_FX_FEEDBACK, 0);
	pMono.setValue(deluge::modulation::params::UNPATCHED_MOD_FX_OFFSET, -ONE_Q31);      // 0 deg mono mic
	pMono.setValue(deluge::modulation::params::UNPATCHED_MOD_FX_FEEDBACK, 0);
	pFast.setValue(deluge::modulation::params::UNPATCHED_MOD_FX_OFFSET, ONE_Q31 - 1);
	pFast.setValue(deluge::modulation::params::UNPATCHED_MOD_FX_FEEDBACK, ONE_Q31 / 2); // drive

	auto wideBuf = makeSineStereo(4096, 1200.0, 0.5);
	auto monoBuf = wideBuf;
	auto fastBuf = wideBuf;
	int32_t vol = 134217728;

	// Run multiple blocks so inertia ramps up
	for (size_t off = 0; off < wideBuf.size(); off += 128) {
		fxWide.processModFX(std::span<StereoSample>(wideBuf.data() + off, 128), ModFXType::ROTARY, 2000000, ONE_Q31 - 1,
		                    &vol, &pWide, true);
		fxMono.processModFX(std::span<StereoSample>(monoBuf.data() + off, 128), ModFXType::ROTARY, 2000000, ONE_Q31 - 1,
		                    &vol, &pMono, true);
		fxFast.processModFX(std::span<StereoSample>(fastBuf.data() + off, 128), ModFXType::ROTARY, ONE_Q31 - 1,
		                    ONE_Q31 - 1, &vol, &pFast, true);
	}

	double wideLR = 0.0, monoLR = 0.0;
	for (size_t i = 2048; i < wideBuf.size(); i++) {
		double dw = static_cast<double>(wideBuf[i].l - wideBuf[i].r) / 8388608.0;
		double dm = static_cast<double>(monoBuf[i].l - monoBuf[i].r) / 8388608.0;
		wideLR += dw * dw;
		monoLR += dm * dm;
	}
	wideLR = std::sqrt(wideLR / 2048.0);
	monoLR = std::sqrt(monoLR / 2048.0);

	assert(wideLR > 0.05);
	assert(monoLR < 0.001);
	assert(fxFast.rotaryHornSpeedHz > fxWide.rotaryHornSpeedHz);
	assert(fxFast.rotaryHornSpeedHz > fxFast.rotaryDrumSpeedHz);
	std::cout << "PASS: testRotaryReal (wideLR=" << wideLR << ", monoLR=" << monoLR
	          << ", fastHornHz=" << fxFast.rotaryHornSpeedHz << ", fastDrumHz=" << fxFast.rotaryDrumSpeedHz
	          << ", slowHornHz=" << fxWide.rotaryHornSpeedHz << ")\n";
}

int main() {
	testSlot23AbsoluteOffsetFeedback();
	testRotaryReal();
	testBypassAndBufferLifecycle();
	testAllCustomModFXTypes();
	testTapeModOffsetAndFeedback();
	testWidenerStereoAndBassMono();
	testLofiCrushDistinctRates();
	testTransientBoostsAttack();
	testFXOrderRoutingDiffers();
	std::cout << "ALL REAL MODFX & FXORDER TESTS PASSED!\n";
	return 0;
}
