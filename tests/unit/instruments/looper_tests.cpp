// The free take on the machine (fork/looper.h): the presses, the recording and what the clip gets, with an input made
// here and the firmware's own recorder. What the codec and the card do is not covered: nothing is written.
#include "CppUTest/TestHarness.h"
#include "definitions_cxx.hpp"
#include "firmware_host.h"
#include "fork/looper.h"
#include "instruments.h"
#include "model/sample/sample.h"
#include "model/sample/sample_recorder.h"
#include "processing/engines/audio_engine.h"
#include "unbuilt.h"
#include <array>
#include <cmath>
#include <functional>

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

void destroy(SampleRecorder*& recorder) {
	recorder->~SampleRecorder();
	delugeDealloc(recorder);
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
	input->recorder = create<SampleRecorder>();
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
