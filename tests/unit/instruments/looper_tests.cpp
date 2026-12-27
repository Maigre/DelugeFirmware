// The free take on the machine (fork/looper.h): the presses, the recording and what the clip gets, with an input made
// here and the firmware's own recorder. What the codec and the card do is not covered: nothing is written.
#include "CppUTest/TestHarness.h"
#include "definitions_cxx.hpp"
#include "dsp/timestretch/time_stretcher.h"
#include "firmware_host.h"
#include "fork/looper.h"
#include "fork/song_notes.h"
#include "gui/views/session_view.h"
#include "gui/views/view.h"
#include "hid/button.h"
#include "hid/buttons.h"
#include "hid/matrix/matrix_driver.h"
#include "instruments.h"
#include "model/sample/sample.h"
#include "model/sample/sample_recorder.h"
#include "model/voice/voice_sample.h"
#include "processing/engines/audio_engine.h"
#include "storage/flash_storage.h"
#include "unbuilt.h"
#include <array>
#include <cmath>
#include <cstddef>
#include <functional>
#include <new>
#include <optional>
#include <string>

namespace looper = deluge::fork::looper;

TEST_GROUP(LooperTests){};

namespace {
constexpr size_t kRingSamples = SSI_RX_BUFFER_NUM_SAMPLES * 2;
constexpr size_t kRender = 128;
constexpr int32_t kBar = 384;
/// 120 BPM: two seconds a bar.
constexpr double kSamplesPerTick = 2.0 * kSampleRate / kBar;

/// The codec's input: a drum hit every `beat` frames from `first_hit` on, on both channels.
struct Input {
	std::array<int32_t, kRingSamples> ring{};
	size_t read = 0;
	uint32_t now = 0;
	uint32_t first_hit = 0;
	float beat = 0;
	SampleRecorder* recorder = nullptr;

	Input();
	~Input();
	Input(Input const&) = delete;
	Input& operator=(Input const&) = delete;

	[[nodiscard]] int32_t sound(uint32_t frame) const {
		if (frame < first_hit) {
			return 0;
		}
		float const since = std::fmod(static_cast<float>(frame - first_hit), beat);
		return static_cast<int32_t>(0.5f * 2147483648.0f * std::exp(-since / 2000) * std::cos(since * 0.05f));
	}
	/// The input moves on to this frame, and the audio engine passes it on as doSomeOutputting() does.
	void runTo(uint32_t frame) {
		while (now < frame) {
			for (size_t i = 0; i < kRender; i++) {
				ring[read] = ring[read + 1] = sound(now++);
				read = (read + 2) % kRingSamples;
			}
			looper::inputAdvanced();
			if (recorder == nullptr || recorder->status >= RecorderStatus::FINISHED_CAPTURING_BUT_STILL_WRITING) {
				continue;
			}
			int32_t* const read_pos = &ring[read];
			int32_t* const stop = read_pos < recorder->sourcePos ? ring.data() + kRingSamples : read_pos;
			std::span const audio{reinterpret_cast<StereoSample*>(recorder->sourcePos),
			                      std::min<size_t>((stop - recorder->sourcePos) / 2, 256)};
			recorder->feedAudio(audio);
			looper::fed(recorder, audio);
			recorder->sourcePos += audio.size() * 2;
			if (recorder->sourcePos >= ring.data() + kRingSamples) {
				recorder->sourcePos -= kRingSamples;
			}
		}
	}
};
Input* input = nullptr;

Input::Input() {
	input = this;
}
Input::~Input() {
	input = nullptr;
}

/// The song playing with Record on, and its audio clip empty, stopped, armed and listening to the line input.
struct Ready {
	Instruments world;
	firmware_host::Playing playing;
	AudioClip& clip = *world.audio_clip;

	Ready() : playing(*world.song, kSamplesPerTick) {
		deluge::gui::setRootUILowLevel(&deluge::gui::sessionView);
		playbackHandler.recording = RecordingMode::NORMAL;
		world.audio->inputChannel = AudioInputChannel::STEREO;
		world.audio_clip->activeIfNoSolo = false;
		world.kit_clip->activeIfNoSolo = false;
		world.synth_clip->loopLength = 4 * kBar;
	}
	~Ready() {
		playbackHandler.recording = RecordingMode::OFF;
		firmware_host::showNoUI();
	}
	Ready(Ready const&) = delete;
	Ready& operator=(Ready const&) = delete;
};

/// A recorder needs more alignment than the hosted allocator promises. A test has one at most.
alignas(SampleRecorder) std::array<std::byte, sizeof(SampleRecorder)> recorder_memory;

void destroy(SampleRecorder*& recorder) {
	recorder->~SampleRecorder();
	recorder = nullptr;
}
} // namespace

