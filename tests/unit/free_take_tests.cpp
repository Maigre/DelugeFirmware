#include "CppUTest/TestHarness.h"
#include "fork/free_take.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <numbers>
#include <random>
#include <vector>

using namespace deluge::fork::free_take;

namespace {

constexpr uint32_t kRate = 44100;
constexpr float kTau = 2 * std::numbers::pi_v<float>;

/// Audio made on the spot, whose attacks are therefore known to the sample.
struct Audio {
	std::vector<float> samples;
	std::mt19937 random{1};

	explicit Audio(float seconds) : samples(static_cast<size_t>(seconds * kRate)) {}

	void add(float at, float seconds, std::function<float(float)> const& wave) {
		auto const start = static_cast<size_t>(std::lround(at * kRate));
		for (size_t i = 0; i < static_cast<size_t>(seconds * kRate) && start + i < samples.size(); i++) {
			samples[start + i] += wave(static_cast<float>(i) / kRate);
		}
	}
	float noise() { return std::uniform_real_distribution<float>(-1, 1)(random); }

	void kick(float at, float gain = 0.6f) {
		add(at, 0.3f,
		    [=](float t) { return gain * std::exp(-t * 14) * std::cos(kTau * (50 * t - 3 * std::exp(-t * 40))); });
	}
	void snare(float at, float gain = 0.4f) {
		add(at, 0.2f, [=, this](float t) { return gain * std::exp(-t * 22) * noise(); });
	}
	void hat(float at, float gain = 0.12f) {
		add(at, 0.05f, [=, this](float t) { return gain * std::exp(-t * 90) * noise(); });
	}
	/// A saw through no filter, 3 ms up, held, 10 ms down.
	void synth(float at, float seconds, float hz, float gain = 0.3f) {
		add(at, seconds, [=](float t) {
			float const envelope = std::min({t / 0.003f, 1.0f, (seconds - t) / 0.010f});
			float const phase = hz * t;
			return gain * envelope * 2 * (phase - std::floor(phase + 0.5f));
		});
	}
	/// A sung syllable: harmonics with vibrato, 40 ms up, 80 ms down.
	void voice(float at, float seconds, float hz, float gain = 0.3f) {
		add(at, seconds, [=](float t) {
			float const envelope = std::min({t / 0.040f, 1.0f, (seconds - t) / 0.080f});
			float const phase = kTau * (hz * t + 0.15f * std::sin(kTau * 5.5f * t));
			return gain * envelope * (std::sin(phase) + 0.5f * std::sin(2 * phase) + 0.3f * std::sin(3 * phase));
		});
	}
	void hiss(float gain) {
		for (float& sample : samples) {
			sample += gain * noise();
		}
	}
};

std::vector<Attack> attacksIn(Audio const& audio, size_t chunk = 128) {
	std::vector<int32_t> samples;
	for (float sample : audio.samples) {
		samples.push_back(static_cast<int32_t>(std::clamp(sample, -0.99f, 0.99f) * 2147483647.0f));
	}
	std::vector<Level> levels(samples.size() / kHop);
	LevelMeter meter(levels, 1);
	for (size_t i = 0; i < samples.size(); i += chunk) {
		meter.feed(std::span(samples).subspan(i, std::min(chunk, samples.size() - i)));
	}
	std::vector<Attack> attacks(1000);
	attacks.resize(findAttacks(meter.levels(), attacks));
	return attacks;
}

uint32_t at(float seconds) {
	return static_cast<uint32_t>(std::lround(seconds * kRate));
}

Bar barAt(float bpm, int32_t beats = 4) {
	return {static_cast<float>(kRate) * 60 / bpm * static_cast<float>(beats), beats};
}

/// Attacks are placed up to a hop early, and late only by what a soft start hides.
void checkNear(float expected_seconds, uint32_t actual, float early_ms = 2.0f, float late_ms = 1.0f) {
	float const off_ms = (static_cast<float>(actual) / kRate - expected_seconds) * 1000;
	if (off_ms < -early_ms || off_ms > late_ms) {
		FAIL(StringFromFormat("%.2f ms off %.4f s", off_ms, expected_seconds).asCharString());
	}
}

enum class Source { BEAT, FOUR_ON_THE_FLOOR, SYNTH_LINE, VOICE };

/// A source already playing when the take starts and still playing after it ends, at its own tempo, by a player who is
/// up to 8 ms loose.
Audio play(Source source, float bpm, float seconds, float first_downbeat, int32_t beats_per_bar = 4) {
	Audio audio(seconds);
	float const beat = 60 / bpm;
	std::uniform_real_distribution<float> loose(-0.008f, 0.008f);
	auto const first = -static_cast<int32_t>(first_downbeat / beat);
	for (int32_t i = first; first_downbeat + i * beat < seconds; i++) {
		int32_t const in_bar = ((i % beats_per_bar) + beats_per_bar) % beats_per_bar;
		auto const when = [&](float beats) {
			float const time = first_downbeat + (i + beats) * beat;
			return in_bar == 0 && beats == 0 ? time : std::max(time + loose(audio.random), 0.0f);
		};
		switch (source) {
		case Source::BEAT:
			in_bar % 2 == 0 ? audio.kick(when(0)) : audio.snare(when(0));
			audio.hat(when(0.5f));
			break;
		case Source::FOUR_ON_THE_FLOOR:
			audio.kick(when(0));
			break;
		case Source::SYNTH_LINE: {
			constexpr float kNotes[] = {110, 164.8f, 220, 130.8f};
			audio.synth(when(0), beat * 0.4f, kNotes[in_bar % 4]);
			audio.synth(when(0.5f), beat * 0.4f, kNotes[(in_bar + 1) % 4] * 2, 0.2f);
			break;
		}
		case Source::VOICE:
			audio.voice(when(0), beat * 0.8f, in_bar % 2 == 0 ? 220 : 247);
			break;
		}
	}
	audio.hiss(0.001f);
	return audio;
}

/// Plays a source, presses `early` and `late` seconds off its downbeats, and checks everything decided.
void checkTake(Source source, float source_bpm, int32_t source_bars, float song_bpm, QuarterBars expected,
               float start_error, float end_error, int32_t beats_per_bar = 4) {
	float const length = 60 / source_bpm * static_cast<float>(source_bars * beats_per_bar);
	float const start = 1.0f;
	Audio const audio = play(source, source_bpm, start + length + 1, start, beats_per_bar);
	std::vector<Attack> const attacks = attacksIn(audio);
	Region const region = trimToAttacks(attacks, at(start + start_error), at(start + length + end_error), kRate);
	CHECK(region.start_on_attack);
	CHECK(region.end_on_attack);
	float const late_ms = source == Source::VOICE ? 8.0f : 1.0f; // a syllable has no edge to be exact about
	checkNear(start, region.start, 2.0f, late_ms);
	checkNear(start + length, region.end, 2.0f, late_ms);
	LONGS_EQUAL(expected, countBars(attacks, region, barAt(song_bpm, beats_per_bar), kRate).length);
}

} // namespace

