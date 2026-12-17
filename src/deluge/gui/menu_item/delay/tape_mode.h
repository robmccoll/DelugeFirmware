/*
 * Copyright (c) 2026 Synthstrom Audible Limited
 *
 * This file is part of The Synthstrom Audible Deluge Firmware.
 */
#pragma once
#include "gui/menu_item/selection.h"
#include "gui/ui/sound_editor.h"
#include "model/instrument/kit.h"
#include "model/song/song.h"
#include "processing/sound/sound.h"
#include "processing/sound/sound_drum.h"

namespace deluge::gui::menu_item::delay {

class TapeMode final : public Selection {
public:
	using Selection::Selection;
	void readCurrentValue() override {
		this->setValue(static_cast<int32_t>(soundEditor.currentModControllable->delay.tapeMode));
	}
	bool usesAffectEntire() override { return true; }
	void writeCurrentValue() override {
		auto mode = static_cast<DelayTapeMode>(std::clamp<int32_t>(this->getValue(), 0, 3));

		if (currentUIMode == UI_MODE_HOLDING_AFFECT_ENTIRE_IN_SOUND_EDITOR && soundEditor.editingKitRow()) {
			Kit* kit = getCurrentKit();
			for (Drum* thisDrum = kit->firstDrum; thisDrum != nullptr; thisDrum = thisDrum->next) {
				if (thisDrum->type == DrumType::SOUND) {
					auto* soundDrum = static_cast<SoundDrum*>(thisDrum);
					soundDrum->delay.tapeMode = mode;
				}
			}
		}
		else {
			soundEditor.currentModControllable->delay.tapeMode = mode;
		}
	}
	deluge::vector<std::string_view> getOptions(OptType optType) override {
		using enum l10n::String;
		if (optType == OptType::SHORT) {
			return {"OFF", "ECHO", "REV", "F+R"};
		}
		return {l10n::getView(STRING_FOR_OFF), "Space Echo", "Reverse", "Fwd + Rev"};
	}
};

} // namespace deluge::gui::menu_item::delay
