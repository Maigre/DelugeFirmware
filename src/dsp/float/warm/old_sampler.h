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
/// @brief The old samplers: what a sound becomes when an early digital sampler has recorded it and plays it back.
/// @details Four things in a row, as in the machines: a filter before the recording, a lower sample rate, few bits,
/// and a filter (or nearly none) on the way out. The filters are what the firmware's decimation and bitcrush lack:
/// the first keeps the sound from folding back on itself too harshly, the second rounds off the steps.
///
/// The settings are in the manner of the machines, not models of their circuits. What a real one adds by repitching
/// each note happens where samples are played, not here.
namespace deluge::dsp::fp::warm {

/// What makes a machine.
struct Machine {
	float rate;      ///< Hz it records at
	float bits;      ///< of the recording
	float inCorner;  ///< the filter before it, as a share of the rate
	float outCorner; ///< the filter after it, as a share of the rate (above 0.5 lets the steps' own edge through)
	float headroom;  ///< the full scale of the recording, in units
};

/// 26 kHz and 12 bits, a filter in and hardly one out: crisp and gritty, for drums.
inline constexpr Machine kTwelveBitDrums{26040.f, 12.f, 0.42f, 0.62f, 2.f};
/// 12 bits with the rate turned down and steep filters that follow it: dull, thick and round.
inline constexpr Machine kTwelveBitTurnedDown{15000.f, 12.f, 0.40f, 0.42f, 2.f};
/// 8 bits at 22 kHz: grain, and a hiss that follows the sound.
inline constexpr Machine kEightBit{22050.f, 8.f, 0.40f, 0.48f, 1.41f};

class OldSampler {
public:
	struct Settings {
		Machine machine = kTwelveBitDrums;
		float down = 0.f; ///< octaves the rate is turned down from the machine's own, its filters following
		float unit = 1.f; ///< the level normal signals peak at
	};

	void configure(float sampleRate) {
		sampleRate_ = sampleRate;
		rate_ = 0.f;
		reset();
	}
	void reset() {
		in_.reset();
		out_.reset();
		before_ = held_ = V2{};
		phase_ = 0.f;
	}

	void process(const Settings& settings, float* left, float* right, size_t frames) {
		const Machine& m = settings.machine;
		const float rate = std::min(m.rate * std::exp2(-settings.down), sampleRate_ * 0.98f);
		if (rate != rate_ || m.inCorner != inCorner_ || m.outCorner != outCorner_) {
			rate_ = rate;
			inCorner_ = m.inCorner;
			outCorner_ = m.outCorner;
			in_.set(std::min(rate * m.inCorner, sampleRate_ * 0.45f), sampleRate_);
			out_.set(std::min(rate * m.outCorner, sampleRate_ * 0.45f), sampleRate_);
		}
		// The recording's steps: `steps` of them on each side of the wave
		const float steps = std::exp2(m.bits - 1.f);
		const float full = settings.unit * m.headroom;
		const V2 toSteps = splat2(steps / full);
		const V2 fromSteps = splat2(full / steps);
		const V2 middle = splat2(steps + 0.5f); // 0 lands in the middle of a step, so silence stays silence
		const V2 lowest = splat2(0.5f);
		const V2 highest = splat2((2.f * steps) - 0.5f);
		const V2 zero = splat2(steps);

		const float increment = rate / sampleRate_; // recorded samples a frame, below 1
		const float perIncrement = 1.f / increment;
		float phase = phase_;
		V2 before = before_;
		V2 held = held_;
		for (size_t i = 0; i < frames; i++) {
			const V2 x = in_.tick(load(left + i, right + i));
			phase += increment;
			V2 y = held;
			if (phase >= 1.f) {
				phase -= 1.f;
				// The machine's clock ticks between two of our frames, `late` of a frame before this one. It records
				// the sound where it is at that instant, and its step falls there too: this frame gets each side's
				// share. Ticking on our frames only would add a jitter no machine has
				const float late = phase * perIncrement;
				const V2 there = x + splat2(late) * (before - x);
				const V2 n = clamp((there * toSteps) + middle, lowest, highest);
				const V2 stepped = (__builtin_convertvector(__builtin_convertvector(n, I2), V2) - zero) * fromSteps;
				y = held + splat2(late) * (stepped - held);
				held = stepped;
			}
			before = x;
			store(out_.tick(y), left + i, right + i);
		}
		phase_ = phase;
		before_ = before;
		held_ = held;
	}

private:
	LowPass4 in_, out_;
	V2 before_{};
	V2 held_{};
	float phase_ = 0.f;
	float sampleRate_ = 44100.f;
	float rate_ = 0.f;
	float inCorner_ = 0.f;
	float outCorner_ = 0.f;
};

} // namespace deluge::dsp::fp::warm
