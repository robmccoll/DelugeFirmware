/*
 * Copyright © 2026 Synthstrom Audible Limited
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
#include "mutable.hpp"

namespace deluge::dsp::reverb {

/// @brief Bright, dense EMT-140-inspired stereo Plate Reverb
/// Shorter, prime-scaled figure-8 tank with high input diffusion and multi-tap pickup
class Plate : public Mutable {
	constexpr static float kRatio = 29761.f / kSampleRate;
	constexpr static size_t max_excursion = 12.f * kRatio;
	constexpr static size_t kInterpolationGuard = 1;
	constexpr static float kDecayMin = 0.12f;
	constexpr static float kDecayMax = 0.92f;
	float lp_band_ = 0.0f;

public:
	void process(std::span<q31_t> in, std::span<StereoSample> output) override {
		typename FxEngine::Context c;

		// Tight, high-density input diffusers for instant plate wash
		typename FxEngine::AllPass ap1(97 * kRatio);
		typename FxEngine::AllPass ap2(73 * kRatio);
		typename FxEngine::AllPass ap3(211 * kRatio);
		typename FxEngine::AllPass ap4(163 * kRatio);

		// Compact prime-ratio figure-8 plate tank (~0.55x hall lengths)
		typename FxEngine::AllPass dap1a((431 * kRatio) + max_excursion + kInterpolationGuard);
		typename FxEngine::DelayLine del1a(2411 * kRatio);
		typename FxEngine::AllPass dap1b(1031 * kRatio);
		typename FxEngine::DelayLine del1b(2027 * kRatio);

		typename FxEngine::AllPass dap2a((557 * kRatio) + max_excursion + kInterpolationGuard);
		typename FxEngine::DelayLine del2a(2287 * kRatio);
		typename FxEngine::AllPass dap2b(1381 * kRatio);
		typename FxEngine::DelayLine del2b(1741 * kRatio);

		FxEngine::ConstructTopology(engine_, {&ap1, &ap2, &ap3, &ap4,         //<
		                                      &dap1a, &del1a, &dap1b, &del1b, //<
		                                      &dap2a, &del2a, &dap2b, &del2b});

		const float kdecay = reverb_time_;
		const float kid1 = 0.78f;
		const float kid2 = 0.70f;
		const float kdd1 = 0.72f;
		const float kdd2 = std::clamp(kdecay + 0.18f, 0.30f, 0.56f);

		// Plate preserves more high-end shimmer than hall
		const float kdamp = std::min(0.99f, lp_ + (1.0f - lp_) * 0.25f);
		const float kbandwidth = 0.9998f;

		float lp_1 = lp_decay_1_;
		float lp_2 = lp_decay_2_;
		float lp_band = lp_band_;

		for (size_t frame = 0; frame < in.size(); ++frame) {
			engine_.Advance();

			const float input_sample = in[frame] / static_cast<float>(std::numeric_limits<int32_t>::max());
			c.Set(input_sample);
			c.Lp(lp_band, kbandwidth);

			ap1.Process(c, kid1);
			ap2.Process(c, kid1);
			ap3.Process(c, kid2);
			ap4.Process(c, kid2);
			float apout = c.Get();

			c.Set(apout);
			c.Add(kdecay * del2b.Read(del2b.length));
			dap1a.ProcessInterpolate(c, 431.0f * kRatio, LFO_2, max_excursion, -kdd1);
			del1a.Process(c);
			c.Lp(lp_1, kdamp);
			c.Multiply(kdecay);
			dap1b.Process(c, kdd2);
			del1b.Process(c);

			c.Multiply(kdecay);
			c.Add(apout);
			dap2a.ProcessInterpolate(c, 557.0f * kRatio, LFO_1, max_excursion, -kdd1);
			del2a.Process(c);
			c.Lp(lp_2, kdamp);
			c.Multiply(kdecay);
			dap2b.Process(c, kdd2);
			del2b.Process(c);

			// Multi-tap stereo plate pickups
			float left_sum = 0.0f;
			left_sum += 0.58f * del2a.at(163 * kRatio);
			left_sum += 0.58f * del2a.at(1613 * kRatio);
			left_sum -= 0.55f * dap2b.at(997 * kRatio);
			left_sum += 0.58f * del2b.at(1091 * kRatio);
			left_sum -= 0.55f * del1a.at(1103 * kRatio);
			left_sum -= 0.52f * dap1b.at(127 * kRatio);
			left_sum -= 0.55f * del1b.at(613 * kRatio);
			left_sum = left_sum - dsp::OnePole(hp_l_, left_sum, hp_cutoff_);
			left_sum = dsp::OnePole(lp_l_, left_sum, lp_cutoff_);

			float right_sum = 0.0f;
			right_sum += 0.58f * del1a.at(211 * kRatio);
			right_sum += 0.58f * del1a.at(1949 * kRatio);
			right_sum -= 0.55f * dap1b.at(673 * kRatio);
			right_sum += 0.58f * del1b.at(1453 * kRatio);
			right_sum -= 0.55f * del2a.at(1181 * kRatio);
			right_sum -= 0.52f * dap2b.at(229 * kRatio);
			right_sum -= 0.55f * del2b.at(89 * kRatio);
			right_sum = right_sum - dsp::OnePole(hp_r_, right_sum, hp_cutoff_);
			right_sum = dsp::OnePole(lp_r_, right_sum, lp_cutoff_);

			q31_t output_left = dsp::toQ31Saturating(left_sum * kOutputGain);
			q31_t output_right = dsp::toQ31Saturating(right_sum * kOutputGain);

			output[frame].l += multiply_32x32_rshift32_rounded(output_left, getPanLeft());
			output[frame].r += multiply_32x32_rshift32_rounded(output_right, getPanRight());
		}

		lp_decay_1_ = lp_1;
		lp_decay_2_ = lp_2;
		lp_band_ = lp_band;
	}

	void setRoomSize(float value) override { reverb_time_ = util::map(value, 0.f, 1.f, kDecayMin, kDecayMax); }
};

} // namespace deluge::dsp::reverb
