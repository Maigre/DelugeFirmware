// The fork's warm effects (src/dsp/float/warm, fork/warm-sound.md): what each one is for, held to numbers. The
// saturation adds even harmonics and leaves the lows alone; the pedal evens a sound out; the old samplers lose what
// their rate and bits cannot hold; the balance corrects what sticks out and nothing else. All: off is untouched,
// silence stays silence, the loudness holds along the knob, and the length of a render changes nothing.
#include "CppUTest/TestHarness.h"

#include "dsp/float/warm/balance.h"
#include "dsp/float/warm/old_sampler.h"
#include "dsp/float/warm/pedal.h"
#include "dsp/float/warm/saturation.h"

#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <vector>

using namespace deluge::dsp::fp::warm;

namespace {

constexpr float kRate = 44100.f;
constexpr double kTau = 6.283185307179586;

struct Sound {
	std::vector<float> left, right;
	explicit Sound(size_t frames) : left(frames), right(frames) {}
	[[nodiscard]] size_t size() const { return left.size(); }
};

/// The same on both sides: sines at these frequencies and peaks
struct Partial {
	double hz;
	double peak;
};
Sound sines(std::initializer_list<Partial> partials, size_t frames = 44100) {
	Sound s(frames);
	for (size_t i = 0; i < frames; i++) {
		double x = 0;
		for (const Partial& p : partials) {
			x += p.peak * std::sin(kTau * p.hz * static_cast<double>(i) / kRate);
		}
		s.left[i] = s.right[i] = static_cast<float>(x);
	}
	return s;
}

/// A band-limited sawtooth peaking at about 1
Sound saw(double hz, size_t frames = 44100) {
	Sound s(frames);
	for (size_t i = 0; i < frames; i++) {
		double x = 0;
		for (int32_t k = 1; k * hz < 16000.; k++) {
			x += std::sin(kTau * hz * k * static_cast<double>(i) / kRate) / k;
		}
		s.left[i] = s.right[i] = static_cast<float>(x * 0.54);
	}
	return s;
}

/// Noise with as much in every octave (a sum of one-pole filtered noises), about -12 dB in mean level
Sound pinkNoise(size_t frames = 88200) {
	Sound s(frames);
	uint32_t seed = 0x9E3779B9u;
	double state[7] = {};
	for (size_t i = 0; i < frames; i++) {
		double x = 0;
		for (int32_t k = 0; k < 7; k++) {
			seed ^= seed << 13u;
			seed ^= seed >> 17u;
			seed ^= seed << 5u;
			const double white = static_cast<double>(static_cast<int32_t>(seed)) / 2147483648.;
			const double pole = std::min(kTau * 30. * std::pow(4., k) / kRate, 1.);
			state[k] += pole * (white - state[k]);
			x += state[k] * std::pow(2., 3 - k) * 0.35;
		}
		s.left[i] = s.right[i] = static_cast<float>(x);
	}
	return s;
}

/// Through an effect, in renders of this many frames
template <class Effect, class Settings>
Sound through(Effect& effect, const Settings& settings, Sound s, size_t render = 128) {
	for (size_t at = 0; at < s.size(); at += render) {
		effect.process(settings, &s.left[at], &s.right[at], std::min(render, s.size() - at));
	}
	return s;
}
template <class Effect>
Effect fresh() {
	Effect e;
	e.configure(kRate);
	return e;
}

/// Measured on the second half, once everything has settled
double rms(const std::vector<float>& v) {
	double e = 0;
	for (size_t i = v.size() / 2; i < v.size(); i++) {
		e += static_cast<double>(v[i]) * v[i];
	}
	return std::sqrt(e / (v.size() - v.size() / 2));
}
double db(double ratio) {
	return 20. * std::log10(ratio + 1e-12);
}
/// The peak of the sine at this frequency (a whole number of cycles in the half second read)
double at(const std::vector<float>& v, double hz) {
	const size_t from = v.size() - 22050;
	double c = 0;
	double s = 0;
	for (size_t i = from; i < v.size(); i++) {
		c += v[i] * std::cos(kTau * hz * static_cast<double>(i) / kRate);
		s += v[i] * std::sin(kTau * hz * static_cast<double>(i) / kRate);
	}
	return 2. * std::sqrt(c * c + s * s) / 22050.;
}
double mean(const std::vector<float>& v) {
	double m = 0;
	for (size_t i = v.size() - 22050; i < v.size(); i++) {
		m += v[i];
	}
	return m / 22050.;
}

void checkSame(const Sound& a, const Sound& b, double within) {
	for (size_t i = 0; i < a.size(); i++) {
		if (std::abs(a.left[i] - b.left[i]) > within || std::abs(a.right[i] - b.right[i]) > within) {
			DOUBLES_EQUAL(a.left[i], b.left[i], within);
			DOUBLES_EQUAL(a.right[i], b.right[i], within);
		}
	}
}

/// What every effect owes: silence stays silence, a silent side stays silent, and the render's length does not matter
template <class Effect, class Settings>
void checkManners(const Settings& settings) {
	auto a = fresh<Effect>();
	const Sound quiet = through(a, settings, Sound(4410));
	for (size_t i = 0; i < quiet.size(); i++) {
		DOUBLES_EQUAL(0., quiet.left[i], 1e-7); // -140 dB: under one step of the firmware's samples
	}
	auto b = fresh<Effect>();
	Sound oneSide = saw(220., 4410);
	std::fill(oneSide.right.begin(), oneSide.right.end(), 0.f);
	oneSide = through(b, settings, oneSide);
	DOUBLES_EQUAL(0., rms(oneSide.right), 1e-7);
	CHECK(rms(oneSide.left) > 0.1);
}

} // namespace

