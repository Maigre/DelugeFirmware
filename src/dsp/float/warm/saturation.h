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

#include "dsp/float/warm/lanes.h"

/// @file
/// @brief The warmer saturation: a curve that bends one side of the wave more than the other, the lows kept out of it.
/// @details The firmware's own smooth saturation (dsp/smooth_distortion.h on main) is the same on both sides, so it
/// adds odd harmonics only (3rd, 5th). This one works a little off centre, so it adds even ones too (2nd, 4th): an
/// octave above each note, what a tube or a transformer adds. The lows go round it, so a bass stays firm and does not
/// make everything else in the sound pump and blur with it.
namespace deluge::dsp::fp::warm {

/// The curve's shape: (15z - 10z³ + 3z⁵) / 8 for z in [-1, 1], flat at both ends (the firmware's own, off centre here).
inline constexpr float kC1 = 15.f / 8.f;
inline constexpr float kC3 = -10.f / 8.f;
inline constexpr float kC5 = 3.f / 8.f;

template <class V>
[[gnu::always_inline]] inline V softClip(V z) {
	const V z2 = z * z;
	return z * (kC1 + z2 * (kC3 + z2 * kC5));
}

/// The off-centre curve's gains, for one amount.
struct Curve {
	float in = 0.f;    ///< a sample times this, plus the bias, is the curve's z
	float bias = 0.f;  ///< how far off centre it works
	float rest = 0.f;  ///< the curve at the bias, taken off so silence stays silence
	float scale = 0.f; ///< out of the curve, back in samples

	/// @p gain is what a small signal comes out multiplied by before the trim, @p ceiling where the curve flattens
	static Curve at(float gain, float ceiling, float bias, float trim) {
		const float open = 1.f - (bias * bias);
		const float slope = kC1 * open * open; // the curve's slope at the bias
		return {gain / (slope * ceiling), bias, softClip(bias), ceiling * trim};
	}
	[[gnu::always_inline]] V2 operator()(V2 x) const {
		const V2 z = clamp((x * splat2(in)) + splat2(bias), splat2(-1.f), splat2(1.f));
		return (softClip(z) - splat2(rest)) * splat2(scale);
	}
};

class Saturation {
public:
	struct Settings {
		float drive = 0.f; ///< [0, 1], 0 being off
		float unit = 1.f;  ///< the level normal signals peak at
		bool operator==(const Settings&) const = default;
	};

	/// Gain into the curve at the top of the knob, in octaves: 24 dB
	static constexpr float kDriveOctaves = 4.f;
	/// How far off centre the curve works at the top of the knob; it gets there early, warmth being for low drives
	static constexpr float kBias = 0.38f;
	/// Below this the sound goes round the curve
	static constexpr float kLowsHz = 140.f;
	/// Takes off the standing offset an uneven curve leaves
	static constexpr float kOffsetHz = 12.f;
	/// The output trim, in octaves down for a drive d: kTrim1 d + kTrim2 d² + kTrim3 d³. It brings what went through
	/// the curve back to the level it had, so the knob changes the colour, not the loudness nor the share of the lows
	/// (held to the whole's loudness instead, the lows end up buried and the sound comes out brighter). Fitted on
	/// drums, a bass, chords and a full mix peaking at the unit
	static constexpr float kTrim1 = 4.11f;
	static constexpr float kTrim2 = -0.14f;
	static constexpr float kTrim3 = -1.43f;

	void configure(float sampleRate) {
		lowsPole_ = onePole(kLowsHz, sampleRate);
		offsetPole_ = onePole(kOffsetHz, sampleRate);
		reset();
	}
	void reset() {
		lows_ = offset_ = V2{};
		on_ = false;
	}

	[[nodiscard]] static Curve curve(const Settings& s) {
		const float d = s.drive;
		const float ceiling = s.unit * std::exp2(1.f - d);
		const float trim = std::exp2(-d * (kTrim1 + (d * (kTrim2 + (d * kTrim3)))));
		return Curve::at(std::exp2(kDriveOctaves * d), ceiling, kBias * d * (2.f - d), trim);
	}

	/// Saturates @p frames in place, going from the last call's settings to these across it. Off costs nothing.
	void process(const Settings& settings, float* left, float* right, size_t frames) {
		if (settings.drive <= 0.f) {
			reset();
			return;
		}
		const Curve to = curve(settings);
		if (!on_) {
			now_ = to;
			lows_ = load(left, right); // the sound is already there when the knob leaves 0: no thump
			on_ = true;
		}
		const float step = 1.f / static_cast<float>(frames);
		const Curve by{(to.in - now_.in) * step, (to.bias - now_.bias) * step, (to.rest - now_.rest) * step,
		               (to.scale - now_.scale) * step};
		Curve c = now_;
		V2 lows = lows_;
		V2 offset = offset_;
		const V2 lowsPole = splat2(lowsPole_);
		const V2 offsetPole = splat2(offsetPole_);
		for (size_t i = 0; i < frames; i++) {
			c.in += by.in;
			c.bias += by.bias;
			c.rest += by.rest;
			c.scale += by.scale;
			const V2 x = load(left + i, right + i);
			lows = lows + lowsPole * (x - lows);
			V2 y = c(x - lows);
			offset = offset + offsetPole * (y - offset);
			y = y - offset;
			store(lows + y, left + i, right + i);
		}
		now_ = to;
		lows_ = lows;
		offset_ = offset;
	}

private:
	float lowsPole_ = 0.f;
	float offsetPole_ = 0.f;
	V2 lows_{};
	V2 offset_{};
	Curve now_{};
	bool on_ = false;
};

} // namespace deluge::dsp::fp::warm
