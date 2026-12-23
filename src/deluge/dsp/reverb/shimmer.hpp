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

/// @brief Octave-up Shimmer Tank Reverb (figure-8 plate/hall tank + dual-grain +12st feedback pitch shifter)
class Shimmer : public Mutable {
	constexpr static float kRatio = 29761.f / kSampleRate;
	constexpr static size_t max_excursion = 14.f * kRatio;
	constexpr static size_t kInterpolationGuard = 1;
	constexpr static float kDecayMin = 0.25f;
	constexpr static float kDecayMax = 0.96f;
	constexpr static int kPitchBufSize = 2048;
	constexpr static int kPitchMask = kPitchBufSize - 1;

public:
	void process(std::span<q31_t> in, std::span<StereoSample> output) override {
		typename FxEngine::Context c;

		typename FxEngine::AllPass ap1(113 * kRatio);
		typename FxEngine::AllPass ap2(83 * kRatio);
		typename FxEngine::AllPass ap3(251 * kRatio);
		typename FxEngine::AllPass ap4(191 * kRatio);

		typename FxEngine::AllPass dap1a((509 * kRatio) + max_excursion + kInterpolationGuard);
		typename FxEngine::DelayLine del1a(2903 * kRatio);
		typename FxEngine::AllPass dap1b(1223 * kRatio);
		typename FxEngine::DelayLine del1b(2417 * kRatio);

		typename FxEngine::AllPass dap2a((661 * kRatio) + max_excursion + kInterpolationGuard);
		typename FxEngine::DelayLine del2a(2719 * kRatio);
		typename FxEngine::AllPass dap2b(1601 * kRatio);
		typename FxEngine::DelayLine del2b(2113 * kRatio);

		FxEngine::ConstructTopology(engine_, {&ap1, &ap2, &ap3, &ap4,         //<
		                                      &dap1a, &del1a, &dap1b, &del1b, //<
		                                      &dap2a, &del2a, &dap2b, &del2b});

		const float kdecay = reverb_time_;
		const float kid1 = 0.76f;
		const float kid2 = 0.68f;
		const float kdd1 = 0.70f;
		const float kdd2 = std::clamp(kdecay + 0.15f, 0.28f, 0.52f);
		const float kdamp = std::min(0.98f, lp_ + (1.0f - lp_) * 0.20f);
		const float shimmerMix = 0.15f + width_ * 0.45f; // Width/Diffusion controls octave-up shimmer amount

		float lp_1 = lp_decay_1_;
		float lp_2 = lp_decay_2_;
		float lp_band = lp_band_;

		for (size_t frame = 0; frame < in.size(); ++frame) {
			engine_.Advance();

			const float input_sample = in[frame] / static_cast<float>(std::numeric_limits<int32_t>::max());
			c.Set(input_sample);
			c.Lp(lp_band, 0.9995f);

			ap1.Process(c, kid1);
			ap2.Process(c, kid1);
			ap3.Process(c, kid2);
			ap4.Process(c, kid2);
			float apout = c.Get();

			// Dual-grain +12 semitone pitch shifter on tank feedback
			float tankTail = del2b.Read(del2b.length);
			pitchBuf_[pitchWrite_] = tankTail;
			float g1 = pitchPhase_;
			float g2 = pitchPhase_ + 0.5f;
			if (g2 >= 1.0f) {
				g2 -= 1.0f;
			}
			// Raised triangle window: 1 - |2p - 1|
			float w1 = 1.0f - std::abs(2.0f * g1 - 1.0f);
			float w2 = 1.0f - std::abs(2.0f * g2 - 1.0f);
			auto readPitch = [&](float gp) -> float {
				float delay = (1.0f - gp) * 1024.0f + 4.0f; // 2x speed read (+1 octave)
				int32_t dInt = static_cast<int32_t>(delay);
				float frac = delay - static_cast<float>(dInt);
				float s0 = pitchBuf_[(pitchWrite_ - dInt) & kPitchMask];
				float s1 = pitchBuf_[(pitchWrite_ - dInt - 1) & kPitchMask];
				return s0 + frac * (s1 - s0);
			};
			float pitched = (readPitch(g1) * w1 + readPitch(g2) * w2) * 1.15f;
			pitchPhase_ += 1.0f / 1024.0f;
			if (pitchPhase_ >= 1.0f) {
				pitchPhase_ -= 1.0f;
			}
			pitchWrite_ = (pitchWrite_ + 1) & kPitchMask;

			float feedbackSig = tankTail * (1.0f - shimmerMix) + pitched * shimmerMix;

			c.Set(apout);
			c.Add(kdecay * feedbackSig);
			dap1a.ProcessInterpolate(c, 509.0f * kRatio, LFO_2, max_excursion, -kdd1);
			del1a.Process(c);
			c.Lp(lp_1, kdamp);
			c.Multiply(kdecay);
			dap1b.Process(c, kdd2);
			del1b.Process(c);

			c.Multiply(kdecay);
			c.Add(apout);
			dap2a.ProcessInterpolate(c, 661.0f * kRatio, LFO_1, max_excursion, -kdd1);
			del2a.Process(c);
			c.Lp(lp_2, kdamp);
			c.Multiply(kdecay);
			dap2b.Process(c, kdd2);
			del2b.Process(c);

			float left_sum = 0.56f * del2a.at(199 * kRatio) + 0.56f * del2a.at(1951 * kRatio)
			                 - 0.54f * dap2b.at(1193 * kRatio) + 0.56f * del2b.at(1307 * kRatio)
			                 - 0.54f * del1a.at(1291 * kRatio) - 0.50f * dap1b.at(149 * kRatio);
			left_sum = left_sum - dsp::OnePole(hp_l_, left_sum, hp_cutoff_);
			left_sum = dsp::OnePole(lp_l_, left_sum, lp_cutoff_);

			float right_sum = 0.56f * del1a.at(257 * kRatio) + 0.56f * del1a.at(2333 * kRatio)
			                  - 0.54f * dap1b.at(809 * kRatio) + 0.56f * del1b.at(1741 * kRatio)
			                  - 0.54f * del2a.at(1399 * kRatio) - 0.50f * dap2b.at(271 * kRatio);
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
	void setWidth(float value) override { width_ = std::clamp(value, 0.0f, 1.0f); }
	[[nodiscard]] float getWidth() const override { return width_; }

private:
	float lp_band_ = 0.0f;
	float width_ = 0.5f;
	float pitchBuf_[kPitchBufSize]{};
	int pitchWrite_ = 0;
	float pitchPhase_ = 0.0f;
};

} // namespace deluge::dsp::reverb
