#pragma once

#include "definitions_cxx.hpp"
#include "gui/l10n/l10n.h"
#include "gui/menu_item/integer.h"
#include "gui/menu_item/selection.h"
#include "gui/ui/sound_editor.h"
#include "model/mod_controllable/mod_controllable_audio.h"
#include "util/functions.h"

namespace deluge::gui::menu_item::mod_fx {

class SlotType final : public Selection {
public:
	SlotType(l10n::String newName, uint8_t slotIndex) : Selection(newName), slotIndex_(slotIndex) {}

	void readCurrentValue() override {
		auto* mca = soundEditor.currentModControllable;
		this->setValue(slotIndex_ == 1 ? mca->modFX2Type_ : mca->modFX3Type_);
	}

	void writeCurrentValue() override {
		auto val = this->getValue<ModFXType>();
		if (!soundEditor.currentModControllable->setModFXSlotType(slotIndex_, val)) {
			display->displayError(Error::INSUFFICIENT_RAM);
		}
	}

	deluge::vector<std::string_view> getOptions(OptType optType) override {
		(void)optType;
		return modfx::getModNames();
	}

private:
	uint8_t slotIndex_;
};

enum class SlotParamKind : uint8_t { DEPTH = 0, RATE = 1, OFFSET = 2, FEEDBACK = 3 };

class SlotParam final : public Integer {
public:
	SlotParam(l10n::String newName, uint8_t slotIndex, SlotParamKind kind)
	    : Integer(newName), slotIndex_(slotIndex), kind_(kind) {}

	[[nodiscard]] int32_t getMinValue() const override { return 0; }
	[[nodiscard]] int32_t getMaxValue() const override { return 50; }

	void readCurrentValue() override {
		auto* mca = soundEditor.currentModControllable;
		int32_t raw = 0;
		if (slotIndex_ == 1) {
			raw = (kind_ == SlotParamKind::DEPTH)    ? mca->modFX2Depth_
			      : (kind_ == SlotParamKind::RATE)   ? mca->modFX2Rate_
			      : (kind_ == SlotParamKind::OFFSET) ? mca->modFX2Offset_
			                                         : mca->modFX2Feedback_;
		}
		else {
			raw = (kind_ == SlotParamKind::DEPTH)    ? mca->modFX3Depth_
			      : (kind_ == SlotParamKind::RATE)   ? mca->modFX3Rate_
			      : (kind_ == SlotParamKind::OFFSET) ? mca->modFX3Offset_
			                                         : mca->modFX3Feedback_;
		}
		if (kind_ != SlotParamKind::DEPTH) {
			int64_t norm = (static_cast<int64_t>(raw) + 2147483648LL) * 50LL;
			this->setValue(static_cast<int32_t>(norm >> 32));
		}
		else {
			int64_t norm = static_cast<int64_t>(std::max<int32_t>(0, raw)) * 50LL;
			this->setValue(static_cast<int32_t>(norm >> 31));
		}
	}

	void writeCurrentValue() override {
		auto* mca = soundEditor.currentModControllable;
		int32_t v = this->getValue();
		int32_t raw = 0;
		if (kind_ != SlotParamKind::DEPTH) {
			raw = static_cast<int32_t>((static_cast<int64_t>(v) * 4294967295LL) / 50LL - 2147483648LL);
		}
		else {
			raw = static_cast<int32_t>((static_cast<int64_t>(v) * 2147483647LL) / 50LL);
		}
		if (slotIndex_ == 1) {
			if (kind_ == SlotParamKind::DEPTH) mca->modFX2Depth_ = raw;
			else if (kind_ == SlotParamKind::RATE) mca->modFX2Rate_ = raw;
			else if (kind_ == SlotParamKind::OFFSET) mca->modFX2Offset_ = raw;
			else mca->modFX2Feedback_ = raw;
		}
		else {
			if (kind_ == SlotParamKind::DEPTH) mca->modFX3Depth_ = raw;
			else if (kind_ == SlotParamKind::RATE) mca->modFX3Rate_ = raw;
			else if (kind_ == SlotParamKind::OFFSET) mca->modFX3Offset_ = raw;
			else mca->modFX3Feedback_ = raw;
		}
	}

private:
	uint8_t slotIndex_;
	SlotParamKind kind_;
};

class FXOrderMenu final : public Selection {
public:
	using Selection::Selection;

	void readCurrentValue() override { this->setValue(soundEditor.currentModControllable->fxOrder_); }

	void writeCurrentValue() override {
		soundEditor.currentModControllable->fxOrder_ = this->getValue<FXOrder>();
	}

	deluge::vector<std::string_view> getOptions(OptType optType) override {
		(void)optType;
		using enum l10n::String;
		return {
		    l10n::getView(STRING_FOR_FX_ORDER_MOD_DLY),
		    l10n::getView(STRING_FOR_FX_ORDER_DLY_MOD),
		    l10n::getView(STRING_FOR_FX_ORDER_SPLIT),
		};
	}
};

} // namespace deluge::gui::menu_item::mod_fx
