/// Renders the fork's warm effects (src/dsp/float/warm) to sound files, before and after, at equal loudness, beside the
/// firmware's own effects run from their real code. For listening, and choosing, before any of it goes on a Deluge.
///
/// Deliberately not a spec: it asserts nothing, and its filename avoids the `*_spec.cpp` glob so ctest never picks it
/// up.
///
/// Usage: WarmRender <folder> [song.wav ...]
///
/// Without a song it makes four sounds of its own (drums, a bass, chords, a full mix), each four bars that loop. A WAV
/// (44.1 kHz, 16 or 24 bit PCM, stereo) is taken as a full mix. Each sound goes through each effect twice and the
/// second time is kept, so the files loop too. Loudness is ITU-R BS.1770's: every file of a sound is brought to the
/// loudness of the quietest of them once their peaks are held under -1 dB, so louder never passes for warmer. index.tsv
/// lists them.

#include "dsp/compressor/rms_feedback.h"
#include "dsp/float/warm/balance.h"
#include "dsp/float/warm/old_sampler.h"
#include "dsp/float/warm/pedal.h"
#include "dsp/float/warm/saturation.h"
#include "dsp/smooth_distortion.h"
#include "util/fixedpoint.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

namespace {

namespace warm = deluge::dsp::fp::warm;
namespace smooth = deluge::dsp::smooth;

constexpr double kRate = 44100.;
constexpr double kTau = 6.283185307179586;
constexpr size_t kRender = 128;
constexpr float kClipUnit = 33554432.f; // ModControllableAudio's: what a clip's or the song's normal sound peaks at

struct Pcm {
	std::vector<float> left, right;
	explicit Pcm(size_t frames = 0) : left(frames), right(frames) {}
	[[nodiscard]] size_t size() const { return left.size(); }
};

// The four sounds ---------------------------------------------------------------------------------------------------

constexpr size_t kStep = 6615;                         // a sixteenth at 100 bpm
constexpr size_t kLoop = kStep * 16 * 4;               // four bars
constexpr double kRoots[4] = {55., 43.65, 65.41, 49.}; // A F C G

struct Noise {
	uint32_t seed = 0x9E3779B9u;
	double operator()() {
		seed ^= seed << 13u;
		seed ^= seed >> 17u;
		seed ^= seed << 5u;
		return static_cast<double>(static_cast<int32_t>(seed)) / 2147483648.;
	}
};

/// A two-pole filter for the sounds, swept a sample at a time
struct Sweep {
	double ic1 = 0, ic2 = 0;
	double low = 0, band = 0, high = 0;
	void tick(double x, double hz, double q) {
		const double g = std::tan(kTau / 2. * std::min(hz / kRate, 0.45));
		const double k = 1. / q;
		const double a1 = 1. / (1. + g * (g + k));
		const double v3 = x - ic2;
		band = a1 * ic1 + g * a1 * v3;
		low = ic2 + g * band;
		ic1 = 2. * band - ic1;
		ic2 = 2. * low - ic2;
		high = x - k * band - low;
	}
};

/// A sawtooth without the aliasing a plain one has
struct Saw {
	double phase = 0;
	double operator()(double hz) {
		const double dt = hz / kRate;
		phase += dt;
		if (phase >= 1.) {
			phase -= 1.;
		}
		double y = 2. * phase - 1.;
		if (phase < dt) {
			const double t = phase / dt;
			y -= t + t - t * t - 1.;
		}
		else if (phase > 1. - dt) {
			const double t = (phase - 1.) / dt;
			y -= t * t + t + t + 1.;
		}
		return y;
	}
};

/// Adds a note at a step, its tail going round into the loop's start
void add(Pcm& s, double step, double length, double pan, const std::function<double(double)>& at) {
	const auto from = static_cast<size_t>(step * kStep);
	const double l = std::cos((pan + 1.) * kTau / 8.) * 1.414;
	const double r = std::sin((pan + 1.) * kTau / 8.) * 1.414;
	for (size_t i = 0; i < static_cast<size_t>(length * kRate); i++) {
		const auto x = at(static_cast<double>(i) / kRate);
		s.left[(from + i) % kLoop] += static_cast<float>(x * l);
		s.right[(from + i) % kLoop] += static_cast<float>(x * r);
	}
}

/// A small room: four combs and two all-passes a side, run twice round the loop
Pcm room(const Pcm& in, double seconds) {
	Pcm out(in.size());
	auto side = [&](const std::vector<float>& x, std::vector<float>& y, size_t wider) {
		constexpr size_t kCombs[4] = {1557, 1617, 1491, 1422};
		std::vector<std::vector<double>> combs;
		for (const size_t c : kCombs) {
			combs.emplace_back(c + wider);
		}
		std::vector<double> dull(4);
		std::vector<std::vector<double>> passes{std::vector<double>(556 + wider), std::vector<double>(225 + wider)};
		for (size_t n = 0; n < 2 * x.size(); n++) {
			const size_t i = n % x.size();
			double sum = 0;
			for (size_t c = 0; c < 4; c++) {
				double& cell = combs[c][n % combs[c].size()];
				sum += cell;
				dull[c] += 0.45 * (cell - dull[c]);
				const double back = std::pow(10., -3. * static_cast<double>(combs[c].size()) / kRate / seconds);
				cell = x[i] + dull[c] * back;
			}
			for (auto& pass : passes) {
				double& cell = pass[n % pass.size()];
				const double held = cell;
				cell = sum + held * 0.5;
				sum = held - cell * 0.5;
			}
			y[i] = static_cast<float>(sum * 0.25);
		}
	};
	side(in.left, out.left, 0);
	side(in.right, out.right, 23);
	return out;
}

void mix(Pcm& into, const Pcm& from, double gain) {
	for (size_t i = 0; i < into.size(); i++) {
		into.left[i] += static_cast<float>(from.left[i] * gain);
		into.right[i] += static_cast<float>(from.right[i] * gain);
	}
}

/// Brings the peak to 1, the unit
Pcm& toUnit(Pcm& s) {
	float peak = 1e-9f;
	for (size_t i = 0; i < s.size(); i++) {
		peak = std::max({peak, std::abs(s.left[i]), std::abs(s.right[i])});
	}
	for (size_t i = 0; i < s.size(); i++) {
		s.left[i] /= peak;
		s.right[i] /= peak;
	}
	return s;
}

Pcm drums() {
	Pcm s(kLoop);
	Noise noise;
	auto swing = [](int32_t step) { return step + ((step % 2) != 0 ? 0.12 : 0.); };
	auto kick = [&](double step, double level) {
		double phase = 0;
		add(s, step, 0.6, 0., [&, phase](double t) mutable {
			phase += (47. + 130. * std::exp(-t / 0.022) + 25. * std::exp(-t / 0.1)) / kRate;
			const double click = t < 0.004 ? noise() * 0.25 * (1. - t / 0.004) : 0.;
			return level * (std::sin(kTau * phase) * std::exp(-t / 0.2) + click);
		});
	};
	auto snare = [&](double step, double level) {
		Sweep body;
		add(s, step, 0.4, 0.05, [&, body](double t) mutable {
			body.tick(noise(), 3200., 0.6);
			const double skin =
			    std::sin(kTau * 187. * t) * std::exp(-t / 0.07) + 0.5 * std::sin(kTau * 331. * t) * std::exp(-t / 0.04);
			return level * (0.6 * skin + 1.1 * body.band * std::exp(-t / 0.1) + 0.25 * body.high * std::exp(-t / 0.05));
		});
	};
	auto hat = [&](double step, double level, double decay, double pan) {
		Sweep edge;
		add(s, step, decay * 6., pan, [&, edge](double t) mutable {
			edge.tick(noise(), 7800., 0.9);
			return level * edge.high * std::exp(-t / decay) * std::min(t / 0.0006, 1.);
		});
	};
	for (int32_t bar = 0; bar < 4; bar++) {
		const int32_t b = bar * 16;
		kick(b, 1.);
		kick(b + swing(7), 0.65);
		kick(b + 10, 0.9);
		if (bar == 3) {
			kick(b + swing(13), 0.7);
		}
		snare(b + 4, 0.8);
		snare(b + 12, 0.85);
		snare(b + swing(bar % 2 == 1 ? 15 : 9), 0.16);
		for (int32_t step = 0; step < 16; step++) {
			const double accent = step % 4 == 2 ? 0.34 : (step % 2 == 0 ? 0.24 : 0.12);
			if (step == 14) {
				hat(b + step, 0.3, 0.11, 0.25);
			}
			else {
				hat(b + swing(step), accent, 0.022, 0.25);
			}
		}
	}
	const Pcm dry = s;
	mix(s, room(dry, 0.5), 0.3);
	return toUnit(s);
}

Pcm bass() {
	Pcm s(kLoop);
	constexpr int32_t kSteps[7] = {0, 3, 6, 8, 10, 11, 14};
	constexpr double kRatio[7] = {1., 1., 2., 1., 1.5, 1., 1.782};
	for (int32_t bar = 0; bar < 4; bar++) {
		for (int32_t n = 0; n < 7; n++) {
			const double hz = kRoots[bar] * kRatio[n];
			const double length = n == 3 ? 0.27 : 0.2;
			Saw saw;
			double sub = 0;
			Sweep first;
			Sweep second;
			add(s, bar * 16 + kSteps[n], length + 0.06, 0., [=](double t) mutable {
				sub += hz / kRate;
				const double corner = 160. + 1500. * std::exp(-t / 0.07) * (n % 3 == 2 ? 1.4 : 1.);
				first.tick(saw(hz) * 0.7 + 0.5 * std::sin(kTau * sub), corner, 0.7);
				second.tick(first.low, corner, 1.6);
				return second.low * std::min(t / 0.003, 1.) * (t < length ? 1. : std::exp(-(t - length) / 0.015));
			});
		}
	}
	return toUnit(s);
}

Pcm chords() {
	Pcm s(kLoop);
	constexpr double kNotes[4][4] = {{220., 261.63, 329.63, 493.88},
	                                 {174.61, 261.63, 329.63, 440.},
	                                 {196., 261.63, 329.63, 392.},
	                                 {196., 246.94, 293.66, 440.}};
	for (int32_t bar = 0; bar < 4; bar++) {
		for (int32_t n = 0; n < 4; n++) {
			for (int32_t voice = 0; voice < 3; voice++) {
				const double hz = kNotes[bar][n] * (1. + 0.0035 * (voice - 1));
				Saw saw;
				saw.phase = std::fmod(0.37 * n + 0.29 * voice, 1.);
				Sweep first;
				Sweep second;
				add(s, bar * 16, 2.7, 0.7 * (voice - 1), [=](double t) mutable {
					const double corner = 500. + 2600. * std::exp(-t / 0.5);
					first.tick(saw(hz), corner, 0.7);
					second.tick(first.low, corner, 0.9);
					const double level = std::min(t / 0.01, 1.) * (0.55 + 0.45 * std::exp(-t / 0.4));
					return second.low * level * (t < 2.2 ? 1. : std::exp(-(t - 2.2) / 0.12));
				});
			}
		}
	}
	const Pcm dry = s;
	mix(s, room(dry, 1.6), 0.35);
	return toUnit(s);
}

Pcm melody() {
	Pcm s(kLoop);
	constexpr int32_t kSteps[9] = {2, 5, 8, 18, 21, 27, 34, 40, 53};
	constexpr double kHz[9] = {659.26, 783.99, 880., 698.46, 659.26, 523.25, 783.99, 659.26, 587.33};
	for (int32_t n = 0; n < 9; n++) {
		for (int32_t echo = 0; echo < 4; echo++) {
			const double level = std::pow(0.45, echo);
			Saw saw;
			Sweep filter;
			add(s, kSteps[n] + 3 * echo, 0.5, echo == 0 ? 0. : (echo % 2 == 1 ? 0.8 : -0.8), [=](double t) mutable {
				filter.tick(saw(kHz[n]) + 0.4 * std::sin(kTau * 2. * kHz[n] * t), 1200. + 5000. * std::exp(-t / 0.05),
				            1.4);
				return level * filter.low * std::min(t / 0.002, 1.) * std::exp(-t / 0.13);
			});
		}
	}
	return toUnit(s);
}

Pcm fullMix() {
	Pcm s(kLoop);
	mix(s, drums(), 0.85);
	mix(s, bass(), 0.5);
	mix(s, chords(), 0.38);
	mix(s, melody(), 0.24);
	return toUnit(s);
}

// Loudness -----------------------------------------------------------------------------------------------------------

/// Integrated loudness, LUFS: ITU-R BS.1770-4's weighting, 400 ms blocks and two gates
double loudness(const Pcm& s) {
	struct Biquad {
		double b0, b1, b2, a1, a2, z1 = 0, z2 = 0;
		double operator()(double x) {
			const double y = b0 * x + z1;
			z1 = b1 * x - a1 * y + z2;
			z2 = b2 * x - a2 * y;
			return y;
		}
	};
	auto shelf = [] {
		const double k = std::tan(kTau / 2. * 1681.974450955533 / kRate);
		const double q = 0.7071752369554196;
		const double vh = std::pow(10., 3.999843853973347 / 20.);
		const double vb = std::pow(vh, 0.4996667741545416);
		const double a0 = 1. + k / q + k * k;
		return Biquad{(vh + vb * k / q + k * k) / a0, 2. * (k * k - vh) / a0, (vh - vb * k / q + k * k) / a0,
		              2. * (k * k - 1.) / a0, (1. - k / q + k * k) / a0};
	};
	auto lowCut = [] {
		const double k = std::tan(kTau / 2. * 38.13547087602444 / kRate);
		const double q = 0.5003270373238773;
		const double a0 = 1. + k / q + k * k;
		return Biquad{1., -2., 1., 2. * (k * k - 1.) / a0, (1. - k / q + k * k) / a0};
	};
	std::vector<double> power(s.size());
	for (const auto* side : {&s.left, &s.right}) {
		Biquad a = shelf();
		Biquad b = lowCut();
		for (size_t i = 0; i < s.size(); i++) {
			const double y = b(a((*side)[i]));
			power[i] += y * y;
		}
	}
	std::vector<double> blocks;
	const size_t length = 17640;
	for (size_t from = 0; from + length <= power.size(); from += length / 4) {
		double sum = 0;
		for (size_t i = from; i < from + length; i++) {
			sum += power[i];
		}
		blocks.push_back(sum / static_cast<double>(length));
	}
	auto over = [&](double lufs) {
		double sum = 0;
		size_t n = 0;
		for (const double b : blocks) {
			if (-0.691 + 10. * std::log10(b + 1e-20) > lufs) {
				sum += b;
				n++;
			}
		}
		return -0.691 + 10. * std::log10(sum / static_cast<double>(std::max<size_t>(n, 1)) + 1e-20);
	};
	return over(over(-70.) - 10.);
}

double peakDb(const Pcm& s) {
	double peak = 1e-9;
	for (size_t i = 0; i < s.size(); i++) {
		peak = std::max({peak, std::abs(static_cast<double>(s.left[i])), std::abs(static_cast<double>(s.right[i]))});
	}
	return 20. * std::log10(peak);
}

// The effects --------------------------------------------------------------------------------------------------------

using Render = std::function<void(float* left, float* right, size_t frames)>;

template <class Effect, class Settings>
Render ours(Settings settings) {
	Effect effect;
	effect.configure(static_cast<float>(kRate));
	return [=](float* l, float* r, size_t n) mutable { effect.process(settings, l, r, n); };
}

/// The firmware's own, in the order a clip runs them, at a clip's levels. Knobs from 0 to 1, 0 being off, but the EQ's:
/// -1 to 1, 0 being flat
struct Own {
	float saturation = 0.f;
	float bitcrush = 0.f;
	float decimation = 0.f;
	float bass = 0.f;
	float treble = 0.f;
	float compressor = 0.f;
};

Render theirs(Own own) {
	auto compressor = std::make_shared<RMSFeedbackCompressor>();
	compressor->setThreshold(static_cast<int32_t>(own.compressor * 2147483520.f));
	smooth::saturation::Ramp ramp;
	smooth::decimation::State hold{0xFFFFFFFFu, 0, 0};
	struct {
		int32_t withoutTreble[2]{};
		int32_t bassOnly[2]{};
	} eq;
	return [=](float* l, float* r, size_t n) mutable {
		alignas(16) std::array<StereoSample, kRender> buffer;
		for (size_t i = 0; i < n; i++) {
			buffer[i].l = static_cast<int32_t>(l[i] * kClipUnit);
			buffer[i].r = static_cast<int32_t>(r[i] * kClipUnit);
		}
		auto* samples = reinterpret_cast<int32_t*>(buffer.data());
		auto param = [](float knob) {
			return static_cast<int32_t>(static_cast<int64_t>(static_cast<double>(knob) * 4294967295.) - 2147483648LL);
		};
		if (own.saturation > 0.f && ramp.update(param(own.saturation), kClipUnit)) {
			smooth::saturation::process<false>(samples, n, 2, ramp.from(), ramp.to());
		}
		if (own.bitcrush > 0.f) {
			smooth::bitcrush::process(samples, n * 2, smooth::bitcrush::settings(own.bitcrush, kClipUnit));
		}
		if (own.decimation > 0.f) {
			smooth::decimation::process(samples, n, smooth::decimation::increment(own.decimation), hold);
		}
		if (own.bass != 0.f || own.treble != 0.f) {
			// ModControllableAudio::doEQ() and its caller, whose class cannot be built here
			const auto bass = static_cast<int32_t>(own.bass * 2147483520.f);
			const auto treble = static_cast<int32_t>(own.treble * 2147483520.f);
			int32_t positive = (bass >> 1) + 1073741824;
			const int32_t bassAmount = (multiply_32x32_rshift32_rounded(positive, positive) << 1) - 536870912;
			positive = (treble >> 1) + 1073741824;
			const int32_t trebleAmount = multiply_32x32_rshift32_rounded(positive, positive) << 1;
			constexpr int32_t bassFreq = 120000000; // both where their knobs are in the middle
			constexpr int32_t trebleFreq = 700000000;
			for (size_t i = 0; i < n * 2; i++) {
				int32_t& x = samples[i];
				int32_t& without = eq.withoutTreble[i % 2];
				int32_t& low = eq.bassOnly[i % 2];
				without += multiply_32x32_rshift32(x - without, trebleFreq) << 1;
				const int32_t trebleOnly = x - without;
				x = without;
				low += multiply_32x32_rshift32(x - low, bassFreq);
				x += multiply_32x32_rshift32(trebleOnly, trebleAmount) << 3;
				x += multiply_32x32_rshift32(low, bassAmount) << 3;
			}
		}
		if (own.compressor > 0.f) {
			compressor->renderVolNeutral({buffer.data(), n}, 134217728);
		}
		for (size_t i = 0; i < n; i++) {
			l[i] = static_cast<float>(buffer[i].l) / kClipUnit;
			r[i] = static_cast<float>(buffer[i].r) / kClipUnit;
		}
	};
}

Render inARow(std::vector<Render> effects) {
	return [=](float* l, float* r, size_t n) mutable {
		for (auto& effect : effects) {
			effect(l, r, n);
		}
	};
}

struct Variant {
	const char* file;
	const char* group;
	const char* what;
	std::function<Render()> make;
};

std::vector<Variant> variants() {
	using warm::Balance;
	using warm::OldSampler;
	using warm::Pedal;
	using warm::Saturation;
	return {
	    {"00-before", "before", "The sound as it is", [] { return Render([](float*, float*, size_t) {}); }},
	    {"10-warm-deluge-today", "warmth",
	     "The Deluge's own effects set warm: saturation 40 %, compressor 50 %, bass up, treble down",
	     [] { return theirs({.saturation = 0.4f, .bass = 0.12f, .treble = -0.3f, .compressor = 0.5f}); }},
	    {"11-warm-pedal-half", "warmth", "The pedal way, knob at half",
	     [] { return ours<Pedal>(Pedal::Settings{0.5f, 1.f}); }},
	    {"12-warm-pedal-full", "warmth", "The pedal way, knob at 90 %",
	     [] { return ours<Pedal>(Pedal::Settings{0.9f, 1.f}); }},
	    {"13-warm-balance-half", "warmth", "The balance way, knob at half",
	     [] { return ours<Balance>(Balance::Settings{0.5f, 1.f}); }},
	    {"14-warm-balance-full", "warmth", "The balance way, knob at full",
	     [] { return ours<Balance>(Balance::Settings{1.f, 1.f}); }},
	    {"15-warm-both", "warmth", "Balance then pedal, both at half",
	     [] { return inARow({ours<Balance>(Balance::Settings{0.5f, 1.f}), ours<Pedal>(Pedal::Settings{0.5f, 1.f})}); }},
	    {"20-saturation-deluge-today", "saturation", "The Deluge's own saturation, knob at half",
	     [] { return theirs({.saturation = 0.5f}); }},
	    {"21-saturation-warmer", "saturation", "The warmer curve, knob at half",
	     [] { return ours<Saturation>(Saturation::Settings{0.5f, 1.f}); }},
	    {"22-saturation-deluge-today-hard", "saturation", "The Deluge's own saturation, knob at 90 %",
	     [] { return theirs({.saturation = 0.9f}); }},
	    {"23-saturation-warmer-hard", "saturation", "The warmer curve, knob at 90 %",
	     [] { return ours<Saturation>(Saturation::Settings{0.9f, 1.f}); }},
	    {"30-sampler-deluge-today", "sampler",
	     "The Deluge's own bitcrush and decimation, set like an old sampler (26 kHz)",
	     [] { return theirs({.bitcrush = 0.15f, .decimation = 0.095f}); }},
	    {"31-sampler-12bit-drums", "sampler", "26 kHz, 12 bits, hardly a filter out",
	     [] { return ours<OldSampler>(OldSampler::Settings{warm::kTwelveBitDrums, 0.f, 1.f}); }},
	    {"32-sampler-12bit-turned-down", "sampler", "12 bits, the rate turned down to 15 kHz, steep filters",
	     [] { return ours<OldSampler>(OldSampler::Settings{warm::kTwelveBitTurnedDown, 0.f, 1.f}); }},
	    {"33-sampler-8bit", "sampler", "22 kHz, 8 bits",
	     [] { return ours<OldSampler>(OldSampler::Settings{warm::kEightBit, 0.f, 1.f}); }},
	};
}

// Files --------------------------------------------------------------------------------------------------------------

void put(std::string& to, uint32_t value, int32_t bytes) {
	for (int32_t b = 0; b < bytes; b++) {
		to.push_back(static_cast<char>((value >> (8 * b)) & 0xFF));
	}
}

bool writeWav(const std::string& path, const Pcm& s, double gain) {
	std::string bytes = "RIFF";
	const auto data = static_cast<uint32_t>(s.size() * 6);
	put(bytes, 36 + data, 4);
	bytes += "WAVEfmt ";
	put(bytes, 16, 4);
	put(bytes, 1, 2);
	put(bytes, 2, 2);
	put(bytes, 44100, 4);
	put(bytes, 44100 * 6, 4);
	put(bytes, 6, 2);
	put(bytes, 24, 2);
	bytes += "data";
	put(bytes, data, 4);
	for (size_t i = 0; i < s.size(); i++) {
		for (const float x : {s.left[i], s.right[i]}) {
			put(bytes, static_cast<uint32_t>(std::lround(std::clamp(x * gain, -1., 1.) * 8388607.)), 3);
		}
	}
	std::ofstream file(path, std::ios::binary);
	file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
	return static_cast<bool>(file);
}

bool readWav(const std::string& path, Pcm& s) {
	std::ifstream file(path, std::ios::binary);
	const std::string b{std::istreambuf_iterator<char>(file), {}};
	auto number = [&](size_t at, size_t bytes) {
		uint32_t x = 0;
		for (size_t i = 0; i < bytes; i++) {
			x |= static_cast<uint32_t>(static_cast<uint8_t>(b[at + i])) << (8 * i);
		}
		return x;
	};
	if (b.size() < 44 || b.compare(0, 4, "RIFF") != 0 || b.compare(8, 4, "WAVE") != 0) {
		return false;
	}
	uint32_t bits = 0;
	for (size_t at = 12; at + 8 <= b.size();) {
		const size_t length = std::min<size_t>(number(at + 4, 4), b.size() - at - 8);
		if (b.compare(at, 4, "fmt ") == 0 && length >= 16) {
			if (number(at + 10, 2) != 2 || number(at + 12, 4) != 44100) {
				return false;
			}
			bits = number(at + 22, 2);
		}
		else if (b.compare(at, 4, "data") == 0 && (bits == 16 || bits == 24)) {
			const size_t width = bits / 8;
			s = Pcm(length / (2 * width));
			for (size_t i = 0; i < s.size(); i++) {
				for (size_t side = 0; side < 2; side++) {
					const uint32_t raw = number(at + 8 + (i * 2 + side) * width, width) << (32 - bits);
					(side == 0 ? s.left : s.right)[i] = static_cast<float>(static_cast<int32_t>(raw) / 2147483648.);
				}
			}
			return true;
		}
		at += 8 + length + (length & 1);
	}
	return false;
}

} // namespace