TEST_GROUP(FreeTakeTests){};

TEST(FreeTakeTests, everyHitOfABeatIsFoundWhereItIs) {
	Audio audio(3);
	std::vector<float> const hits = {0.3f, 0.55f, 0.8f, 1.05f, 1.3f, 1.55f, 1.8f, 2.05f, 2.3f};
	for (size_t i = 0; i < hits.size(); i++) {
		i % 2 == 1 ? audio.hat(hits[i]) : i % 4 == 0 ? audio.kick(hits[i]) : audio.snare(hits[i]);
	}
	audio.hiss(0.001f);
	std::vector<Attack> const attacks = attacksIn(audio);
	LONGS_EQUAL(hits.size(), attacks.size());
	for (size_t i = 0; i < hits.size(); i++) {
		checkNear(hits[i], attacks[i].position);
	}
	CHECK(attacks[0].strength > attacks[1].strength); // a kick counts more than a hat
}

TEST(FreeTakeTests, theSizeOfTheChunksDoesNotMatter) {
	Audio const audio = play(Source::BEAT, 100, 4, 0.5f);
	std::vector<Attack> const expected = attacksIn(audio, 128);
	std::vector<Attack> const actual = attacksIn(audio, 37);
	LONGS_EQUAL(expected.size(), actual.size());
	for (size_t i = 0; i < expected.size(); i++) {
		LONGS_EQUAL(expected[i].position, actual[i].position);
	}
}