// In place of the audio engine's, for these tests only (firmware/unbuilt_audio.cpp).
namespace AudioEngine {
int32_t* getInputBufferStart(AudioInputChannel /*channel*/) {
	return input != nullptr ? input->ring.data() : (unbuiltFirmware(), nullptr);
}
int32_t* getInputBufferEnd(AudioInputChannel /*channel*/) {
	return input != nullptr ? input->ring.data() + kRingSamples : (unbuiltFirmware(), nullptr);
}
int32_t* getInputReadPos(AudioInputChannel /*channel*/) {
	return input != nullptr ? &input->ring[input->read] : (unbuiltFirmware(), nullptr);
}
int32_t getNumSamplesLeftToOutputFromPreviousRender() {
	return 0;
}
SampleRecorder* getNewRecorder(int32_t numChannels, AudioRecordingFolder folderID, AudioInputChannel mode,
                               bool keepFirstReasons, bool writeLoopPoints, int32_t buttonPressLatency,
                               bool /*shouldNormalize*/, Output* outputRecordingFrom, RecorderConfig config) {
	if (input == nullptr) {
		unbuiltFirmware();
	}
	input->recorder = new (recorder_memory.data()) SampleRecorder();
	CHECK(input->recorder->setup(numChannels, mode, keepFirstReasons, writeLoopPoints, folderID, buttonPressLatency,
	                             outputRecordingFrom, config)
	      == Error::NONE);
	return input->recorder;
}
} // namespace AudioEngine

// What nobody needs any more is only noted by the firmware, for when memory runs out. It never does here.
void GeneralMemoryAllocator::putStealableInQueue(Stealable* /*stealable*/, StealableQueue /*queue*/) {
	if (input == nullptr) {
		unbuiltFirmware();
	}
}
void GeneralMemoryAllocator::putStealableInAppropriateQueue(Stealable* /*stealable*/) {
	if (input == nullptr) {
		unbuiltFirmware();
	}
}

// Two bars at about 110 BPM caught in a song at 120: he starts 60 ms late and ends 40 ms early
TEST(LooperTests, aTakeBecomesALoopOnTheNextBar) {
	Sample* sample = nullptr;
	{
		Input in;
		in.first_hit = 30000;
		in.beat = 24055;
		Ready ready;
		firmware_host::popupTextShown().clear();

		in.runTo(in.first_hit + 2646);
		CHECK_FALSE(looper::padPressed(&ready.clip, false)); // Without Shift it is an ordinary launch
		uint32_t const recording_starts = in.now - 8192;
		CHECK_TRUE(looper::padPressed(&ready.clip, true));
		CHECK_TRUE(looper::isTaking(&ready.clip));
		CHECK_TRUE(looper::padPressed(&ready.clip, true)); // A bounce doesn't end it
		CHECK_FALSE(looper::padPressed(ready.world.synth_clip, false));

		uint32_t const last_hit = in.first_hit + 8 * 24055;
		in.runTo(last_hit - 1764);
		CHECK_TRUE(looper::padPressed(&ready.clip, false));
		looper::routine();
		CHECK_TRUE(ready.clip.isEmpty(false)); // Not before the attack he was early for is in
		in.runTo(in.now + 9000);
		ready.playing.ticksIn(30); // Well into a bar: at its very start the loop would come in at once
		looper::routine();

		CHECK_FALSE(looper::isTaking(&ready.clip));
		CHECK_FALSE(ready.clip.isEmpty(false));
		sample = static_cast<Sample*>(ready.clip.sampleHolder.audioFile);
		DOUBLES_EQUAL(in.first_hit, recording_starts + ready.clip.sampleHolder.startPos, 128);
		DOUBLES_EQUAL(last_hit, recording_starts + ready.clip.sampleHolder.endPos, 128);
		CHECK(sample->lengthInSamples > ready.clip.sampleHolder.endPos);
		LONGS_EQUAL(2 * kBar, ready.clip.loopLength);
		STRCMP_EQUAL("2 bars", firmware_host::popupTextShown().c_str());
		CHECK_TRUE(ready.clip.armState == ArmState::ON_NORMAL);
		CHECK_FALSE(ready.clip.activeIfNoSolo);
		// It comes in where the clip that is playing reaches its next bar line
		int64_t const until_launch = session.launchEventAtSwungTickCount - playbackHandler.getActualSwungTickCount();
		CHECK(until_launch > 0 && until_launch < kBar);
		LONGS_EQUAL(kBar,
		            until_launch + ready.world.synth_clip->getActualCurrentPosAsIfPlayingInForwardDirection() % kBar);

		// Taking it back leaves the clip as it was
		actionLogger.undo();
		CHECK_TRUE(ready.clip.isEmpty(false));
		LONGS_EQUAL(96, ready.clip.loopLength);
		actionLogger.deleteAllLogs();
		session.cancelAllArming();
		session.cancelAllLaunchScheduling();
		destroy(in.recorder);
	}
	// The sample stays in memory for as long as there is room: no one needs it now
	LONGS_EQUAL(0, sample->numReasonsToBeLoaded);
	sample->~Sample();
	delugeDealloc(sample);
}

