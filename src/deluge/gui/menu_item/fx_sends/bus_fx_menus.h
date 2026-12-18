#pragma once

#include "dsp/send_bus_ui.h"
#include "gui/l10n/l10n.h"
#include "gui/menu_item/integer.h"
#include "gui/menu_item/selection.h"
#include "gui/menu_item/toggle.h"
#include "model/mod_controllable/ModFXProcessor.h"
#include "processing/engines/audio_engine.h"
#include "util/functions.h"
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
		this->setValue(static_cast<int32_t>(AudioEngine::gSendBusFXConfig[busIdx_][slotIdx_].type));
	}

	void writeCurrentValue() override {
		const auto newType = this->getValue<ModFXType>();
		AudioEngine::setSendBusFXType(busIdx_, slotIdx_, newType);
	}

	deluge::vector<std::string_view> getOptions(OptType optType) override {
		(void)optType;
		return modfx::getModNames();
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
		const auto& cfg = AudioEngine::gSendBusFXConfig[busIdx_][slotIdx_];
		if (kind_ == BusParamKind::DEPTH) {
			// Match ModFX 1 unmodulated GLOBAL_MOD_FX_DEPTH range: [0 .. 1,052,266,988]
			constexpr double kDepthMax = 1052266988.0;
			int32_t v = static_cast<int32_t>(
			    std::lround(std::clamp(static_cast<double>(cfg.depth) / kDepthMax, 0.0, 1.0) * 50.0));
			this->setValue(std::clamp<int32_t>(v, 0, 50));
		}
		else if (kind_ == BusParamKind::RATE) {
			// Match ModFX 1 unmodulated GLOBAL_MOD_FX_RATE exponential range (16 octaves centered at 121,739)
			if (cfg.rate <= 475) {
				this->setValue(0);
			}
			else {
				const double octaves = std::log2(static_cast<double>(cfg.rate) / 121739.0);
				int32_t v = static_cast<int32_t>(std::lround(std::clamp((octaves + 8.0) / 16.0, 0.0, 1.0) * 50.0));
				this->setValue(std::clamp<int32_t>(v, 0, 50));
			}
		}
		else {
			const int32_t raw = (kind_ == BusParamKind::OFFSET) ? cfg.offset : cfg.feedback;
			const double unit =
			    std::clamp((static_cast<double>(raw) + 2147483648.0) / 4294967295.0, 0.0, 1.0);
			this->setValue(std::clamp<int32_t>(static_cast<int32_t>(std::lround(unit * 50.0)), 0, 50));
		}
	}

	void writeCurrentValue() override {
		AudioEngine::ensureSendBusFXInit();
		const int32_t v = std::clamp<int32_t>(this->getValue(), 0, 50);
		auto& cfg = AudioEngine::gSendBusFXConfig[busIdx_][slotIdx_];
		if (kind_ == BusParamKind::DEPTH) {
			cfg.depth = static_cast<int32_t>((static_cast<int64_t>(v) * 1052266988LL) / 50LL);
		}
		else if (kind_ == BusParamKind::RATE) {
			const int32_t adj = static_cast<int32_t>(((static_cast<int64_t>(v) - 25LL) * 1073741824LL) / 50LL);
			cfg.rate = getFinalParameterValueExp(121739, adj);
		}
		else if (kind_ == BusParamKind::OFFSET) {
			cfg.offset = static_cast<int32_t>((static_cast<int64_t>(v) * 4294967295LL) / 50LL - 2147483648LL);
		}
		else {
			cfg.feedback = static_cast<int32_t>((static_cast<int64_t>(v) * 4294967295LL) / 50LL - 2147483648LL);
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