TEST(FreeTakeTests, heldSoundsHaveNoAttacksInside) {
	for (float hz : {30.0f, 41.2f, 110.0f, 440.0f}) {
		Audio audio(3);
		audio.add(0, 3, [hz](float t) { return 0.5f * std::sin(kTau * hz * t); });
		audio.hiss(0.001f);
		LONGS_EQUAL(0, attacksIn(audio).size());
	}
	Audio noise(3);
	noise.hiss(0.3f);
	LONGS_EQUAL(0, attacksIn(noise).size());
	LONGS_EQUAL(0, attacksIn(Audio(1)).size()); // silence
}

TEST(FreeTakeTests, legatoNotesAtTheSameLoudnessAreFoundByTheirEdge) {
	Audio audio(2);
	audio.synth(0.2f, 0.505f, 110);
	audio.synth(0.7f, 0.505f, 165);
	audio.synth(1.2f, 0.505f, 220);
	audio.hiss(0.0005f);
	std::vector<Attack> const attacks = attacksIn(audio);
	CHECK(!attacks.empty());
	checkNear(0.2f, attacks[0].position);
}

TEST(FreeTakeTests, pressesMoveToTheNearestAttackEitherWay) {
	std::vector<Attack> const attacks = {{10000, 1}, {54000, 1}};
	for (int32_t error : {-6000, -100, 0, 100, 6000}) {
		Region const region = trimToAttacks(attacks, 10000 + error, 54000 - error, kRate);
		LONGS_EQUAL(10000, region.start);
		LONGS_EQUAL(54000, region.end);
	}
}

TEST(FreeTakeTests, pressesWithNoAttackNearbyStay) {
	std::vector<Attack> const attacks = {{10000, 1}, {54000, 1}};
	Region const region = trimToAttacks(attacks, 20000, 44000, kRate);
	LONGS_EQUAL(20000, region.start);
	LONGS_EQUAL(44000, region.end);
	CHECK_FALSE(region.start_on_attack);
	CHECK_FALSE(region.end_on_attack);
	LONGS_EQUAL(20000, trimToAttacks({}, 20000, 44000, kRate).start);
}

TEST(FreeTakeTests, aFaintAttackNextToAClearOneIsPassedOver) {
	std::vector<Attack> const attacks = {{9000, 0.1f}, {12000, 0.9f}};
	LONGS_EQUAL(12000, trimToAttacks(attacks, 9000, 60000, kRate).start);
	// On its own it will do
	LONGS_EQUAL(9000, trimToAttacks(std::span(attacks).first(1), 9100, 60000, kRate).start);
}

TEST(FreeTakeTests, aVeryShortLoopKeepsItsTwoEnds) {
	std::vector<Attack> const attacks = {{10000, 1}, {14000, 1}};
	Region const region = trimToAttacks(attacks, 10900, 13100, kRate);
	CHECK(region.start < region.end);
	Region const between = trimToAttacks(std::span(attacks).first(1), 9000, 11000, kRate);
	CHECK(between.start < between.end);
}

// The Blackbox's own cases (blackbox-mod, notes/features/clip-window.md, Fit)
TEST(FreeTakeTests, lengthsRoundAsTheBlackboxsAutoBars) {
	Bar const bar = {4000, 4}; // so 1000 is a beat
	struct {
		uint32_t length;
		QuarterBars expected;
	} const cases[] = {{300, 1},    {1499, 1},   {1500, 2},   {2999, 2},   {3000, 4},
	                   {3740, 4},   {5900, 4},   {5999, 4},   {6000, 8},   {14015, 16},
	                   {15600, 16}, {13999, 12}, {32000, 32}, {40000, 40}, {9999999, kMaxLength}};
	for (auto const& c : cases) {
		LONGS_EQUAL(c.expected, barsFromLength(c.length, bar));
	}
}