TEST(LooperTests, stoppingBeforeTheSecondPressDropsTheTake) {
	Input in;
	in.beat = 24055;
	Ready ready;
	in.runTo(20000);
	CHECK_TRUE(looper::padPressed(&ready.clip, true));
	in.runTo(60000);
	playbackHandler.playbackState = 0;
	looper::routine();
	CHECK_FALSE(looper::isTaking(&ready.clip));
	CHECK_TRUE(ready.clip.isEmpty(false));
	CHECK_TRUE(ready.clip.armedForRecording);
	CHECK_TRUE(in.recorder->status == RecorderStatus::ABORTED);
	CHECK_FALSE(in.recorder->pointerHeldElsewhere);
	Sample* const sample = in.recorder->sample;
	destroy(in.recorder);
	sample->~Sample();
	delugeDealloc(sample);
}

TEST(LooperTests, onlyAnEmptyArmedClipOnAnInputTakes) {
	Input in;
	in.beat = 24055;
	Ready ready;
	in.runTo(20000);
	CHECK_FALSE(looper::padPressed(ready.world.synth_clip, true));
	ready.clip.armedForRecording = false;
	CHECK_FALSE(looper::padPressed(&ready.clip, true));
	ready.clip.armedForRecording = true;
	ready.world.audio->inputChannel = AudioInputChannel::MIX;
	CHECK_FALSE(looper::padPressed(&ready.clip, true));
	ready.world.audio->inputChannel = AudioInputChannel::STEREO;
	playbackHandler.recording = RecordingMode::OFF;
	CHECK_FALSE(looper::padPressed(&ready.clip, true));
	playbackHandler.recording = RecordingMode::NORMAL;
	ready.clip.activeIfNoSolo = true;
	CHECK_FALSE(looper::padPressed(&ready.clip, true));
	POINTERS_EQUAL(nullptr, in.recorder);
}

namespace {
/// A stretched voice in the middle of its loop. The pool the firmware takes its own from isn't built.
struct StretchedVoice {
	AudioClip& clip;
	VoiceSample voice;
	TimeStretcher stretcher;

	explicit StretchedVoice(AudioClip& clip_) : clip(clip_) {
		stretcher.samplePosBig = static_cast<int64_t>((clip.sampleHolder.startPos + clip.sampleHolder.endPos) / 2)
		                         << 24;
		voice.timeStretcher = &stretcher;
		clip.voiceSample = &voice;
		static_cast<AudioOutput*>(clip.output)->envelope.state = EnvelopeStage::SUSTAIN;
	}
	~StretchedVoice() {
		voice.timeStretcher = nullptr;
		clip.voiceSample = nullptr;
	}
	StretchedVoice(StretchedVoice const&) = delete;
	StretchedVoice& operator=(StretchedVoice const&) = delete;

