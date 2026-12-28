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

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

/// @file
/// @brief The lanes, filters and small maths the fork's warm effects share (fork/warm-sound.md).
/// @details Written for main and next at once: it includes nothing of either, and its lanes are the compiler's own
/// vector types, which GCC (main) and clang (next) both have and both turn into NEON. A stereo frame is one V2,
/// {left, right}, so a filter that must run a sample at a time still does both channels in one step.
///
/// Levels: every effect takes float samples at any scale, and a `unit`, the level normal signals peak at there. Audio
/// is stereo, one buffer a channel, processed in place.
namespace deluge::dsp::fp::warm {

using V2 = float __attribute__((vector_size(8)));
using V4 = float __attribute__((vector_size(16)));
using I2 = int32_t __attribute__((vector_size(8)));

/// The effects read their levels and move their gains every this many frames, ramping in between.
inline constexpr size_t kRun = 32;

[[gnu::always_inline]] inline V2 splat2(float x) {
	return V2{x, x};
}
[[gnu::always_inline]] inline V4 splat4(float x) {
	return V4{x, x, x, x};
}
[[gnu::always_inline]] inline V2 load(const float* left, const float* right) {
	return V2{*left, *right};
}
[[gnu::always_inline]] inline void store(V2 x, float* left, float* right) {
	*left = x[0];
	*right = x[1];
}
[[gnu::always_inline]] inline V2 clamp(V2 x, V2 low, V2 high) {
	x = x < low ? low : x;
	return x > high ? high : x;
}

/// The pole of a one-pole filter at @p hz: state += pole * (x - state).
[[nodiscard]] inline float onePole(float hz, float sampleRate) {
	return 1.f - std::exp(-6.2831853f * hz / sampleRate);
}

/// How far a level moves toward its target over @p frames, for a time constant in ms.
[[nodiscard]] inline float approach(float ms, float frames, float sampleRate) {
	return 1.f - std::exp(-frames * 1000.f / (ms * sampleRate));
}

/// The gains of a trapezoidal two-pole filter (Zavalishin's, as next's fp::Svf has it).
struct Pole2 {
	float a1 = 1.f, a2 = 0.f, a3 = 0.f;
	float k = 1.f; ///< 1 / Q

	static Pole2 at(float hz, float q, float sampleRate) {
		const float g = std::tan(3.14159265f * std::min(hz / sampleRate, 0.49f));
		const float k = 1.f / q;
		const float a1 = 1.f / (1.f + (g * (g + k)));
		return {a1, g * a1, g * g * a1, k};
	}
};

/// A two-pole filter's state, for a frame, or four of them at once.
template <class V>
struct State2 {
	V ic1{};
	V ic2{};

	/// One step. The low-pass is returned, the band-pass left in @p band (peak gain Q)
	[[gnu::always_inline]] V tick(V a1, V a2, V a3, V x, V& band) {
		const V v3 = x - ic2;
		const V v1 = (a1 * ic1) + (a2 * v3);
		const V v2 = ic2 + (a2 * ic1) + (a3 * v3);
		ic1 = v1 + v1 - ic1;
		ic2 = v2 + v2 - ic2;
		band = v1;
		return v2;
	}
};

/// A pair of two-pole low-passes in a row: four poles, flat up to the corner (Butterworth).
class LowPass4 {
public:
	void set(float hz, float sampleRate) {
		first_ = Pole2::at(hz, 0.5411961f, sampleRate);
		second_ = Pole2::at(hz, 1.3065630f, sampleRate);
	}
	void reset() { s1_ = s2_ = {}; }
	[[gnu::always_inline]] V2 tick(V2 x) {
		V2 band;
		const V2 y = s1_.tick(splat2(first_.a1), splat2(first_.a2), splat2(first_.a3), x, band);
		return s2_.tick(splat2(second_.a1), splat2(second_.a2), splat2(second_.a3), y, band);
	}

private:
	Pole2 first_, second_;
	State2<V2> s1_, s2_;
};

} // namespace deluge::dsp::fp::warm