TEST(FreeTakeTests, noHalfOrQuarterBarWhereItWouldCutABeat) {
	LONGS_EQUAL(4, barsFromLength(800, {3000, 3}));  // a beat of 3/4: no quarter, no half
	LONGS_EQUAL(8, barsFromLength(6100, {3000, 3})); // two bars of it
	LONGS_EQUAL(2, barsFromLength(800, {6000, 6}));  // 6/8 has a half, not a quarter
	LONGS_EQUAL(4, barsFromLength(1000, {7000, 7}));
}

TEST(FreeTakeTests, theKnobGoesThroughTheSameLengths) {
	LONGS_EQUAL(2, stepBars(1, 1));
	LONGS_EQUAL(4, stepBars(2, 1));
	LONGS_EQUAL(8, stepBars(4, 1));
	LONGS_EQUAL(12, stepBars(8, 1));
	LONGS_EQUAL(4, stepBars(8, -1));
	LONGS_EQUAL(1, stepBars(4, -2));
	LONGS_EQUAL(1, stepBars(1, -3));
	LONGS_EQUAL(12, stepBars(1, 4));
	LONGS_EQUAL(kMaxLength, stepBars(kMaxLength, 1));
	LONGS_EQUAL(4, stepBars(4, -1, 3));
	LONGS_EQUAL(2, stepBars(4, -1, 6));
	LONGS_EQUAL(2, stepBars(2, -1, 6));
	LONGS_EQUAL(4, stepBars(2, 1, 6));
}

TEST(FreeTakeTests, theKnobStartsFromAnyClipLength) {
	LONGS_EQUAL(12, stepBarsFromTicks(768, 384, 1));
	LONGS_EQUAL(4, stepBarsFromTicks(768, 384, -1));
	LONGS_EQUAL(8, stepBarsFromTicks(400, 384, 1)); // Between one bar and two: to the one next to it
	LONGS_EQUAL(4, stepBarsFromTicks(400, 384, -1));
	LONGS_EQUAL(2, stepBarsFromTicks(100, 384, 1));
	LONGS_EQUAL(1, stepBarsFromTicks(100, 384, -1));
	LONGS_EQUAL(4, stepBarsFromTicks(288, 384, 1)); // Three quarters of a bar
	LONGS_EQUAL(2, stepBarsFromTicks(288, 384, -1));
	LONGS_EQUAL(1, stepBarsFromTicks(5, 384, 1));
	LONGS_EQUAL(8, stepBarsFromTicks(288, 288, 1, 3)); // One bar of 3/4
	LONGS_EQUAL(kMaxLength, stepBarsFromTicks(UINT32_MAX, 384, 1));
}

TEST(FreeTakeTests, sourcesNearTheSongsTempo) {
	for (Source source : {Source::BEAT, Source::FOUR_ON_THE_FLOOR, Source::SYNTH_LINE, Source::VOICE}) {
		for (float source_bpm : {112.0f, 120.0f, 127.0f}) {
			for (int32_t bars : {1, 2, 3, 4}) {
				checkTake(source, source_bpm, bars, 120, bars * kOneBar, 0.05f, -0.06f);
				checkTake(source, source_bpm, bars, 120, bars * kOneBar, -0.07f, 0.04f);
			}
		}
	}
}

// Where the length alone is wrong: two bars at 90 last 2.7 bars at 120
TEST(FreeTakeTests, sourcesFarFromTheSongsTempo) {
	for (Source source : {Source::BEAT, Source::FOUR_ON_THE_FLOOR, Source::SYNTH_LINE, Source::VOICE}) {
		for (float source_bpm : {86.0f, 90.0f, 100.0f, 140.0f, 150.0f}) {
			for (int32_t bars : {1, 2, 4}) {
				checkTake(source, source_bpm, bars, 120, bars * kOneBar, 0.03f, -0.03f);
			}
		}
	}
}

TEST(FreeTakeTests, threeFour) {
	for (float source_bpm : {90.0f, 120.0f, 150.0f}) {
		checkTake(Source::FOUR_ON_THE_FLOOR, source_bpm, 2, 120, 2 * kOneBar, 0.03f, -0.03f, 3);
	}
}