	/// Still sounding, and neither fading out nor waiting to start again
	void checkGoesOn() const {
		POINTERS_EQUAL(&voice, clip.voiceSample);
		POINTERS_EQUAL(&stretcher, voice.timeStretcher);
		CHECK_FALSE(clip.doingLateStart);
		CHECK(static_cast<AudioOutput*>(clip.output)->envelope.state == EnvelopeStage::SUSTAIN);
	}
};

/// The two bars at about 110 of the first test, caught and playing, with their clip's pad held in song view.
struct HeldLoop {
	Input in;
	std::optional<Ready> ready;
	std::optional<StretchedVoice> voice;
	Sample* sample = nullptr;
	int32_t x = 0;
	int32_t y = 0;
	bool const green_selection = FlashStorage::gridAllowGreenSelection;

	explicit HeldLoop(bool grid = false) {
		in.first_hit = 30000;
		in.beat = 24055;
		ready.emplace();
		in.runTo(in.first_hit);
		CHECK_TRUE(looper::padPressed(&clip(), true));
		in.runTo(in.first_hit + 8 * 24055);
		CHECK_TRUE(looper::padPressed(&clip(), false));
		in.runTo(in.now + 9000);
		ready->playing.ticksIn(30); // As in the first test: it must not come in at once
		looper::routine();
		sample = static_cast<Sample*>(clip().sampleHolder.audioFile);
		CHECK(sample != nullptr);
		LONGS_EQUAL(2 * kBar, clip().loopLength);
		session.cancelAllArming();
		session.cancelAllLaunchScheduling();
		clip().activeIfNoSolo = true;
		voice.emplace(clip());

		if (grid) {
			FlashStorage::gridAllowGreenSelection = true; // As it is on a new Deluge: a held pad selects its clip
			Buttons::buttonAction(deluge::hid::button::SESSION_VIEW, true, false);
			sessionView.selectEncoderAction(1);
			Buttons::buttonAction(deluge::hid::button::SESSION_VIEW, false, false);
			CHECK(ready->world.song->sessionLayout == SessionLayoutType::SessionLayoutTypeGrid);
			// The song's first output is the rightmost column, its first section the bottom row
			int32_t after = 0;
			for (Output* output = ready->world.audio->next; output != nullptr; output = output->next) {
				after += output->getActiveClip() != nullptr ? 1 : 0;
			}
			x = after - ready->world.song->songGridScrollX;
			y = static_cast<int32_t>(kGridHeight) - 1 - clip().section + ready->world.song->songGridScrollY;
		}
		else {
			ready->world.song->songViewYScroll = 0;
			y = ready->world.song->sessionClips.getIndexForClip(&clip());
		}
		pad(true);
		POINTERS_EQUAL(&clip(), sessionView.getClipForLayout());
	}
	~HeldLoop() {
		pad(false);
		stop();
		view.setActiveModControllableTimelineCounter(currentSong);
		currentUIMode = UI_MODE_NONE;
		actionLogger.deleteAllLogs();
		FlashStorage::gridAllowGreenSelection = green_selection;
		destroy(in.recorder);
		ready.reset();
		sample->~Sample();
		delugeDealloc(sample);
	}
	HeldLoop(HeldLoop const&) = delete;
	HeldLoop& operator=(HeldLoop const&) = delete;

	[[nodiscard]] AudioClip& clip() const { return ready->clip; }
	void pad(bool on) const { sessionView.padAction(x, y, on ? 127 : 0); }
	/// Undo fetches a new voice for a clip that plays, and there is none here
	void stop() {
		voice.reset();
		clip().activeIfNoSolo = false;
	}
	static void turnTempo(int32_t steps) {
		playbackHandler.tempoEncoderAction(static_cast<int8_t>(steps), false, false);
	}
	static void turnPressedX(int32_t steps) {
		Buttons::buttonAction(deluge::hid::button::X_ENC, true, false);
		sessionView.horizontalEncoderAction(steps);
		Buttons::buttonAction(deluge::hid::button::X_ENC, false, false);
	}
};
} // namespace

