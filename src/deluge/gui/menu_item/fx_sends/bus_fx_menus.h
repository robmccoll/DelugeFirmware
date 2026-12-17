#pragma once

#include "dsp/send_bus_ui.h"
#include "gui/l10n/l10n.h"
#include "gui/menu_item/integer.h"
#include "gui/menu_item/selection.h"
#include "gui/menu_item/toggle.h"
#include "processing/engines/audio_engine.h"
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace deluge::gui::menu_item::fx_sends {

enum class BusParamKind : uint8_t { RATE = 0, DEPTH = 1, OFFSET = 2, FEEDBACK = 3 };

class BusFXType final : public Selection {
public:
	BusFXType(l10n::String newName, uint8_t busIdx, uint8_t slotIdx = 0)
	    : Selection(newName), busIdx_(busIdx), slotIdx_(slotIdx) {}

	void readCurrentValue() override {
		AudioEngine::ensureSendBusFXInit();
		this->setValue(static_cast<int32_t>(AudioEngine::gSendBusFX[busIdx_][slotIdx_].params.kind));
	}

	void writeCurrentValue() override {
		AudioEngine::ensureSendBusFXInit();
		const auto newKind = static_cast<deluge::dsp::sends::BusFXKind>(std::clamp<int32_t>(this->getValue(), 0, 6));
		auto& slot = AudioEngine::gSendBusFX[busIdx_][slotIdx_];
		if (slot.params.kind != newKind) {
			slot.params.kind = newKind;
			slot.resetState();
		}
	}

	deluge::vector<std::string_view> getOptions(OptType optType) override {
		(void)optType;
		return {"Off", "Bloom", "Tremolo", "OTT", "Whammy", "LPG", "Drift"};
	}

private:
	uint8_t busIdx_;
	uint8_t slotIdx_;
};

class BusFXParam final : public Integer {
public:
	BusFXParam(l10n::String newName, uint8_t busIdx, BusParamKind kind, uint8_t slotIdx = 0)
	    : Integer(newName), busIdx_(busIdx), kind_(kind), slotIdx_(slotIdx) {}

	[[nodiscard]] int32_t getMinValue() const override { return 0; }
	[[nodiscard]] int32_t getMaxValue() const override { return 50; }

	void readCurrentValue() override {
		AudioEngine::ensureSendBusFXInit();
		const auto& p = AudioEngine::gSendBusFX[busIdx_][slotIdx_].params;
		const float f = (kind_ == BusParamKind::RATE)       ? p.rate
		                : (kind_ == BusParamKind::DEPTH)    ? p.depth
		                : (kind_ == BusParamKind::OFFSET)   ? p.offset
		                                                    : p.feedback;
		this->setValue(std::clamp<int32_t>(static_cast<int32_t>(std::lround(std::clamp(f, 0.0f, 1.0f) * 50.0f)), 0, 50));
	}

	void writeCurrentValue() override {
		AudioEngine::ensureSendBusFXInit();
		const float f = std::clamp(static_cast<float>(this->getValue()) / 50.0f, 0.0f, 1.0f);
		auto& p = AudioEngine::gSendBusFX[busIdx_][slotIdx_].params;
		if (kind_ == BusParamKind::RATE) {
			p.rate = f;
		}
		else if (kind_ == BusParamKind::DEPTH) {
			p.depth = f;
		}
		else if (kind_ == BusParamKind::OFFSET) {
			p.offset = f;
		}
		else {
			p.feedback = f;
		}
	}

private:
	uint8_t busIdx_;
	BusParamKind kind_;
	uint8_t slotIdx_;
};

class BusReturnLevel final : public Integer {
public:
	BusReturnLevel(l10n::String newName, uint8_t busIdx) : Integer(newName), busIdx_(busIdx) {}

	[[nodiscard]] int32_t getMinValue() const override { return 0; }
	[[nodiscard]] int32_t getMaxValue() const override { return 50; }

	void readCurrentValue() override {
		const float vol = std::clamp(AudioEngine::gSendBuses.buses[busIdx_].returnVolume, 0.0f, 1.0f);
		this->setValue(std::clamp<int32_t>(static_cast<int32_t>(std::lround(vol * 50.0f)), 0, 50));
	}

	void writeCurrentValue() override {
		AudioEngine::gSendBuses.buses[busIdx_].returnVolume =
		    std::clamp(static_cast<float>(this->getValue()) / 50.0f, 0.0f, 1.0f);
	}

private:
	uint8_t busIdx_;
};

class BusReturnPan final : public Integer {
public:
	BusReturnPan(l10n::String newName, uint8_t busIdx) : Integer(newName), busIdx_(busIdx) {}

	[[nodiscard]] int32_t getMinValue() const override { return -25; }
	[[nodiscard]] int32_t getMaxValue() const override { return 25; }

	void readCurrentValue() override {
		const float pan = std::clamp(AudioEngine::gSendBuses.buses[busIdx_].returnPan, -1.0f, 1.0f);
		this->setValue(std::clamp<int32_t>(static_cast<int32_t>(std::lround(pan * 25.0f)), -25, 25));
	}

	void writeCurrentValue() override {
		AudioEngine::gSendBuses.buses[busIdx_].returnPan =
		    std::clamp(static_cast<float>(this->getValue()) / 25.0f, -1.0f, 1.0f);
	}

private:
	uint8_t busIdx_;
};

class BusMute final : public Toggle {
public:
	BusMute(l10n::String newName, uint8_t busIdx) : Toggle(newName), busIdx_(busIdx) {}

	void readCurrentValue() override { this->setValue(AudioEngine::gSendBuses.buses[busIdx_].muted); }
	void writeCurrentValue() override { AudioEngine::gSendBuses.buses[busIdx_].muted = this->getValue(); }

private:
	uint8_t busIdx_;
};

class BusSolo final : public Toggle {
public:
	BusSolo(l10n::String newName, uint8_t busIdx) : Toggle(newName), busIdx_(busIdx) {}

	void readCurrentValue() override { this->setValue(AudioEngine::gSendBuses.buses[busIdx_].soloed); }
	void writeCurrentValue() override { AudioEngine::gSendBuses.buses[busIdx_].soloed = this->getValue(); }

private:
	uint8_t busIdx_;
};

class BusInspect final : public Toggle {
public:
	BusInspect(l10n::String newName, uint8_t busIdx) : Toggle(newName), busIdx_(busIdx) {}

	void readCurrentValue() override { this->setValue(AudioEngine::gSendInspectOverlay.heldBus == busIdx_); }
	void writeCurrentValue() override {
		if (this->getValue()) {
			AudioEngine::gSendInspectOverlay.beginInspect(busIdx_);
		}
		else if (AudioEngine::gSendInspectOverlay.heldBus == busIdx_) {
			AudioEngine::gSendInspectOverlay.endInspect();
		}
	}

private:
	uint8_t busIdx_;
};

} // namespace deluge::gui::menu_item::fx_sends
