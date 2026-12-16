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

/// @brief Dispersive Spring Reverb using cascaded short all-pass chirp dispersion + modulated tank loop
class Spring : public Mutable {
	constexpr static float kRatio = 29761.f / kSampleRate;
	constexpr static size_t max_excursion = 10.f * kRatio;
	constexpr static size_t kInterpolationGuard = 1;
	constexpr static float kDecayMin = 0.15f;
	constexpr static float kDecayMax = 0.88f;

public:
	void process(std::span<q31_t> in, std::span<StereoSample> output) override {
		typename FxEngine::Context c;

		// 6 short dispersive all-passes for classic coiled-spring "boing" chirp
		typename FxEngine::AllPass disp1(47 * kRatio);
		typename FxEngine::AllPass disp2(61 * kRatio);
		typename FxEngine::AllPass disp3(79 * kRatio);
		typename FxEngine::AllPass disp4(103 * kRatio);
		typename FxEngine::AllPass disp5(131 * kRatio);
		typename FxEngine::AllPass disp6(167 * kRatio);

		// Two asymmetric spring tank paths
		typename FxEngine::AllPass dap1((313 * kRatio) + max_excursion + kInterpolationGuard);
		typename FxEngine::DelayLine del1(1877 * kRatio);
		typename FxEngine::AllPass dap2((409 * kRatio) + max_excursion + kInterpolationGuard);
		typename FxEngine::DelayLine del2(1597 * kRatio);

		FxEngine::ConstructTopology(engine_, {&disp1, &disp2, &disp3, &disp4, &disp5, &disp6, //<
		                                      &dap1, &del1, &dap2, &del2});

		const float kdecay = reverb_time_;
		// Width/Diffusion controls spring chirp dispersion intensity
		const float kDisp = 0.45f + width_ * 0.30f;
		const float kdamp = std::min(0.92f, lp_);

		float lp_1 = lp_decay_1_;
		float lp_2 = lp_decay_2_;
		float lp_band = lp_band_;

		for (size_t frame = 0; frame < in.size(); ++frame) {
			engine_.Advance();

			const float input_sample = in[frame] / static_cast<float>(std::numeric_limits<int32_t>::max());
			c.Set(input_sample);
			// Spring bandpass character (~4.5 kHz upper limit)
			c.Lp(lp_band, 0.55f);

			disp1.Process(c, kDisp);
			disp2.Process(c, kDisp);
			disp3.Process(c, kDisp);
			disp4.Process(c, kDisp);
			disp5.Process(c, kDisp);
			disp6.Process(c, kDisp);
			float dispersed = c.Get();

			c.Set(dispersed);
			c.Add(kdecay * del2.Read(del2.length));
			dap1.ProcessInterpolate(c, 313.0f * kRatio, LFO_1, max_excursion, -0.62f);
			del1.Process(c);
			c.Lp(lp_1, kdamp);
			c.Multiply(kdecay);

			c.Add(dispersed * 0.7f);
			dap2.ProcessInterpolate(c, 409.0f * kRatio, LFO_2, max_excursion, -0.58f);
			del2.Process(c);
			c.Lp(lp_2, kdamp);

			float left_sum = 0.75f * del1.at(211 * kRatio) - 0.55f * del2.at(733 * kRatio)
			                 + 0.45f * disp4.at(37 * kRatio);
			left_sum = left_sum - dsp::OnePole(hp_l_, left_sum, std::max(hp_cutoff_, 0.02f));
			left_sum = dsp::OnePole(lp_l_, left_sum, lp_cutoff_);

			float right_sum = 0.75f * del2.at(257 * kRatio) - 0.55f * del1.at(881 * kRatio)
			                  + 0.45f * disp6.at(53 * kRatio);
			right_sum = right_sum - dsp::OnePole(hp_r_, right_sum, std::max(hp_cutoff_, 0.02f));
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
	void setWidth(float value) override { width_ = std::clamp(value, 0.0f, 1.0f); }
	[[nodiscard]] float getWidth() const override { return width_; }

private:
	float lp_band_ = 0.0f;
	float width_ = 0.5f;
};

} // namespace deluge::dsp::reverb