TEST(LooperTests, theTempoKnobCorrectsTheBarsOfAHeldLoop) {
	for (bool const grid : {false, true}) {
		HeldLoop held{grid};
		AudioClip& clip = held.clip();
		uint64_t const tempo = playbackHandler.getTimePerInternalTickBig();
		HeldLoop::turnTempo(1);
		LONGS_EQUAL(3 * kBar, clip.loopLength);
		STRCMP_EQUAL("3 bars", firmware_host::popupTextShown().c_str());
		LONGS_EQUAL(3 * kBar, clip.guide.sequenceSyncLengthTicks);
		held.voice->checkGoesOn();
		HeldLoop::turnTempo(-1);
		HeldLoop::turnTempo(-1);
		LONGS_EQUAL(kBar, clip.loopLength);
		STRCMP_EQUAL("1 bar", firmware_host::popupTextShown().c_str());
		HeldLoop::turnTempo(-1);
		HeldLoop::turnTempo(-1);
		HeldLoop::turnTempo(-1); // A quarter of a bar is the shortest
		LONGS_EQUAL(kBar / 4, clip.loopLength);
		held.voice->checkGoesOn();
		CHECK(tempo == playbackHandler.getTimePerInternalTickBig());

		held.pad(false);
		CHECK_TRUE(clip.activeIfNoSolo); // Letting go didn't stop it, nor go into the clip
		CHECK_TRUE(clip.armState == ArmState::OFF);
		LONGS_EQUAL(UI_MODE_NONE, currentUIMode);

		held.stop();
		actionLogger.undo();
		LONGS_EQUAL(3 * kBar, clip.loopLength);
		actionLogger.undo();
		LONGS_EQUAL(2 * kBar, clip.loopLength);
		CHECK_FALSE(clip.isEmpty(false));

		// With no pad held it is the song's tempo again
		HeldLoop::turnTempo(1);
		LONGS_EQUAL(2 * kBar, clip.loopLength);
		CHECK(tempo != playbackHandler.getTimePerInternalTickBig());
	}
}

TEST(LooperTests, aHeldLoopSlipsByTicksWithoutStartingAgain) {
	for (bool const grid : {false, true}) {
		HeldLoop held{grid};
		AudioClip& clip = held.clip();
		SampleHolder const& holder = clip.sampleHolder;
		auto const start = static_cast<int32_t>(holder.startPos);
		auto const length = static_cast<int32_t>(holder.endPos - holder.startPos);
		int32_t const tick = length / (2 * kBar);
		HeldLoop::turnPressedX(3); // Later: what was before the loop is heard first
		DOUBLES_EQUAL(start - 3 * tick, holder.startPos, 4);
		STRCMP_EQUAL("Slip 3", firmware_host::popupTextShown().c_str());
		HeldLoop::turnPressedX(-5);
		DOUBLES_EQUAL(start + 2 * tick, holder.startPos, 8);
		STRCMP_EQUAL("Slip -2", firmware_host::popupTextShown().c_str());
		LONGS_EQUAL(length, holder.endPos - holder.startPos);
		LONGS_EQUAL(2 * kBar, clip.loopLength);
		LONGS_EQUAL(held.sample->audioDataStartPosBytes
		                + holder.startPos * held.sample->numChannels * held.sample->byteDepth,
		            clip.guide.startPlaybackAtByte);
		held.voice->checkGoesOn();
		held.pad(false);
		CHECK_TRUE(clip.activeIfNoSolo);

		held.stop();
		actionLogger.undo(); // Both turns at once
		DOUBLES_EQUAL(start, holder.startPos, 8);
		CHECK_FALSE(clip.isEmpty(false));

		// Only as far as there is sound around the loop, on both sides
		held.pad(true);
		HeldLoop::turnPressedX(1000);
		CHECK(holder.startPos >= kAntiClickCrossfadeLength);
		CHECK(holder.startPos < kAntiClickCrossfadeLength + tick + 2);
		HeldLoop::turnPressedX(-1000);
		CHECK(holder.endPos <= held.sample->lengthInSamples);
		CHECK(holder.endPos + tick + 2 > held.sample->lengthInSamples);
		LONGS_EQUAL(length, holder.endPos - holder.startPos);
		held.pad(false);
		CHECK_FALSE(clip.activeIfNoSolo);
		uint64_t const left = holder.startPos;
		HeldLoop::turnPressedX(1);
		CHECK(left == holder.startPos);
	}
}

