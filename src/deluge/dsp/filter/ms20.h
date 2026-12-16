/*
 * Copyright © 2024 Synthstrom Audible Limited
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

#include "dsp/filter/filter.h"
#include "util/fixedpoint.h"

namespace deluge::dsp::filter {

/// Korg MS-20 inspired 12 dB/oct (2-pole) Sallen-Key filter with asymmetric
/// diode-style saturation inside the resonance feedback loop.
class MS20Filter : public Filter<MS20Filter> {
public:
	MS20Filter() = default;

	q31_t setConfig(q31_t frequency, q31_t resonance, FilterMode mode, q31_t morph, q31_t filterGain);
	void doFilter(q31_t* startSample, q31_t* endSample, int32_t sampleIncrement);
	void doFilterStereo(q31_t* startSample, q31_t* endSample);
	void resetFilter() {
		l.reset();
		r.reset();
	}

private:
	struct MS20State {
		q31_t s1{0};
		q31_t s2{0};
		q31_t fb{0};
		void reset() {
			s1 = 0;
			s2 = 0;
			fb = 0;
		}
	};

	[[gnu::always_inline]] inline q31_t stepLPF(q31_t input, MS20State& state);
	[[gnu::always_inline]] inline q31_t stepHPF(q31_t input, MS20State& state);

	MS20State l;
	MS20State r;

	q31_t resGain{0};    // q29: resonance feedback gain (~0 .. 2.0)
	q31_t inputScale{0}; // q31: passband headroom / drive scaling
	q31_t driveAmt{0};   // q31: extra diode drive from morph
	bool isHPF{false};
};

} // namespace deluge::dsp::filter