int main(int argc, char** argv) {
	if (argc < 2) {
		std::fprintf(stderr, "usage: %s <folder> [song.wav ...]\n", argv[0]);
		return 2;
	}
	std::vector<std::pair<std::string, Pcm>> sounds;
	if (argc == 2) {
		sounds = {{"drums", drums()}, {"bass", bass()}, {"chords", chords()}, {"mix", fullMix()}};
	}
	for (int32_t a = 2; a < argc; a++) {
		std::string name = argv[a];
		Pcm song;
		if (!readWav(name, song) || song.size() < 44100) {
			std::fprintf(stderr, "%s: not a stereo 44.1 kHz WAV of 16 or 24 bits, a second long or more\n", argv[a]);
			return 1;
		}
		name = name.substr(name.find_last_of('/') + 1);
		sounds.emplace_back(name.substr(0, name.find_last_of('.')), toUnit(song));
	}
	std::ofstream index(std::string(argv[1]) + "/index.tsv");
	index << "sound\tfile\tgroup\twhat\tloudness before matching (LUFS)\tgain (dB)\tpeak (dBFS)\n";
	for (const auto& [name, before] : sounds) {
		struct Done {
			Pcm sound;
			double lufs, peak;
		};
		std::vector<Done> done;
		double target = 0.;
		for (const Variant& v : variants()) {
			Render render = v.make();
			Pcm s;
			for (int32_t pass = 0; pass < 2; pass++) {
				s = before;
				for (size_t at = 0; at < s.size(); at += kRender) {
					render(&s.left[at], &s.right[at], std::min(kRender, s.size() - at));
				}
			}
			const double lufs = loudness(s);
			const double peak = peakDb(s);
			target = std::min(target, lufs - peak - 1.); // as loud as this one can go with its peak at -1 dB
			done.push_back({std::move(s), lufs, peak});
		}
		size_t i = 0;
		for (const Variant& v : variants()) {
			const Done& d = done[i++];
			const double gain = target - d.lufs;
			const std::string file = name + "-" + v.file + ".wav";
			if (!writeWav(std::string(argv[1]) + "/" + file, d.sound, std::pow(10., gain / 20.))) {
				std::fprintf(stderr, "cannot write %s in %s\n", file.c_str(), argv[1]);
				return 1;
			}
			char line[512];
			std::snprintf(line, sizeof line, "%s\t%s\t%s\t%s\t%.1f\t%.1f\t%.1f\n", name.c_str(), file.c_str(), v.group,
			              v.what, d.lufs, gain, d.peak + gain);
			index << line;
			std::fputs(line, stdout);
		}
	}
	return index ? 0 : 1;
}