TEST_GROUP(Warm){};

TEST(Warm, offIsUntouched) {
	const Sound in = saw(110., 4410);
	auto saturation = fresh<Saturation>();
	auto pedal = fresh<Pedal>();
	auto balance = fresh<Balance>();
	checkSame(in, through(saturation, Saturation::Settings{0.f, 1.f}, in), 0.);
	checkSame(in, through(pedal, Pedal::Settings{0.f, 1.f}, in), 0.);
	checkSame(in, through(balance, Balance::Settings{0.f, 1.f}, in), 0.);
}

TEST(Warm, silenceAndSidesAreKept) {
	checkManners<Saturation>(Saturation::Settings{0.7f, 1.f});
	checkManners<Pedal>(Pedal::Settings{0.7f, 1.f});
	checkManners<Balance>(Balance::Settings{1.f, 1.f});
	checkManners<OldSampler>(OldSampler::Settings{kTwelveBitDrums, 0.f, 1.f});
	checkManners<OldSampler>(OldSampler::Settings{kEightBit, 0.5f, 1.f});
}

TEST(Warm, renderLengthChangesNothing) {
	const Sound in = saw(110., 8820);
	for (const size_t render : {size_t{32}, size_t{64}, size_t{8820}}) {
		auto s1 = fresh<Saturation>();
		auto s2 = fresh<Saturation>();
		checkSame(through(s1, Saturation::Settings{0.6f, 1.f}, in),
		          through(s2, Saturation::Settings{0.6f, 1.f}, in, render), 1e-4);
		auto p1 = fresh<Pedal>();
		auto p2 = fresh<Pedal>();
		checkSame(through(p1, Pedal::Settings{0.6f, 1.f}, in), through(p2, Pedal::Settings{0.6f, 1.f}, in, render),
		          1e-3);
		auto o1 = fresh<OldSampler>();
		auto o2 = fresh<OldSampler>();
		checkSame(through(o1, OldSampler::Settings{}, in), through(o2, OldSampler::Settings{}, in, render), 2e-3);
	}
	// An odd length too, as the firmware's renders have when the processor is busy
	auto s1 = fresh<Saturation>();
	auto s2 = fresh<Saturation>();
	checkSame(through(s1, Saturation::Settings{0.6f, 1.f}, in), through(s2, Saturation::Settings{0.6f, 1.f}, in, 37),
	          1e-4);
}

// The level everything is relative to: the firmware's samples are far from 1
TEST(Warm, theUnitScalesEverything) {
	constexpr float kUnit = 67108864.f;
	const Sound in = saw(110., 8820);
	Sound big = in;
	for (size_t i = 0; i < big.size(); i++) {
		big.left[i] *= kUnit;
		big.right[i] *= kUnit;
	}
	auto compare = [&](auto effect, auto small, auto large, double within) {
		auto other = effect;
		const Sound a = through(effect, small, in);
		Sound b = through(other, large, big);
		for (size_t i = 0; i < b.size(); i++) {
			b.left[i] /= kUnit;
			b.right[i] /= kUnit;
		}
		checkSame(a, b, within);
	};
	compare(fresh<Saturation>(), Saturation::Settings{0.8f, 1.f}, Saturation::Settings{0.8f, kUnit}, 1e-4);
	compare(fresh<Pedal>(), Pedal::Settings{0.8f, 1.f}, Pedal::Settings{0.8f, kUnit}, 1e-4);
	compare(fresh<Balance>(), Balance::Settings{1.f, 1.f}, Balance::Settings{1.f, kUnit}, 1e-3);
	compare(fresh<OldSampler>(), OldSampler::Settings{kEightBit, 0.f, 1.f}, OldSampler::Settings{kEightBit, 0.f, kUnit},
	        1e-2);
}

