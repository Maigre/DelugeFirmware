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
#include <array>

/// @file
/// @brief Warmth the balance way: the sound split into eight bands, those that stick out brought down a little and the
/// buried ones brought up, all the time.
/// @details Each band's level is read several hundred times a second and compared with the straight line (level against
/// octaves) that fits all eight best, so the sound keeps its own tilt, bright or dark, and only what departs from it is
/// corrected. The correction is a share of the departure, a few dB at most, and the whole keeps its loudness. It gives
/// space more than colour, and is meant for a whole song.
///
/// The same filters read the bands and correct them: the output is the sound plus each band times (its gain - 1), so
/// with every gain at 1 the sound goes through untouched.
namespace deluge::dsp::fp::warm {

class Balance {
public:
	static constexpr size_t kBands = 8;

	struct Settings {
		float amount = 0.f; ///< [0, 1], 0 being off
		float unit = 1.f;   ///< the level normal signals peak at
	};

	static constexpr float kLowestHz = 60.f;
	static constexpr float kHighestHz = 12000.f;
	static constexpr float kQ = 1.2f;          ///< each band about an octave wide, meeting its neighbours
	static constexpr float kShare = 0.75f;     ///< at the top of the knob, how much of a departure is corrected
	static constexpr float kMostDb = 7.f;      ///< and never more than this
	static constexpr float kReadMs = 60.f;     ///< how long a band's level is read over
	static constexpr float kDownMs = 25.f;     ///< a band that sticks out comes down in about this
	static constexpr float kUpMs = 140.f;      ///< and a buried one comes up in about this
	static constexpr float kQuietDb = 36.f;    ///< a band this far under the loudest holds no sound: it is left alone
	static constexpr float kSilenceDb = -66.f; ///< to the unit: under it nothing is corrected
	static constexpr size_t kReadEvery = 2 * kRun;

	/// The middle of a band, in Hz
	[[nodiscard]] static float bandHz(size_t band) {
		return kLowestHz * std::exp2(std::log2(kHighestHz / kLowestHz) * static_cast<float>(band) / (kBands - 1));
	}

	void configure(float sampleRate) {
		sampleRate_ = sampleRate;
		for (size_t b = 0; b < kBands; b++) {
			const Pole2 p = Pole2::at(bandHz(b), kQ, sampleRate);
			a1_[b / 4][b % 4] = p.a1;
			a2_[b / 4][b % 4] = p.a2;
			a3_[b / 4][b % 4] = p.a3;
		}
		// How much of a band's sound its neighbours read, one to three bands away: the filters overlap
		const float ratio = bandHz(1) / bandHz(0);
		float apart = 1.f;
		for (float& leak : leak_) {
			apart *= ratio;
			const float off = kQ * (apart - (1.f / apart));
			leak = 1.f / (1.f + (off * off));
		}
		reset();
	}
	void reset() {
		left_ = {};
		right_ = {};
		extra_ = {};
		level_ = {};
		db_ = {};
		heard_ = given_ = 0.f;
		trim_ = 1.f;
		on_ = false;
	}
	/// What a band is corrected by now, in dB (a display, and the tests)
	[[nodiscard]] float correctionDb(size_t band) const { return db_[band]; }

	/// Rebalances @p frames in place. Off costs nothing.
	void process(const Settings& settings, float* left, float* right, size_t frames) {
		if (settings.amount <= 0.f) {
			if (on_) {
				reset();
			}
			return;
		}
		on_ = true;
		for (size_t at = 0; at < frames; at += kReadEvery) {
			run(settings, left + at, right + at, std::min(kReadEvery, frames - at));
		}
	}

private:
	using Bands = std::array<float, kBands>;

