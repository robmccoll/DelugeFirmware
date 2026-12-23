/*
 * Phase 2 FX Send/Return Bus Live Chains + Song View UI Logic
 *   - Runs real firmware ModFX DSP (BLOOM, TREMOLO, OTT, WHAMMY, LPG, etc.) on FX1..FX4
 *   - Song View 16-column live meter & mute/solo/color rendering helper
 *   - Hold-FXn "Inspect Sources" grid overlay + tap-to-toggle with prior-level memory
 *   - Song-level XML serialization/deserialization helpers
 * Zero heap allocation.
 */
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include "dsp/dubstep_fx.h"
#include "dsp/pedal_fx.h"
#include "dsp/send_bus_matrix.h"
#include "dsp/ambient_fx.h"
#include "dsp/west_coast_fx.h"

namespace deluge::dsp::sends {

static constexpr int32_t kBusFXSlots = 3;

enum class BusFXKind : uint8_t {
	NONE = 0,
	BLOOM,
	TREMOLO,
	OTT,
	WHAMMY,
	LPG,
	DRIFT,
};

inline const char* busFXKindToString(BusFXKind k) {
	switch (k) {
	case BusFXKind::BLOOM: return "bloom";
	case BusFXKind::TREMOLO: return "tremolo";
	case BusFXKind::OTT: return "ott";
	case BusFXKind::WHAMMY: return "whammy";
	case BusFXKind::LPG: return "lpg";
	case BusFXKind::DRIFT: return "drift";
	default: return "none";
	}
}

inline BusFXKind stringToBusFXKind(const char* s) {
	if (!s) return BusFXKind::NONE;
	if (!std::strcmp(s, "bloom")) return BusFXKind::BLOOM;
	if (!std::strcmp(s, "tremolo")) return BusFXKind::TREMOLO;
	if (!std::strcmp(s, "ott")) return BusFXKind::OTT;
	if (!std::strcmp(s, "whammy")) return BusFXKind::WHAMMY;
	if (!std::strcmp(s, "lpg")) return BusFXKind::LPG;
	if (!std::strcmp(s, "drift")) return BusFXKind::DRIFT;
	return BusFXKind::NONE;
}

struct BusFXParams {
	BusFXKind kind{BusFXKind::NONE};
	float rate{0.35f};
	float depth{0.75f};
	float offset{0.50f};
	float feedback{0.40f};
};

// Lightweight per-bus DSP runtime state (512-frame float ring reused across ring-based FX)
struct BusFXSlot {
	static constexpr int32_t kRingSize = 512;
	BusFXParams params{};
	float ringL[kRingSize]{};
	float ringR[kRingSize]{};
	deluge::dsp::ambient::BloomState bloom{};
	deluge::dsp::ambient::DriftState drift{};
	deluge::dsp::pedal::TremoloState tremolo{};
	deluge::dsp::pedal::WhammyState whammy{};
	deluge::dsp::dubstep::OttState ott{};
	deluge::dsp::westcoast::LpgState lpg{};

	void resetState() {
		std::memset(ringL, 0, sizeof(ringL));
		std::memset(ringR, 0, sizeof(ringR));
		bloom = {};
		drift = {};
		tremolo = {};
		whammy = {};
		ott = {};
		lpg = {};
	}