// Backwards, what is heard later is further on in the recording
TEST(LooperTests, aReversedLoopSlipsTheSameWay) {
	HeldLoop held;
	AudioClip& clip = held.clip();
	held.stop();
	uint64_t const start = clip.sampleHolder.startPos;
	clip.sampleControls.reversed = true;
	HeldLoop::turnPressedX(2);
	CHECK(clip.sampleHolder.startPos > start);
	STRCMP_EQUAL("Slip 2", firmware_host::popupTextShown().c_str());
	actionLogger.undo();
	DOUBLES_EQUAL(start, clip.sampleHolder.startPos, 4);
	clip.sampleControls.reversed = false;
}

// A held clip with nothing recorded, or that isn't audio, leaves the knobs as they were
TEST(LooperTests, onlyALoopTakesTheKnobs) {
	Input in;
	Ready ready;
	CHECK_FALSE(looper::tempoTurned(1));
	CHECK_FALSE(looper::slipTurned(1));
	ready.world.song->songViewYScroll = 0;
	currentUIMode = UI_MODE_CLIP_PRESSED_IN_SONG_VIEW;
	for (int32_t y = 0; y < kDisplayHeight; y++) {
		if (sessionView.getClipOnScreen(y) != nullptr) {
			sessionView.selectedClipYDisplay = y;
			CHECK_FALSE(looper::tempoTurned(1));
			CHECK_FALSE(looper::slipTurned(1));
		}
	}
	sessionView.selectedClipYDisplay = 255;
	currentUIMode = UI_MODE_NONE;
}

// Both features at once. While the notes pad is held a pad only shows its note, the take's too: the take goes on, and
// the first press after he lets go ends it.
TEST(LooperTests, aTakeGoesOnWhileItsPadShowsItsNote) {
	using deluge::fork::song_notes::SongNotes;
	using deluge::fork::song_notes::songNotes;
	auto const tap = [](int32_t x, int32_t y) {
		matrixDriver.padAction(x, y, 1);
		matrixDriver.padAction(x, y, 0);
	};
	Sample* sample = nullptr;
	{
		Input in;
		in.first_hit = 30000;
		in.beat = 24055;
		Ready ready;
		ready.world.song->sessionLayout = SessionLayoutType::SessionLayoutTypeGrid;
		ready.world.audio->name.set("Loop");
		std::string notes = "[Loop]\nMics up\n";
		songNotes.set(ready.world.song, notes);
		tap(kDisplayWidth + 1, GridMode::GREEN);
		int32_t const y = kDisplayHeight - 1;
		int32_t x = 0;
		while (x < kDisplayWidth && sessionView.getOutputFromPad(x, y) != ready.world.audio) {
			x++;
		}
		CHECK(x < kDisplayWidth);

		in.runTo(in.first_hit);
		CHECK_TRUE(looper::padPressed(&ready.clip, true));
		in.runTo(in.first_hit + 4 * 24055);
		matrixDriver.padAction(SongNotes::kPadX, SongNotes::kPadY, 1);
		tap(x, y);
		STRCMP_EQUAL("Mics up", std::string(songNotes.page().lines[0]).c_str());
		in.runTo(in.now + 9000);
		looper::routine();
		CHECK_TRUE(looper::isTaking(&ready.clip));
		CHECK_TRUE(ready.clip.isEmpty(false));
		matrixDriver.padAction(SongNotes::kPadX, SongNotes::kPadY, 0);

		in.runTo(in.first_hit + 8 * 24055);
		tap(x, y);
		in.runTo(in.now + 9000);
		ready.playing.ticksIn(30); // As in the first test: it must not come in at once
		looper::routine();
		CHECK_FALSE(looper::isTaking(&ready.clip));
		LONGS_EQUAL(2 * kBar, ready.clip.loopLength);
		sample = static_cast<Sample*>(ready.clip.sampleHolder.audioFile);
		CHECK(sample != nullptr);

		tap(kDisplayWidth + 1, GridMode::BLUE); // the grid's mode as it was
		actionLogger.undo();
		actionLogger.deleteAllLogs();
		session.cancelAllArming();
		session.cancelAllLaunchScheduling();
		currentUIMode = UI_MODE_NONE;
		destroy(in.recorder);
	}
	sample->~Sample();
	delugeDealloc(sample);
}