TEST(FreeTakeTests, withoutAttacksTheLengthDecides) {
	Region const region{0, at(5.333f), false, false};
	Count const count = countBars({}, region, barAt(120), kRate);
	LONGS_EQUAL(3 * kOneBar, count.length);
	CHECK_FALSE(count.overruled());
}

// The attacks may only overrule the length when they clearly say something else: a sparse or odd rhythm at the song's
// own tempo must keep its count
TEST(FreeTakeTests, rhythmsThatLeaveBeatsOutKeepTheLengthsCount) {
	std::vector<std::vector<float>> const rhythms = {
	    {0}, {0, 2}, {1, 3}, {0, 1.5f, 3}, {0, 0.75f, 1.5f, 2.5f, 3}, {0, 1.5f, 2.5f}, {0.5f, 1.5f, 2.5f, 3.5f}};
	for (auto const& rhythm : rhythms) {
		for (int32_t bars : {1, 2, 3, 4, 8}) {
			std::vector<Attack> attacks;
			for (int32_t bar = 0; bar < bars; bar++) {
				for (float beat : rhythm) {
					attacks.push_back({at((static_cast<float>(bar * 4) + beat) * 0.5f), 1});
				}
			}
			Region const region{0, at(static_cast<float>(bars) * 2), true, true};
			LONGS_EQUAL(bars * kOneBar, countBars(attacks, region, barAt(120), kRate).length);
		}
	}
}

// The sound from before the press: always the latest, in order, wherever the storage has got to
TEST(FreeTakeTests, preRollKeepsTheLatestInOrder) {
	static PreRoll::Storage storage;
	PreRoll pre_roll{storage};
	int32_t next = 0;
	for (size_t num_frames : {100u, 3000u, 5000u, 128u, 8191u, 8192u, 1u, 9000u, 256u}) {
		std::vector<int32_t> input(num_frames * 2);
		for (int32_t& sample : input) {
			sample = next++;
		}
		pre_roll.feed(input);
		std::vector<int32_t> kept(pre_roll.older().begin(), pre_roll.older().end());
		kept.insert(kept.end(), pre_roll.newer().begin(), pre_roll.newer().end());
		size_t const expected = std::min<size_t>(next, PreRoll::kFrames * 2);
		LONGS_EQUAL(expected, kept.size());
		CHECK_EQUAL(expected == PreRoll::kFrames * 2, pre_roll.full());
		for (size_t i = 0; i < expected; i++) {
			LONGS_EQUAL(next - expected + i, kept[i]);
		}
	}
	pre_roll.clear();
	CHECK(pre_roll.older().empty() && pre_roll.newer().empty());
}

// A long take is searched in pieces, so the audio isn't kept waiting, and finds the same attacks
TEST(FreeTakeTests, aLongSearchBreathes) {
	std::vector<Level> levels(20000, Level{0, 0});
	for (size_t i = 100; i < levels.size(); i += 500) {
		levels[i] = {8000, 8000};
	}
	static int32_t breaths;
	breaths = 0;
	std::vector<Attack> without(100);
	std::vector<Attack> with(100);
	size_t const num_found = findAttacks(levels, without);
	LONGS_EQUAL(num_found, findAttacks(levels, with, [] { breaths++; }));
	CHECK(num_found >= 39 && breaths >= 35);
	for (size_t i = 0; i < num_found; i++) {
		LONGS_EQUAL(without[i].position, with[i].position);
	}
}

TEST(FreeTakeTests, barsAsText) {
	char text[kBarsTextSize];
	for (auto [length, expected] : std::vector<std::pair<QuarterBars, char const*>>{{1, "1/4 bar"},
	                                                                                {2, "1/2 bar"},
	                                                                                {kOneBar, "1 bar"},
	                                                                                {3 * kOneBar, "3 bars"},
	                                                                                {10 * kOneBar, "10 bars"},
	                                                                                {105 * kOneBar, "105 bars"},
	                                                                                {kMaxLength, "256 bars"}}) {
		barsText(length, text);
		STRCMP_EQUAL(expected, text);
	}
}