	void process(int32_t* interleavedLR, int32_t numFrames) {
		if (!interleavedLR || numFrames <= 0) return;
		const float r = std::clamp(std::isfinite(params.rate) ? params.rate : 0.35f, 0.0f, 1.0f);
		const float d = std::clamp(std::isfinite(params.depth) ? params.depth : 0.75f, 0.0f, 1.0f);
		const float o = std::clamp(std::isfinite(params.offset) ? params.offset : 0.50f, 0.0f, 1.0f);
		const float f = std::clamp(std::isfinite(params.feedback) ? params.feedback : 0.40f, 0.0f, 1.0f);

		switch (params.kind) {
		case BusFXKind::BLOOM:
			deluge::dsp::ambient::processBloom(interleavedLR, numFrames, ringL, ringR, kRingSize, bloom, o, d, f, r);
			break;
		case BusFXKind::DRIFT:
			deluge::dsp::ambient::processDrift(interleavedLR, numFrames, ringL, ringR, kRingSize, drift, o, d, f, r);
			break;
		case BusFXKind::TREMOLO:
			deluge::dsp::pedal::processTremolo(interleavedLR, numFrames, tremolo, o, d, f, r);
			break;
		case BusFXKind::OTT:
			deluge::dsp::dubstep::processOtt(interleavedLR, numFrames, ott, o, d, f, r);
			break;
		case BusFXKind::WHAMMY:
			deluge::dsp::pedal::processWhammy(interleavedLR, numFrames, ringL, ringR, kRingSize, whammy, o, d, f, r);
			break;
		case BusFXKind::LPG:
			deluge::dsp::westcoast::processLpg(interleavedLR, numFrames, lpg, o, d, f, r);
			break;
		case BusFXKind::NONE:
		default:
			break;
		}
	}
};

struct BusRGB {
	uint8_t r{0}, g{0}, b{0};
};

// Distinct reserved hues for FX1..FX4 in Song View
inline BusRGB busAccentColour(int32_t busIdx) {
	switch (busIdx) {
	case 0: return {20, 210, 230};  // FX1: Cyan
	case 1: return {240, 170, 30};  // FX2: Amber
	case 2: return {220, 50, 200};  // FX3: Magenta
	case 3: return {80, 230, 90};   // FX4: Lime
	default: return {100, 100, 100};
	}
}

struct RowRender {
	int32_t litColumns{0}; // 0..16 live meter columns
	BusRGB col{};          // active LED colour
	BusRGB statusCol{};    // sidebar mute/solo colour
};

// Render one FXn row for Song View (16-column live peak meter + mute/solo status LED)
inline RowRender renderBusRow(const BusState& st, int32_t busIdx) {
	RowRender rr{};
	const BusRGB base = busAccentColour(busIdx);
	const float peak = std::clamp(std::isfinite(st.meterPeak) ? st.meterPeak : 0.0f, 0.0f, 1.0f);
	rr.litColumns = st.sleeping ? 0 : std::clamp<int32_t>(static_cast<int32_t>(std::round(peak * 16.0f)), 0, 16);
	if (st.muted) {
		rr.col = {static_cast<uint8_t>(base.r / 6), static_cast<uint8_t>(base.g / 6), static_cast<uint8_t>(base.b / 6)};
		rr.statusCol = {180, 20, 20}; // dim red mute indicator
	}
	else if (st.soloed) {
		rr.col = base;
		rr.statusCol = {255, 255, 255}; // bright white solo indicator
	}
	else {
		rr.col = base;
		rr.statusCol = {static_cast<uint8_t>(base.r / 2), static_cast<uint8_t>(base.g / 2), static_cast<uint8_t>(base.b / 2)};
	}
	return rr;
}

// Holds UI state for Song View "Hold-FXn to inspect sources" overlay
struct InspectOverlayState {
	static constexpr int32_t kMaxClips = 64;
	int32_t heldBus{-1}; // -1 = inactive, 0..3 = inspecting FXn
	std::array<std::array<float, kNumSendBuses>, kMaxClips> rememberedLevel{};

	void beginInspect(int32_t busIdx) {
		heldBus = (busIdx >= 0 && busIdx < kNumSendBuses) ? busIdx : -1;
	}
	void endInspect() { heldBus = -1; }
	bool isActive() const { return heldBus >= 0 && heldBus < kNumSendBuses; }

	// Returns brightness 0..255 for source row clipIdx while inspecting heldBus
	uint8_t sourceRowBrightness(int32_t clipIdx, const float (*clipSends)[kNumSendBuses], int32_t numClips) const {
		if (!isActive() || !clipSends || clipIdx < 0 || clipIdx >= numClips) return 0;
		const float amt = std::clamp(clipSends[clipIdx][heldBus], 0.0f, 1.0f);
		return static_cast<uint8_t>(std::round(amt * 255.0f));
	}

	// Tap a source row while holding FXn: toggles send off/on while remembering prior non-zero level
	float toggleSourceSend(int32_t clipIdx, float (*clipSends)[kNumSendBuses], int32_t numClips) {
		if (!isActive() || !clipSends || clipIdx < 0 || clipIdx >= numClips || clipIdx >= kMaxClips) return 0.0f;
		float& cur = clipSends[clipIdx][heldBus];
		if (cur > 0.005f) {
			rememberedLevel[clipIdx][heldBus] = cur;
			cur = 0.0f;
		}
		else {
			const float restore = (rememberedLevel[clipIdx][heldBus] > 0.005f) ? rememberedLevel[clipIdx][heldBus] : 0.75f;
			cur = restore;
		}
		return cur;
	}