	void run(const Settings& settings, float* left, float* right, size_t count) {
		const float step = 1.f / static_cast<float>(count);
		std::array<V4, 2> to{};
		for (size_t b = 0; b < kBands; b++) {
			to[b / 4][b % 4] = std::exp2(db_[b] * (1.f / 6.0206f)) - 1.f;
		}
		const float trimTo = std::sqrt((heard_ + 1e-12f) / (given_ + 1e-12f));
		const V4 by0 = (to[0] - extra_[0]) * step;
		const V4 by1 = (to[1] - extra_[1]) * step;
		const float trimBy = (trimTo - trim_) * step;
		V4 g0 = extra_[0];
		V4 g1 = extra_[1];
		float trim = trim_;
		V4 energy0{};
		V4 energy1{};
		V2 heard{};
		V2 given{};
		State2<V4> l0 = left_[0];
		State2<V4> l1 = left_[1];
		State2<V4> r0 = right_[0];
		State2<V4> r1 = right_[1];
		constexpr float k = 1.f / kQ; // a band-pass peaks at Q: this brings it to 1
		for (size_t i = 0; i < count; i++) {
			const V4 xl = splat4(left[i]);
			const V4 xr = splat4(right[i]);
			V4 bl0;
			V4 bl1;
			V4 br0;
			V4 br1;
			l0.tick(a1_[0], a2_[0], a3_[0], xl, bl0);
			r0.tick(a1_[0], a2_[0], a3_[0], xr, br0);
			l1.tick(a1_[1], a2_[1], a3_[1], xl, bl1);
			r1.tick(a1_[1], a2_[1], a3_[1], xr, br1);
			energy0 = energy0 + (bl0 * bl0) + (br0 * br0);
			energy1 = energy1 + (bl1 * bl1) + (br1 * br1);
			g0 = g0 + by0;
			g1 = g1 + by1;
			trim += trimBy;
			const V4 cl = (bl0 * g0) + (bl1 * g1);
			const V4 cr = (br0 * g0) + (br1 * g1);
			const V2 x = load(left + i, right + i);
			const V2 y = x + splat2(k) * V2{(cl[0] + cl[1]) + (cl[2] + cl[3]), (cr[0] + cr[1]) + (cr[2] + cr[3])};
			heard = heard + (x * x);
			given = given + (y * y);
			store(y * splat2(trim), left + i, right + i);
		}
		left_ = {l0, l1};
		right_ = {r0, r1};
		extra_ = to;
		trim_ = trimTo;

		const auto n = static_cast<float>(count);
		const float reading = approach(kReadMs, n, sampleRate_);
		const float whole = 0.5f * step / (settings.unit * settings.unit);
		heard_ += reading * (((heard[0] + heard[1]) * whole) - heard_);
		given_ += reading * (((given[0] + given[1]) * whole) - given_);
		const float scale = k * k * whole;
		for (size_t b = 0; b < kBands; b++) {
			const float mean = (b < 4 ? energy0[b] : energy1[b - 4]) * scale;
			level_[b] += reading * (mean - level_[b]);
		}
		decide(settings.amount, n);
	}

	/// What a band holds of its own, its neighbours' leakage taken off: without this an empty band below a bass note
	/// reads the note, seems buried, and gets its rumble brought up. Even levels in all the bands come out even
	[[nodiscard]] float own(size_t band) const {
		float leaked = 0.f;
		float share = 1.f;
		for (size_t d = 1; d <= leak_.size(); d++) {
			if (band >= d) {
				leaked += leak_[d - 1] * level_[band - d];
				share -= leak_[d - 1];
			}
			if (band + d < kBands) {
				leaked += leak_[d - 1] * level_[band + d];
				share -= leak_[d - 1];
			}
		}
		return std::max(level_[band] - leaked, 0.f) / share;
	}

	/// From the bands' levels, where each one's correction goes next
	void decide(float amount, float frames) {
		Bands level;
		float loudest = -200.f;
		for (size_t b = 0; b < kBands; b++) {
			level[b] = 3.0103f * std::log2(own(b) + 1e-12f);
			loudest = std::max(loudest, level[b]);
		}
		// The line through the bands, each weighing by the sound it holds
		Bands weight;
		float sw = 0.f;
		float sx = 0.f;
		float sy = 0.f;
		float sxx = 0.f;
		float sxy = 0.f;
		for (size_t b = 0; b < kBands; b++) {
			const float over = loudest < kSilenceDb ? 0.f : 1.f - ((loudest - level[b]) / kQuietDb);
			const float w = std::clamp(over * 2.f, 0.f, 1.f);
			const auto x = static_cast<float>(b);
			weight[b] = w;
			sw += w;
			sx += w * x;
			sy += w * level[b];
			sxx += w * x * x;
			sxy += w * x * level[b];
		}
		const float spread = (sw * sxx) - (sx * sx);
		const float slope = spread > 1e-3f ? ((sw * sxy) - (sx * sy)) / spread : 0.f;
		const float base = sw > 1e-3f ? (sy - (slope * sx)) / sw : 0.f;
		const float down = approach(kDownMs, frames, sampleRate_);
		const float up = approach(kUpMs, frames, sampleRate_);
		for (size_t b = 0; b < kBands; b++) {
			const float departure = level[b] - (base + (slope * static_cast<float>(b)));
			const float wanted = std::clamp(-departure * kShare, -kMostDb, kMostDb) * amount * weight[b];
			db_[b] += (wanted < db_[b] ? down : up) * (wanted - db_[b]);
		}
	}

	float sampleRate_ = 44100.f;
	std::array<V4, 2> a1_{};
	std::array<V4, 2> a2_{};
	std::array<V4, 2> a3_{};
	std::array<float, 3> leak_{};
	std::array<State2<V4>, 2> left_{};
	std::array<State2<V4>, 2> right_{};
	std::array<V4, 2> extra_{};
	Bands level_{};
	Bands db_{};
	float heard_ = 0.f; ///< the whole's level coming in, and once corrected: the trim makes up the difference
	float given_ = 0.f;
	float trim_ = 1.f;
	bool on_ = false;
};

} // namespace deluge::dsp::fp::warm
