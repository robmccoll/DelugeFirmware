/*
 * Copyright (c) 2014-2023 Synthstrom Audible Limited
 *
 * This file is part of The Synthstrom Audible Deluge Firmware.
 *
 * The Synthstrom Audible Deluge Firmware is free software: you can redistribute it and/or modify it under the
 * terms of the GNU General Public License as published by the Free Software Foundation,
 * either version 3 of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 * without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with this program.
 * If not, see <https://www.gnu.org/licenses/>.
 */
#pragma once

#include "definitions_cxx.hpp"
#include "gui/l10n/l10n.h"
#include "gui/menu_item/formatted_title.h"
#include "gui/menu_item/selection.h"
#include "gui/ui/sound_editor.h"
#include "processing/sound/sound.h"

namespace deluge::gui::menu_item::envelope {

class Cycle final : public Selection, public FormattedTitle {
public:
	Cycle(l10n::String newName, l10n::String title, uint8_t envelopeIndex)
	    : Selection(newName), FormattedTitle(title, envelopeIndex + 1), envelopeIndex_(envelopeIndex) {}

	[[nodiscard]] std::string_view getTitle() const override { return FormattedTitle::title(); }

	void readCurrentValue() override {
		if (soundEditor.currentSound != nullptr) {
			this->setValue(util::to_underlying(soundEditor.currentSound->envelopeCycleMode[envelopeIndex_]));
		}
	}

	void writeCurrentValue() override {
		if (soundEditor.currentSound != nullptr) {
			soundEditor.currentSound->envelopeCycleMode[envelopeIndex_] = this->getValue<EnvelopeCycleMode>();
		}
	}

	deluge::vector<std::string_view> getOptions(OptType optType) override {
		(void)optType;
		return {
		    l10n::getView(l10n::String::STRING_FOR_OFF),
		    l10n::getView(l10n::String::STRING_FOR_GATE),
		    l10n::getView(l10n::String::STRING_FOR_LOOP),
		};
	}

private:
	uint8_t envelopeIndex_;
};

} // namespace deluge::gui::menu_item::envelope