	// Horizontal encoder sweep on a source row while holding FXn
	float nudgeSourceSend(int32_t clipIdx, int32_t deltaSteps, float (*clipSends)[kNumSendBuses], int32_t numClips,
	                      SendBusMatrix* matrix = nullptr, float stepSize = 0.05f) {
		if (!isActive() || !clipSends || clipIdx < 0 || clipIdx >= numClips) return 0.0f;
		float& cur = clipSends[clipIdx][heldBus];
		cur = std::clamp(cur + static_cast<float>(deltaSteps) * stepSize, 0.0f, 1.0f);
		if (cur > 0.005f && clipIdx < kMaxClips) {
			rememberedLevel[clipIdx][heldBus] = cur;
			if (matrix) {
				matrix->buses[heldBus].sleeping = false;
				matrix->buses[heldBus].silentBlocks = 0;
			}
		}
		return cur;
	}
};

// Serialize a single bus's config as compact XML attribute string (returns bytes written)
inline int serializeBusXml(char* out, std::size_t outSize, int32_t busIdx, const BusState& st, const BusFXParams& fx) {
	if (!out || outSize == 0 || busIdx < 0 || busIdx >= kNumSendBuses) return 0;
	auto cleanFwd = [&](int32_t j) -> float {
		if (j <= busIdx || !std::isfinite(st.forwardSend[j])) return 0.0f;
		return std::clamp(st.forwardSend[j], 0.0f, 1.0f);
	};
	return snprintf(
	    out, outSize,
	    "<sendBus index=\"%d\" fx=\"%s\" vol=\"%.4f\" pan=\"%.4f\" muted=\"%d\" soloed=\"%d\" "
	    "rate=\"%.4f\" depth=\"%.4f\" offset=\"%.4f\" feedback=\"%.4f\" "
	    "fwd0=\"%.4f\" fwd1=\"%.4f\" fwd2=\"%.4f\" fwd3=\"%.4f\" />",
	    static_cast<int>(busIdx), busFXKindToString(fx.kind),
	    std::clamp(std::isfinite(st.returnVolume) ? st.returnVolume : 1.0f, 0.0f, 1.0f),
	    std::clamp(std::isfinite(st.returnPan) ? st.returnPan : 0.0f, -1.0f, 1.0f),
	    st.muted ? 1 : 0, st.soloed ? 1 : 0,
	    std::clamp(std::isfinite(fx.rate) ? fx.rate : 0.35f, 0.0f, 1.0f),
	    std::clamp(std::isfinite(fx.depth) ? fx.depth : 0.75f, 0.0f, 1.0f),
	    std::clamp(std::isfinite(fx.offset) ? fx.offset : 0.50f, 0.0f, 1.0f),
	    std::clamp(std::isfinite(fx.feedback) ? fx.feedback : 0.40f, 0.0f, 1.0f),
	    cleanFwd(0), cleanFwd(1), cleanFwd(2), cleanFwd(3));
}

// Minimal safe parser for attributes produced by serializeBusXml
inline bool deserializeBusXml(const char* xml, int32_t& outIdx, BusState& st, BusFXParams& fx) {
	if (!xml) return false;
	int idx = -1, muted = 0, soloed = 0;
	char fxName[32]{};
	float vol = 1.0f, pan = 0.0f, rate = 0.35f, depth = 0.75f, offset = 0.5f, fbk = 0.4f;
	float fwd[kNumSendBuses]{};
	const int matched = std::sscanf(
	    xml,
	    "<sendBus index=\"%d\" fx=\"%31[^\"]\" vol=\"%f\" pan=\"%f\" muted=\"%d\" soloed=\"%d\" "
	    "rate=\"%f\" depth=\"%f\" offset=\"%f\" feedback=\"%f\" "
	    "fwd0=\"%f\" fwd1=\"%f\" fwd2=\"%f\" fwd3=\"%f\" />",
	    &idx, fxName, &vol, &pan, &muted, &soloed, &rate, &depth, &offset, &fbk,
	    &fwd[0], &fwd[1], &fwd[2], &fwd[3]);
	if (matched != 14 || idx < 0 || idx >= kNumSendBuses) return false;
	outIdx = idx;
	fx.kind = stringToBusFXKind(fxName);
	st.returnVolume = std::clamp(std::isfinite(vol) ? vol : 1.0f, 0.0f, 1.0f);
	st.returnPan = std::clamp(std::isfinite(pan) ? pan : 0.0f, -1.0f, 1.0f);
	st.muted = (muted != 0);
	st.soloed = (soloed != 0);
	fx.rate = std::clamp(std::isfinite(rate) ? rate : 0.35f, 0.0f, 1.0f);
	fx.depth = std::clamp(std::isfinite(depth) ? depth : 0.75f, 0.0f, 1.0f);
	fx.offset = std::clamp(std::isfinite(offset) ? offset : 0.50f, 0.0f, 1.0f);
	fx.feedback = std::clamp(std::isfinite(fbk) ? fbk : 0.40f, 0.0f, 1.0f);
	for (int32_t j = 0; j < kNumSendBuses; j++) {
		st.forwardSend[j] = (j > idx && std::isfinite(fwd[j])) ? std::clamp(fwd[j], 0.0f, 1.0f) : 0.0f;
	}
	return true;
}

} // namespace deluge::dsp::sends