TEST(Warm, saturationAddsEvenHarmonics) {
	for (const float drive : {0.3f, 0.6f, 1.f}) {
		auto s = fresh<Saturation>();
		const Sound out = through(s, Saturation::Settings{drive, 1.f}, sines({{1000., 0.7}}));
		const double note = at(out.left, 1000.);
		CHECK(db(at(out.left, 2000.) / note) > -32.); // the firmware's own curve has none
		CHECK(db(at(out.left, 2000.) / note) < -8.);
		DOUBLES_EQUAL(0., mean(out.left), 2e-3); // and no standing offset is left
	}
}

TEST(Warm, saturationLeavesTheLowsAlone) {
	auto s = fresh<Saturation>();
	const Sound low = through(s, Saturation::Settings{0.5f, 1.f}, sines({{50., 0.8}}));
	auto t = fresh<Saturation>();
	const Sound middle = through(t, Saturation::Settings{0.5f, 1.f}, sines({{1000., 0.8}}));
	const double lowThird = at(low.left, 150.) / at(low.left, 50.);
	const double middleThird = at(middle.left, 3000.) / at(middle.left, 1000.);
	CHECK(db(lowThird) < db(middleThird) - 6.);
	DOUBLES_EQUAL(0., db(at(low.left, 50.) / 0.8), 1.5);
}

TEST(Warm, theKnobsChangeTheColourNotTheLoudness) {
	const Sound in = saw(110.);
	for (int32_t i = 1; i <= 10; i++) {
		const float knob = static_cast<float>(i) / 10.f;
		auto s = fresh<Saturation>();
		DOUBLES_EQUAL(0., db(rms(through(s, Saturation::Settings{knob, 1.f}, in).left) / rms(in.left)),
		              2.5); // a steady sound at the unit loses the most, at the top of the knob; music, under 1.5
		auto p = fresh<Pedal>();
		DOUBLES_EQUAL(0., db(rms(through(p, Pedal::Settings{knob, 1.f}, in).left) / rms(in.left)), 2.);
		auto b = fresh<Balance>();
		DOUBLES_EQUAL(0., db(rms(through(b, Balance::Settings{knob, 1.f}, in).left) / rms(in.left)), 0.6);
	}
}

TEST(Warm, saturationKeepsTheLowsTheirShare) {
	// A sound brought up over its own bass is brighter, not warmer
	Sound in = saw(220.);
	const Sound low = sines({{50., 0.5}});
	for (size_t i = 0; i < in.size(); i++) {
		in.left[i] = in.right[i] = in.left[i] * 0.5f + low.left[i];
	}
	const double before = at(in.left, 50.) / rms(in.left);
	for (const float drive : {0.25f, 0.5f, 0.75f, 1.f}) {
		auto s = fresh<Saturation>();
		const Sound out = through(s, Saturation::Settings{drive, 1.f}, in);
		CHECK(db(at(out.left, 50.) / rms(out.left) / before) > -1.2);
	}
}

TEST(Warm, thePedalEvensALoudAndAQuietSoundOut) {
	auto level = [](double peak, float amount) {
		auto p = fresh<Pedal>();
		return db(rms(through(p, Pedal::Settings{amount, 1.f}, sines({{330., peak}, {660., peak * 0.4}})).left));
	};
	const double apart = level(0.8, 0.02f) - level(0.2, 0.02f);
	const double apartHalf = level(0.8, 0.5f) - level(0.2, 0.5f);
	const double apartFull = level(0.8, 1.f) - level(0.2, 1.f);
	CHECK(apart > 11.);
	CHECK(apartHalf < apart - 2.);
	CHECK(apartFull < apartHalf - 1.);
	CHECK(apartFull > 2.); // it is still music, not a line
}

TEST(Warm, thePedalsCompressorIsSlowAndLeavesQuietSoundsAlone) {
	const Pedal::Settings settings{0.6f, 1.f};
	auto loud = fresh<Pedal>();
	(void)through(loud, settings, sines({{330., 1.}}, 441)); // 10 ms: a drum's attack goes through
	const float early = loud.takenDb();
	(void)through(loud, settings, sines({{330., 1.}}));
	CHECK(loud.takenDb() > 3.f);
	CHECK(early < loud.takenDb() * 0.45f);
	auto quiet = fresh<Pedal>();
	(void)through(quiet, settings, sines({{330., 0.05}}));
	DOUBLES_EQUAL(0., quiet.takenDb(), 1e-6);
}

