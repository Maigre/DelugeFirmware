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

#include <cstddef>
#include <cstdint>
#include <span>

/// The deciding half of the free take: a loop caught from a source that knows nothing of the song's tempo. From the
/// recording and the two presses it finds where the loop really starts and ends, and how many bars it is. Nothing here
/// touches the recorder, the card or the song, so it is tested on a computer (tests/unit/free_take_tests.cpp).
///
/// It works in two passes, so a take never has to be in memory whole: a LevelMeter turns the audio into a few bytes per
/// 1.5 ms as it goes by, and everything else reads those.
namespace deluge::fork::free_take {

/// How many samples one Level stands for. Also how early an attack may be placed: 1.5 ms at 44.1 kHz.
constexpr uint32_t kHop = 64;

/// Loudness over one hop, in 1/256ths of a doubling of power (so 85 is about 1 dB). 0 is silence.
struct Level {
	uint16_t full;   ///< the whole sound
	uint16_t bright; ///< its treble: a new note at the same loudness shows here first
};

class LevelMeter {
public:
	/// @param out one Level per kHop samples of take; what doesn't fit is ignored
	/// @param num_channels 1 or 2 (interleaved)
	LevelMeter(std::span<Level> out, int32_t num_channels) : out_(out), num_channels_(num_channels) {}

	/// Takes the next stretch of the recording, of any length, in whole frames.
	void feed(std::span<int32_t const> samples);

	[[nodiscard]] std::span<Level const> levels() const { return out_.first(num_levels_); }

private:
	std::span<Level> out_;
	int32_t num_channels_;
	size_t num_levels_ = 0;
	uint32_t frames_in_hop_ = 0;
	float full_ = 0;
	float bright_ = 0;
	float previous_[2] = {0, 0};
};

/// The last moments of an input, kept while no take is running: a finger is late as often as early, and the attack it
/// meant can be over by the time the pad is down.
class PreRoll {
public:
	/// How far back a take can start: 186 ms at 44.1 kHz, a finger's error and what findAttacks() needs before it.
	static constexpr size_t kFrames = 8192;
	static constexpr size_t kChannels = 2;
	/// One spare frame, so that a reader of the right channel alone may start one sample in.
	using Storage = int32_t[(kFrames + 1) * kChannels];

	explicit PreRoll(Storage& storage) : storage_(storage) {}

	/// Takes the next stretch of the input, in whole stereo frames.
	void feed(std::span<int32_t const> samples);
	void clear() { next_ = num_frames_ = 0; }
	[[nodiscard]] bool full() const { return num_frames_ == kFrames; }
	/// What is kept, oldest first, in two stretches: the second is empty unless the storage has wrapped round.
	[[nodiscard]] std::span<int32_t> older() const;
	[[nodiscard]] std::span<int32_t> newer() const { return {storage_, full() ? next_ * kChannels : 0}; }

private:
	Storage& storage_;
	size_t next_ = 0; ///< the frame to write next: when full, also the oldest
	size_t num_frames_ = 0;
};

struct Attack {
	uint32_t position; ///< in samples from the start of the recording: a hop early at most, late only on a soft start
	float strength;    ///< 0 to 1: how sharp and how loud, next to the loudest moment of the take
};

/// Finds the attacks in a take, in order.
/// @param breathe called every so often in a long take, for whoever can't be kept waiting: the audio, on the machine
/// @return how many were written to `out`; the ones that don't fit are left out
size_t findAttacks(std::span<Level const> levels, std::span<Attack> out, void (*breathe)() = nullptr);

struct Region {
	uint32_t start;
	uint32_t end; ///< exclusive: where the next pass's first sample would be
	bool start_on_attack;
	bool end_on_attack;
};

/// Moves both presses to the nearest attack, if one is within a finger's error of the press. A press with none nearby
/// (a pad, a held voice) stays where it was. Faint attacks next to a clear one don't count.
/// @param press_start, press_end in samples from the start of the recording, start < end
Region trimToAttacks(std::span<Attack const> attacks, uint32_t press_start, uint32_t press_end, uint32_t sample_rate);

/// The song's bar, as the count needs it.
struct Bar {
	float samples;     ///< its length at the song's tempo
	int32_t beats = 4; ///< what the player counts in one bar: 4 in 4/4, 3 in 3/4, 7 in 7/8
};

/// A loop's length in quarters of a bar, as Fit has them on the Blackbox: 1, 2, then whole bars (4, 8, 12...).
using QuarterBars = int32_t;
constexpr QuarterBars kOneBar = 4;
constexpr QuarterBars kMaxLength = 256 * kOneBar;

/// The Blackbox's Auto (Bars): under a bar the nearest of 1/4, 1/2 and 1 bar, from a bar up the nearest whole number of
/// bars, ties up. A half or a quarter bar is only given where it holds whole beats.
[[nodiscard]] QuarterBars barsFromLength(uint32_t length, Bar bar);

struct Count {
	QuarterBars length;      ///< the count to use
	QuarterBars from_length; ///< what the length alone says
	/// The attacks said something else than the length, clearly enough to be believed.
	[[nodiscard]] bool overruled() const { return length != from_length; }
};

/// How many bars a trimmed loop is. The length alone is right as long as the source is near the song's tempo: two bars
/// at 90 BPM last 2.7 bars at 120, and it says 3. So the attacks are heard against each count within reach, and one
/// whose beats they fall on, where the length's own count leaves its beats empty, wins. A source more than half an
/// octave from the song's tempo is taken at double or half its own. A sparse rhythm or a shuffle can stay wrong when
/// it is far from the song's tempo: that is what the knob is for.
[[nodiscard]] Count countBars(std::span<Attack const> attacks, Region region, Bar bar, uint32_t sample_rate);

/// The next count up (`steps` > 0) or down from `length`, `steps` times: what the correcting knob turns through.
[[nodiscard]] QuarterBars stepBars(QuarterBars length, int32_t steps, int32_t beats_per_bar = 4);

/// As stepBars(), from a clip's length in ticks, which may lie between two counts: the first step then goes to the one
/// next to it.
[[nodiscard]] QuarterBars stepBarsFromTicks(uint32_t ticks, uint32_t bar, int32_t steps, int32_t beats_per_bar = 4);

/// The count as the display says it: "1/4 bar", "1 bar", "3 bars". `text` holds at least kBarsTextSize characters.
constexpr size_t kBarsTextSize = 12;
void barsText(QuarterBars length, char* text);

} // namespace deluge::fork::free_take
