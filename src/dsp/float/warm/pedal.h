/*
 * This file is part of a fork of The Synthstrom Audible Deluge Firmware (Maigre/DelugeFirmware).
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

#include "dsp/float/warm/saturation.h"

/// @file
/// @brief Warmth the pedal way: a low cut, a slow compressor, a soft uneven saturation and a high cut, on one knob.
/// @details The four pieces of a desktop warming unit, working together: the low cut takes off what would make the
/// compressor breathe for nothing, the compressor evens the sound out so that the saturation colours all of it and not
/// its peaks only, and the high cut takes the edge off what the saturation added. It makes a sound denser and rounder.
namespace deluge::dsp::fp::warm {

class Pedal {
public:
	struct Settings {
		float amount = 0.f; ///< [0, 1], 0 being off
		float unit = 1.f;   ///< the level normal signals peak at
	};

	static constexpr float kLowCutHz = 18.f;       ///< at the bottom of the knob
	static constexpr float kLowCutOctaves = 1.1f;  ///< and how far it goes up: 39 Hz
	static constexpr float kHighCutHz = 19000.f;   ///< at the bottom of the knob
	static constexpr float kHighCutOctaves = 1.5f; ///< and how far it comes down: 6.7 kHz
	static constexpr float kThreshold = -7.f;      ///< mean level, dB under the unit, at the bottom of the knob
	static constexpr float kThresholdDown = 14.f;  ///< and how many more at the top
	static constexpr float kKeep = 0.45f;          ///< at the top, the share of a level over the threshold taken off
	static constexpr float kAttackMs = 30.f;
	static constexpr float kReleaseMs = 260.f;
	/// A steady sound at this mean level (dB to the unit) comes out of the compressor as loud as it went in
	static constexpr float kNormal = -12.f;
	static constexpr float kDriveOctaves = 2.3f; ///< gain into the curve at the top of the knob
	static constexpr float kBias = 0.30f;        ///< how far off centre the curve works there
	/// The trim after the curve, in octaves down for an amount a: kTrim1 a + kTrim2 a² + kTrim3 a³. Fitted on the same
	/// sounds as Saturation's, with the same aim
	static constexpr float kTrim1 = 1.09f;
	static constexpr float kTrim2 = 0.48f;
	static constexpr float kTrim3 = -0.41f;

	void configure(float sampleRate) {
		sampleRate_ = sampleRate;
		attack_ = approach(kAttackMs, kRun, sampleRate);
		release_ = approach(kReleaseMs, kRun, sampleRate);
		offsetPole_ = onePole(Saturation::kOffsetHz, sampleRate);
		reset();
	}
	void reset() {
		low_ = offset_ = V2{};
		high_ = {};
		taken_ = 0.f;
		on_ = false;
	}
	/// What the compressor takes off now, in dB (a meter, and the tests)
	[[nodiscard]] float takenDb() const { return taken_; }

	/// The curve for an amount
	[[nodiscard]] static Curve curve(float a, float unit) {
		return Curve::at(std::exp2(kDriveOctaves * a), unit * std::exp2(1.f - (0.7f * a)), kBias * a * (2.f - a),
		                 std::exp2(-a * (kTrim1 + (a * (kTrim2 + (a * kTrim3))))));
	}

	/// Warms @p frames in place. Off costs nothing.
	void process(const Settings& settings, float* left, float* right, size_t frames) {
		const float a = settings.amount;
		if (a <= 0.f) {
			reset();
			return;
		}
		const V2 lowPole = splat2(onePole(kLowCutHz * std::exp2(kLowCutOctaves * a), sampleRate_));
		const V2 offsetPole = splat2(offsetPole_);
		const Pole2 cut = Pole2::at(kHighCutHz * std::exp2(-kHighCutOctaves * a), 0.62f, sampleRate_);
		const Curve to = curve(a, settings.unit);
		const float threshold = kThreshold - (kThresholdDown * a);
		const float share = kKeep * a * (2.f - a);
		const float makeup = std::max(kNormal - threshold, 0.f) * share;
		const float perUnit = 1.f / (settings.unit * settings.unit);
		if (!on_) {
			now_ = to;
			gain_ = fromDb(makeup);
			low_ = V2{};
			on_ = true;
		}

		for (size_t at = 0; at < frames; at += kRun) {
			const size_t count = std::min(kRun, frames - at);
			const float step = 1.f / static_cast<float>(count);
			// The gain and the curve go in a straight line to where the level, as read on the last run, wants them
			const float gainTo = fromDb(makeup - taken_);
			const float gainBy = (gainTo - gain_) * step;
			const Curve by{(to.in - now_.in) * step, (to.bias - now_.bias) * step, (to.rest - now_.rest) * step,
			               (to.scale - now_.scale) * step};
			float gain = gain_;
			Curve c = now_;
			V2 energy{};
			V2 low = low_;
			V2 offset = offset_;
			State2<V2> high = high_;
			for (size_t i = at; i < at + count; i++) {
				V2 x = load(left + i, right + i);
				low = low + lowPole * (x - low);
				x = x - low;
				energy = energy + (x * x);
				gain += gainBy;
				c.in += by.in;
				c.bias += by.bias;
				c.rest += by.rest;
				c.scale += by.scale;
				V2 y = c(x * splat2(gain));
				offset = offset + offsetPole * (y - offset);
				y = y - offset;
				V2 band;
				store(high.tick(splat2(cut.a1), splat2(cut.a2), splat2(cut.a3), y, band), left + i, right + i);
			}
			gain_ = gainTo;
			now_ = to;
			low_ = low;
			offset_ = offset;
			high_ = high;

			// The level of both sides together, so that the image does not move, and what to take off for it
			const float mean = (energy[0] + energy[1]) * 0.5f * step * perUnit;
			const float wanted = std::max((3.0103f * std::log2(mean + 1e-9f)) - threshold, 0.f) * share;
			const bool rising = wanted > taken_;
			const float pace = count == kRun
			                       ? (rising ? attack_ : release_)
			                       : approach(rising ? kAttackMs : kReleaseMs, static_cast<float>(count), sampleRate_);
			taken_ += pace * (wanted - taken_);
		}
	}

private:
	static float fromDb(float db) { return std::exp2(db * (1.f / 6.0206f)); }

	float sampleRate_ = 44100.f;
	float attack_ = 0.f;
	float release_ = 0.f;
	float offsetPole_ = 0.f;
	V2 low_{};
	V2 offset_{};
	State2<V2> high_{};
	Curve now_{};
	float gain_ = 1.f;
	float taken_ = 0.f;
	bool on_ = false;
};

} // namespace deluge::dsp::fp::warm