TEST(Warm, thePedalTakesTheEdgeOff) {
	auto p = fresh<Pedal>();
	const Sound in = sines({{400., 0.4}, {12000., 0.1}, {15., 0.2}});
	const Sound out = through(p, Pedal::Settings{1.f, 1.f}, in);
	const double note = db(at(out.left, 400.) / 0.4);
	CHECK(db(at(out.left, 12000.) / 0.1) < note - 6.);
	CHECK(db(at(out.left, 14.) / at(in.left, 14.)) < note - 5.);
}

TEST(Warm, anOldSamplerLosesWhatItsRateCannotHold) {
	const Sound in = sines({{1000., 0.4}, {10000., 0.4}});
	auto s = fresh<OldSampler>();
	const Sound out = through(s, OldSampler::Settings{kTwelveBitTurnedDown, 0.f, 1.f}, in);
	DOUBLES_EQUAL(0., db(at(out.left, 1000.) / 0.4), 0.7);
	CHECK(db(at(out.left, 10000.) / 0.4) < -30.);
	CHECK(db(at(out.left, 5000.) / 0.4) < -18.); // what folds back is far under the note
	// Turned down an octave more, a 5 kHz sound goes as well
	auto t = fresh<OldSampler>();
	const Sound lower = through(t, OldSampler::Settings{kTwelveBitTurnedDown, 1.f, 1.f}, sines({{5000., 0.4}}));
	CHECK(db(rms(lower.left) / 0.283) < -20.);
}

TEST(Warm, theDrumMachineLetsItsStepsThrough) {
	// 9 kHz recorded at 26.04 kHz comes back at 17.04 kHz as well: the edge the filter on the way out would round off
	const Sound in = sines({{9000., 0.5}});
	auto drums = fresh<OldSampler>();
	auto round = fresh<OldSampler>();
	Machine filtered = kTwelveBitDrums;
	filtered.outCorner = 0.38f;
	const double open = at(through(drums, OldSampler::Settings{kTwelveBitDrums, 0.f, 1.f}, in).left, 17040.);
	const double closed = at(through(round, OldSampler::Settings{filtered, 0.f, 1.f}, in).left, 17040.);
	CHECK(db(open / 0.5) > -24.);
	CHECK(db(closed / open) < -10.);
}

TEST(Warm, fewerBitsMakeMoreNoise) {
	// The rate set out of the way, what is left beside the note is the rounding
	auto noise = [](float bits) {
		Machine m{43000.f, bits, 0.45f, 0.45f, 1.f};
		auto s = fresh<OldSampler>();
		const Sound out = through(s, OldSampler::Settings{m, 0.f, 1.f}, sines({{100., 0.5}}));
		const double note = at(out.left, 100.);
		const double all = rms(std::vector<float>(out.left.end() - 22050, out.left.end()));
		return db(std::sqrt(std::max(all * all - note * note / 2., 1e-14)) / note);
	};
	const double eight = noise(8.f);
	const double twelve = noise(12.f);
	CHECK(eight > -52. && eight < -38.);
	CHECK(twelve < eight - 15.);
}

TEST(Warm, theBalanceLeavesAnEvenSoundAlone) {
	auto b = fresh<Balance>();
	(void)through(b, Balance::Settings{1.f, 1.f}, pinkNoise());
	for (size_t band = 0; band < Balance::kBands; band++) {
		DOUBLES_EQUAL(0., b.correctionDb(band), 2.5);
	}
}

TEST(Warm, theBalanceCorrectsWhatSticksOutAndWhatIsBuried) {
	// Even noise, with a hum 14 dB over its band
	Sound s = pinkNoise();
	const double hz = Balance::bandHz(3);
	const auto peak = static_cast<float>(rms(s.left) * 2.5);
	for (size_t i = 0; i < s.size(); i++) {
		const auto x = peak * static_cast<float>(std::sin(kTau * hz * static_cast<double>(i) / kRate));
		s.left[i] += x;
		s.right[i] += x;
	}
	auto b = fresh<Balance>();
	const Sound out = through(b, Balance::Settings{1.f, 1.f}, s);
	CHECK(b.correctionDb(3) < -3.);
	CHECK(b.correctionDb(3) >= -Balance::kMostDb - 0.01f);
	for (const size_t band : {size_t{1}, size_t{5}}) {
		CHECK(b.correctionDb(band) > b.correctionDb(3) + 3.);
	}
	DOUBLES_EQUAL(0., db(rms(out.left) / rms(s.left)), 1.); // as loud as it came in
}

TEST(Warm, theBalanceDoesNotBringUpAnEmptyBand) {
	// Nothing below 220 Hz: the lowest band hears the note through its neighbour, and must not be taken for buried
	auto b = fresh<Balance>();
	(void)through(b, Balance::Settings{1.f, 1.f}, saw(220.));
	DOUBLES_EQUAL(0., b.correctionDb(0), 0.5);
}
