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

#include "fork/free_take.h"
#include <algorithm>
#include <cmath>

namespace deluge::fork::free_take {

namespace {

constexpr float kLevelsPerDoubling = 256.0f;
/// Power is counted from here up: 2^-32 of full scale, about -96 dB.
constexpr float kDoublingsAboveSilence = 32.0f;

// An attack is a level above everything in the last 17 ms. Longer than half a wave of 30 Hz, whose own swing would
// otherwise read as attacks, and short enough for sixteenths at any tempo.
constexpr size_t kLookBack = 12;
constexpr int32_t kRiseFull = 256;   // 3 dB
constexpr int32_t kRiseBright = 384; // 4.5 dB: treble is more restless
/// How many hops an attack may take to reach the level it is judged by.
constexpr size_t kRiseHops = 6;
/// Two attacks closer than this (41 ms) are one: a flam, or a slow rise crossing the threshold twice.
constexpr size_t kRefractoryHops = 28;
/// What is this far under the loudest moment is noise or a tail (36 dB).
constexpr int32_t kRange = 12 * 256;

/// About a tenth of a millisecond's work on the Deluge.
constexpr size_t kHopsPerBreath = 512;

constexpr float kFingerSeconds = 0.150f;
constexpr float kFaint = 0.25f;

/// How far off a beat an attack may be and still be on it: a player's looseness, and ours.
constexpr float kLooseSeconds = 0.030f;
/// How far from the song's tempo a source's beat is looked for, as a ratio either way: half an octave. Further out, its
/// double or its half is nearer, and lands on the song's beats just as well; so of the two only one is ever in reach.
constexpr float kMaxTempoRatio = 1.4143f;
/// What each octave away from the song's tempo costs a count.
constexpr float kCostPerOctave = 0.25f;
/// How much better than the length's own count another has to do.
constexpr float kMargin = 0.15f;
/// Over this many bars, neighbouring counts are too alike for the attacks to tell them apart.
constexpr int32_t kMaxCountedBars = 16;

uint16_t toLevel(float mean_square) {
	float const doublings = std::log2(mean_square + 1e-12f) + kDoublingsAboveSilence;
	return static_cast<uint16_t>(std::clamp(doublings, 0.0f, 48.0f) * kLevelsPerDoubling);
}

bool holdsWholeBeats(QuarterBars length, int32_t beats_per_bar) {
	return (length * beats_per_bar) % kOneBar == 0;
}

/// How well a loop cut into `num_beats` explains its attacks: do they fall on the beats or evenly between them, and are
/// the beats there? 0 to 1.
float fit(std::span<Attack const> attacks, Region region, int32_t num_beats, uint32_t sample_rate) {
	auto const length = static_cast<float>(region.end - region.start);
	auto const last_beat = static_cast<float>(num_beats);
	float const beats_per_sample = last_beat / length;
	float const loose = kLooseSeconds * static_cast<float>(sample_rate) * beats_per_sample;

	float total = 0;
	float loudest = 0;
	float explained = 0;
	float present = 0; // the sum over the beats of the strongest attack on each
	float on_this_beat = 0;
	float this_beat = -1;
	for (Attack const& attack : attacks) {
		float const at = (static_cast<float>(attack.position) - static_cast<float>(region.start)) * beats_per_sample;
		// An attack a hair before the start is on the first beat; one a hair before the end is on the next pass's
		if (at < -loose || at >= last_beat - loose) {
			continue;
		}
		total += attack.strength;
		loudest = std::max(loudest, attack.strength);
		auto const off = [at](float division) { return std::abs(at - std::round(at * division) / division); };
		if (off(1) <= loose) {
			explained += attack.strength;
			if (std::round(at) != this_beat) {
				present += on_this_beat;
				on_this_beat = 0;
				this_beat = std::round(at);
			}
			on_this_beat = std::max(on_this_beat, attack.strength);
		}
		else if (off(2) <= loose) {
			explained += attack.strength * 0.7f;
		}
		else if (off(4) <= loose) {
			explained += attack.strength * 0.4f;
		}
	}
	present += on_this_beat;
	if (total <= 0) {
		return 0;
	}
	return 0.5f * explained / total + 0.5f * present / (loudest * last_beat);
}

/// The strongest-enough attack nearest to a press, or null if none is within reach.
Attack const* nearestAttack(std::span<Attack const> attacks, uint32_t press, uint32_t reach) {
	auto const distance = [press](Attack const& attack) {
		return attack.position > press ? attack.position - press : press - attack.position;
	};
	float strongest = 0;
	for (Attack const& attack : attacks) {
		if (distance(attack) <= reach) {
			strongest = std::max(strongest, attack.strength);
		}
	}
	Attack const* nearest = nullptr;
	for (Attack const& attack : attacks) {
		if (distance(attack) <= reach && attack.strength >= strongest * kFaint
		    && (nearest == nullptr || distance(attack) < distance(*nearest))) {
			nearest = &attack;
		}
	}
	return nearest;
}

} // namespace

void LevelMeter::feed(std::span<int32_t const> samples) {
	constexpr float kFullScale = 1.0f / 2147483648.0f;
	size_t const num_frames = samples.size() / num_channels_;
	for (size_t frame = 0; frame < num_frames; frame++) {
		for (int32_t channel = 0; channel < num_channels_; channel++) {
			float const value = static_cast<float>(samples[frame * num_channels_ + channel]) * kFullScale;
			float const slope = value - previous_[channel];
			previous_[channel] = value;
			full_ += value * value;
			bright_ += slope * slope;
		}
		if (++frames_in_hop_ == kHop) {
			if (num_levels_ < out_.size()) {
				float const scale = 1.0f / static_cast<float>(kHop * num_channels_);
				out_[num_levels_++] = {toLevel(full_ * scale), toLevel(bright_ * scale)};
			}
			frames_in_hop_ = 0;
			full_ = 0;
			bright_ = 0;
		}
	}
}

void PreRoll::feed(std::span<int32_t const> samples) {
	size_t num_frames = samples.size() / kChannels;
	if (num_frames > kFrames) {
		samples = samples.subspan((num_frames - kFrames) * kChannels);
		num_frames = kFrames;
	}
	size_t const until_wrap = std::min(num_frames, kFrames - next_);
	std::copy_n(samples.data(), until_wrap * kChannels, &storage_[next_ * kChannels]);
	std::copy_n(samples.data() + until_wrap * kChannels, (num_frames - until_wrap) * kChannels, storage_);
	next_ = (next_ + num_frames) % kFrames;
	num_frames_ = std::min(num_frames_ + num_frames, kFrames);
}

std::span<int32_t> PreRoll::older() const {
	return full() ? std::span{&storage_[next_ * kChannels], (kFrames - next_) * kChannels}
	              : std::span{storage_, num_frames_ * kChannels};
}

size_t findAttacks(std::span<Level const> levels, std::span<Attack> out, void (*breathe)()) {
	Level loudest{0, 0};
	for (Level const& level : levels) {
		loudest.full = std::max(loudest.full, level.full);
		loudest.bright = std::max(loudest.bright, level.bright);
	}
	int32_t const floor_full = std::max<int32_t>(loudest.full - kRange, 1);
	int32_t const floor_bright = std::max<int32_t>(loudest.bright - kRange, 1);

	size_t num_found = 0;
	size_t i =
	    kLookBack; // what was sounding before the recording started isn't known, so its first moment tells nothing
	size_t next_breath = kHopsPerBreath;
	while (i < levels.size() && num_found < out.size()) {
		if (breathe != nullptr && i >= next_breath) {
			breathe();
			next_breath = i + kHopsPerBreath;
		}
		int32_t before_full = floor_full;
		int32_t before_bright = floor_bright;
		for (size_t j = i - kLookBack; j < i; j++) {
			before_full = std::max<int32_t>(before_full, levels[j].full);
			before_bright = std::max<int32_t>(before_bright, levels[j].bright);
		}
		if (levels[i].full < before_full + kRiseFull && levels[i].bright < before_bright + kRiseBright) {
			i++;
			continue;
		}
		int32_t peak_full = 0;
		int32_t peak_bright = 0;
		for (size_t j = i; j < std::min(i + kRiseHops, levels.size()); j++) {
			peak_full = std::max<int32_t>(peak_full, levels[j].full);
			peak_bright = std::max<int32_t>(peak_bright, levels[j].bright);
		}
		// Sharpness: full marks from 12 dB up. Loudness: from nothing at the floor to full marks at the loudest.
		float const rise = static_cast<float>(std::max(peak_full - before_full, peak_bright - before_bright));
		float const sharp = std::min(rise / (4 * kLevelsPerDoubling), 1.0f);
		float const loud = std::max(static_cast<float>(peak_full - floor_full), 0.0f) / static_cast<float>(kRange);
		out[num_found++] = {static_cast<uint32_t>(i * kHop), sharp * std::min(loud, 1.0f)};
		i += kRefractoryHops;
	}
	return num_found;
}

Region trimToAttacks(std::span<Attack const> attacks, uint32_t press_start, uint32_t press_end, uint32_t sample_rate) {
	Region region{press_start, press_end, false, false};
	// A finger's error, but never so much of a short loop that both presses could land on the same attack
	uint32_t const reach = std::min(static_cast<uint32_t>(kFingerSeconds * static_cast<float>(sample_rate)),
	                                (press_end - press_start) / 4);
	if (Attack const* attack = nearestAttack(attacks, press_start, reach)) {
		region.start = attack->position;
		region.start_on_attack = true;
	}
	if (Attack const* attack = nearestAttack(attacks, press_end, reach)) {
		region.end = attack->position;
		region.end_on_attack = true;
	}
	return region;
}

QuarterBars barsFromLength(uint32_t length, Bar bar) {
	float const bars = static_cast<float>(length) / bar.samples;
	if (bars < 0.375f && holdsWholeBeats(1, bar.beats)) {
		return 1;
	}
	if (bars < 0.75f && holdsWholeBeats(2, bar.beats)) {
		return 2;
	}
	float const whole = std::clamp(std::floor(bars + 0.5f), 1.0f, static_cast<float>(kMaxLength / kOneBar));
	return static_cast<QuarterBars>(whole) * kOneBar;
}

Count countBars(std::span<Attack const> attacks, Region region, Bar bar, uint32_t sample_rate) {
	QuarterBars const from_length = barsFromLength(region.end - region.start, bar);
	Count count{from_length, from_length};
	float const bars = static_cast<float>(region.end - region.start) / bar.samples;
	if (from_length < kOneBar || bars * kMaxTempoRatio > kMaxCountedBars) {
		return count;
	}
	auto const score = [&](int32_t whole_bars) {
		float const octaves = std::abs(std::log2(static_cast<float>(whole_bars) / bars));
		return fit(attacks, region, whole_bars * bar.beats, sample_rate) - kCostPerOctave * octaves;
	};
	float best = score(from_length / kOneBar) + kMargin;
	auto const fewest = std::max<int32_t>(static_cast<int32_t>(std::ceil(bars / kMaxTempoRatio)), 1);
	auto const most = static_cast<int32_t>(bars * kMaxTempoRatio);
	for (int32_t whole_bars = fewest; whole_bars <= most; whole_bars++) {
		if (whole_bars * kOneBar == from_length) {
			continue;
		}
		if (float const s = score(whole_bars); s > best) {
			best = s;
			count.length = whole_bars * kOneBar;
		}
	}
	return count;
}

QuarterBars stepBars(QuarterBars length, int32_t steps, int32_t beats_per_bar) {
	for (; steps > 0 && length < kMaxLength; steps--) {
		do {
			length += length < 2 ? 1 : length < kOneBar ? kOneBar - length : kOneBar;
		} while (!holdsWholeBeats(length, beats_per_bar));
	}
	for (; steps < 0; steps++) {
		QuarterBars shorter = length > kOneBar ? length - kOneBar : length / 2;
		while (shorter > 0 && !holdsWholeBeats(shorter, beats_per_bar)) {
			shorter /= 2;
		}
		if (shorter == 0) {
			break;
		}
		length = shorter;
	}
	return length;
}

QuarterBars stepBarsFromTicks(uint32_t ticks, uint32_t bar, int32_t steps, int32_t beats_per_bar) {
	uint64_t const quarters = static_cast<uint64_t>(ticks) * kOneBar;
	uint32_t const unit = ticks < bar ? 1 : kOneBar;
	uint64_t const step = static_cast<uint64_t>(bar) * unit;
	uint64_t const units = steps > 0 ? quarters / step : (quarters + step - 1) / step;
	auto count = static_cast<QuarterBars>(std::min<uint64_t>(units * unit, kMaxLength));
	if (count == 3 && steps < 0) {
		count = kOneBar; // Three quarters of a bar isn't a count: the next one down is a half
	}
	return stepBars(count, steps, beats_per_bar);
}

void barsText(QuarterBars length, char* text) {
	if (length < kOneBar) {
		std::copy_n(length == 1 ? "1/4 bar" : "1/2 bar", 8, text);
		return;
	}
	int32_t const bars = std::min(length, kMaxLength) / kOneBar;
	for (int32_t unit = 100; unit > 0; unit /= 10) {
		if (bars >= unit) {
			*text++ = static_cast<char>('0' + bars / unit % 10);
		}
	}
	std::copy_n(bars == 1 ? " bar" : " bars", bars == 1 ? 5 : 6, text);
}

} // namespace deluge::fork::free_take
