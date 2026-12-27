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

#include "fork/looper.h"
#include "definitions_cxx.hpp"
#include "extern.h"
#include "fork/free_take.h"
#include "gui/ui/ui.h"
#include "gui/views/session_view.h"
#include "hid/button.h"
#include "hid/buttons.h"
#include "hid/display/display.h"
#include "memory/general_memory_allocator.h"
#include "model/action/action.h"
#include "model/action/action_logger.h"
#include "model/clip/audio_clip.h"
#include "model/consequence/consequence_clip_horizontal_shift.h"
#include "model/model_stack.h"
#include "model/sample/sample.h"
#include "model/sample/sample_recorder.h"
#include "model/song/song.h"
#include "playback/mode/session.h"
#include "playback/playback_handler.h"
#include "processing/audio_output.h"
#include "processing/engines/audio_engine.h"
#include "util/functions.h"
#include <algorithm>
#include <array>
#include <new>

namespace deluge::fork::looper {

namespace {

using namespace free_take;

/// Attacks are only looked for in this much of a take (two minutes). A longer one is still recorded whole: its end
/// stays where it was pressed, and its length decides the bars.
constexpr size_t kMaxLevels = 120 * kSampleRate / kHop;
constexpr size_t kMaxAttacks = 1024;
/// How long to go on after the second press: a finger can be early, and the attack it meant has to be over to be
/// judged.
constexpr uint32_t kTail = kSampleRate / 5;
/// A second press sooner than this is the pad bouncing or a double tap.
constexpr uint32_t kShortestTake = kSampleRate / 10;
/// How far back the input's own buffer still holds sound, when there is no pre-roll: 41 ms. As SampleRecorder does it.
constexpr int32_t kInputBacklog = SSI_RX_BUFFER_NUM_SAMPLES - (SSI_TX_BUFFER_NUM_SAMPLES << 1);

struct Take {
	Take(AudioClip& clip_, int32_t num_channels)
	    : song(currentSong), clip(&clip_), output(clip_.output), meter(levels, num_channels) {}

	Song* song;
	AudioClip* clip;
	Output* output;
	SampleRecorder* recorder = nullptr;
	uint32_t press_start = 0;
	uint32_t press_end = 0; ///< 0 until the second press
	LevelMeter meter;
	std::array<Level, kMaxLevels> levels;
	std::array<Attack, kMaxAttacks> attacks;
};

Take* take = nullptr;
/// routine() lets the audio engine run while it looks for attacks.
bool finishing = false;

PLACE_SDRAM_BSS int32_t pre_roll_storage[(PreRoll::kFrames + 1) * PreRoll::kChannels];
PreRoll pre_roll{pre_roll_storage};
/// Up to where the pre-roll has read the codec's input. Null while it isn't listening.
int32_t* pre_roll_pos = nullptr;

/// How far the slipping knob has moved a clip, for the display. Good for as long as nothing else has moved it.
struct Slip {
	AudioClip const* clip = nullptr; ///< only to be compared: it may be gone
	uint64_t start = 0;
	int32_t ticks = 0;
};
Slip slip;

void redraw() {
	RootUI* const root = getRootUI();
	if (root != nullptr) {
		uiNeedsRendering(root, 0xFFFFFFFF, 0xFFFFFFFF);
	}
}

/// The clip can be deleted, or its song replaced, during a take: nobody tells us, so look before touching it.
bool clipIsStillThere() {
	return currentSong != nullptr && currentSong == take->song
	       && currentSong->sessionClips.getIndexForClip(take->clip) >= 0 && take->clip->type == ClipType::AUDIO
	       && take->clip->output == take->output;
}

bool canStart(Clip& clip) {
	if (clip.type != ClipType::AUDIO || currentUIMode != UI_MODE_NONE
	    || Buttons::isButtonPressed(deluge::hid::button::RECORD)
	    || Buttons::isButtonPressed(deluge::hid::button::X_ENC)) {
		return false;
	}
	if (!playbackHandler.isEitherClockActive() || currentPlaybackMode != &session
	    || playbackHandler.recording != RecordingMode::NORMAL) {
		return false;
	}
	auto& audio_clip = static_cast<AudioClip&>(clip);
	AudioInputChannel const channel = static_cast<AudioOutput*>(clip.output)->inputChannel;
	return audio_clip.isEmpty(false) && audio_clip.recorder == nullptr && !audio_clip.isPendingOverdub
	       && clip.armState == ArmState::OFF && !clip.activeIfNoSolo && !clip.soloingInSessionMode
	       && channel > AudioInputChannel::NONE && channel < AUDIO_INPUT_CHANNEL_FIRST_INTERNAL_OPTION
	       && clip.wantsToBeginLinearRecording(currentSong);
}

/// Where in the recording the pad that has just been pressed went down. Compensated as the firmware does it for a take
/// that isn't tied to the grid: for the button's latency, and for what he heard when he pressed being a little old.
uint32_t pressPosition() {
	SampleRecorder const& recorder = *take->recorder;
	int32_t samples_to_come = AudioEngine::getInputReadPos(recorder.mode) - recorder.sourcePos;
	if (samples_to_come < 0) {
		samples_to_come += SSI_RX_BUFFER_NUM_SAMPLES << NUM_MONO_INPUT_CHANNELS_MAGNITUDE;
	}
	int32_t const position = static_cast<int32_t>(recorder.numSamplesCaptured)
	                         + (samples_to_come >> NUM_MONO_INPUT_CHANNELS_MAGNITUDE) + kAudioRecordLagCompensation
	                         + AudioEngine::getNumSamplesLeftToOutputFromPreviousRender() - kInternalButtonPressLatency;
	return std::max<int32_t>(position, 0);
}

/// Gives the recorder the sound from before the press, and has it carry on from there without a gap.
void feedPast(SampleRecorder& recorder) {
	recorder.numSamplesToRunBeforeBeginningCapturing = 0;
	if (AudioEngine::isCodecInput(recorder.mode) && pre_roll_pos != nullptr && pre_roll.full()) {
		recorder.sourcePos = pre_roll_pos;
		for (std::span<int32_t> const stretch : {pre_roll.older(), pre_roll.newer()}) {
			if (stretch.empty()) {
				continue;
			}
			// The recorder takes stereo frames, of which it uses the first channel for a mono input. Shifting them by
			// one sample gives it the right one, as the audio engine does.
			int32_t* const first = stretch.data() + (recorder.mode == AudioInputChannel::RIGHT ? 1 : 0);
			std::span<StereoSample> const frames{reinterpret_cast<StereoSample*>(first),
			                                     stretch.size() / PreRoll::kChannels};
			recorder.feedAudio(frames);
			fed(&recorder, frames);
		}
		return;
	}
	// No pre-roll for a USB input, or right after Record was switched on: what the input's own buffer still has
	int32_t* const end = AudioEngine::getInputBufferEnd(recorder.mode);
	recorder.sourcePos = AudioEngine::getInputReadPos(recorder.mode)
	                     + ((SSI_RX_BUFFER_NUM_SAMPLES - kInputBacklog) << NUM_MONO_INPUT_CHANNELS_MAGNITUDE);
	if (recorder.sourcePos >= end) {
		recorder.sourcePos -= SSI_RX_BUFFER_NUM_SAMPLES << NUM_MONO_INPUT_CHANNELS_MAGNITUDE;
	}
}

void start(AudioClip& clip) {
	AudioInputChannel const channel = static_cast<AudioOutput*>(clip.output)->inputChannel;
	int32_t const num_channels = (channel == AudioInputChannel::STEREO || AudioEngine::isUSBInput(channel)) ? 2 : 1;
	void* const memory = GeneralMemoryAllocator::get().allocLowSpeed(sizeof(Take));
	if (memory == nullptr) {
		display->displayError(Error::INSUFFICIENT_RAM);
		return;
	}
	SampleRecorder* const recorder =
	    AudioEngine::getNewRecorder(num_channels, AudioRecordingFolder::CLIPS, channel, true, false, 0, false, nullptr,
	                                {.neverUseThreshold = true});
	if (recorder == nullptr) {
		delugeDealloc(memory);
		display->displayError(Error::INSUFFICIENT_RAM);
		return;
	}
	recorder->autoDeleteWhenDone = true;
	recorder->allowNormalization = AudioEngine::isCodecInput(channel);

	take = new (memory) Take(clip, num_channels);
	take->recorder = recorder;
	feedPast(*recorder);
	take->press_start = pressPosition();
	// A launch during the take must not have the clip record to the grid as well
	clip.armedForRecording = false;
	redraw();
}

/// Lets go of the recorder and forgets the take.
void forget() {
	Take* const old = take;
	take = nullptr;
	old->~Take();
	delugeDealloc(old);
	redraw();
}

void launchOnNextBar(AudioClip& clip, uint32_t bar) {
	if (currentSong->getAnyClipsSoloing()) {
		return; // It would cut into the solo: he launches it when he is done
	}
	// The bar as the longest clip playing has it, since launches follow that one. Failing that, since playback began
	Clip* const longest = currentSong->getLongestClip(false, true);
	uint32_t const pos = (longest != nullptr && longest->loopLength % bar == 0)
	                         ? longest->getClipToRecordTo()->getActualCurrentPosAsIfPlayingInForwardDirection()
	                         : static_cast<uint32_t>(playbackHandler.getActualSwungTickCount());
	session.armClipsToStartOrSoloWithQuantization(pos, bar, clip.section, false, &clip, false, true, 1,
	                                              ArmState::ON_NORMAL);
	session.armingChanged();
}

/// Makes the recording the clip's loop.
void finish() {
	AudioClip& clip = *take->clip;
	SampleRecorder& recorder = *take->recorder;

	std::span<Attack> const attacks{take->attacks.data(), findAttacks(take->meter.levels(), take->attacks, [] {
		                                AudioEngine::routineWithClusterLoading();
	                                })};
	if (recorder.status != RecorderStatus::CAPTURING_DATA || recorder.reachedMaxFileSize || !clip.isEmpty(false)
	    || clip.recorder != nullptr) {
		abandon();
		return;
	}
	Region const region = trimToAttacks(attacks, take->press_start, take->press_end, kSampleRate);
	TimeSignature const& meter = clip.getEffectiveTimeSignature(*currentSong);
	uint32_t const bar = meter.barLength(currentSong->getBarLength());
	Count const count =
	    countBars(attacks, region,
	              {static_cast<float>(bar) * playbackHandler.getTimePerInternalTickFloat(), meter.beats}, kSampleRate);
	auto const length = static_cast<uint32_t>(
	    std::min<uint64_t>(static_cast<uint64_t>(bar) * count.length / kOneBar, kMaxSequenceLength));

	recorder.pointerHeldElsewhere = false;
	recorder.endSyncedRecording(0); // Before the clip gets the sample: this is what gives the sample its length

	Action* const action = actionLogger.getNewAction(ActionType::RECORD, ActionAddition::NOT_ALLOWED);
	if (action != nullptr) {
		action->recordAudioClipSampleChange(&clip);
	}
	currentSong->setClipLength(&clip, length, action);
	clip.originalLength = length;
	clip.sampleHolder.filePath.set(&recorder.sample->filePath);
	clip.sampleHolder.setAudioFile(recorder.sample, clip.sampleControls.isCurrentlyReversed(), true, CLUSTER_DONT_LOAD);
	forget(); // The recorder writes the rest and goes by itself: from here on, loading from the card can let that
	          // happen
	clip.sampleHolder.startPos = region.start;
	clip.sampleHolder.endPos = region.end;
	clip.sampleHolder.claimClusterReasons(clip.sampleControls.isCurrentlyReversed(),
	                                      CLUSTER_LOAD_IMMEDIATELY_OR_ENQUEUE);
	clip.name.set(clip.sampleHolder.filePath.get());
	clip.renderData.xScroll = -1;
	if (!region.start_on_attack) {
		clip.attack = kAudioClipDefaultAttackIfPreMargin; // It starts in the middle of a sound, which would click
	}
	// A looper track would overdub as soon as the clip starts, with Record still on
	clip.armedForRecording = clip.shouldCloneForOverdubs();

	if (playbackHandler.isEitherClockActive() && currentPlaybackMode == &session) {
		if (currentSong->isClipActive(&clip)) { // Launched during the take
			char model_stack_memory[MODEL_STACK_MAX_SIZE];
			clip.resumePlayback(setupModelStackWithTimelineCounter(model_stack_memory, currentSong, &clip));
		}
		else {
			launchOnNextBar(clip, bar);
		}
	}
	char text[kBarsTextSize];
	barsText(count.length, text);
	display->displayPopup(text);
	redraw();
}

/// The clip whose pad is held in song view, if it has a recording that nothing is being added to.
AudioClip* heldLoop() {
	if (currentSong == nullptr || getCurrentUI() != &sessionView
	    || !isUIModeActive(UI_MODE_CLIP_PRESSED_IN_SONG_VIEW)) {
		return nullptr;
	}
	Clip* const clip = sessionView.getClipForLayout();
	if (clip == nullptr || clip->type != ClipType::AUDIO) {
		return nullptr;
	}
	auto* const audio_clip = static_cast<AudioClip*>(clip);
	bool const has_loop = audio_clip->sampleHolder.audioFile != nullptr && audio_clip->recorder == nullptr;
	return has_loop && !audio_clip->isPendingOverdub ? audio_clip : nullptr;
}

/// Notes a slip for undo. Turns that follow each other are taken back together, as when a clip is shifted in its view.
void recordSlip(AudioClip& clip, int32_t shift) {
	Action* action = actionLogger.firstAction[BEFORE];
	if (action != nullptr && action->type == ActionType::CLIP_HORIZONTAL_SHIFT && action->openForAdditions
	    && action->currentClip == &clip && action->firstConsequence != nullptr) {
		static_cast<ConsequenceClipHorizontalShift*>(action->firstConsequence)->amount += shift;
		return;
	}
	action = actionLogger.getNewAction(ActionType::CLIP_HORIZONTAL_SHIFT, ActionAddition::NOT_ALLOWED);
	if (action == nullptr) {
		return;
	}
	void* const memory = GeneralMemoryAllocator::get().allocLowSpeed(sizeof(ConsequenceClipHorizontalShift));
	if (memory != nullptr) {
		action->addConsequence(new (memory) ConsequenceClipHorizontalShift(shift, false, true));
	}
}

} // namespace

bool isTaking(Clip const* clip) {
	return take != nullptr && take->clip == clip;
}

bool padPressed(Clip* clip, bool shift) {
	if (take != nullptr) {
		if (take->clip != clip || !clipIsStillThere()) {
			return false;
		}
		if (take->press_end == 0) {
			uint32_t const position = pressPosition();
			if (position >= take->press_start + kShortestTake) {
				take->press_end = position;
			}
		}
		return true;
	}
	if (!shift || clip == nullptr || !canStart(*clip)) {
		return false;
	}
	start(static_cast<AudioClip&>(*clip));
	return true;
}

bool tempoTurned(int32_t offset) {
	AudioClip* const clip = heldLoop();
	if (clip == nullptr) {
		return false;
	}
	sessionView.markClipPressAsHold(); // Letting go of the pad mustn't launch or stop it
	TimeSignature const& meter = clip->getEffectiveTimeSignature(*currentSong);
	uint32_t const bar = meter.barLength(currentSong->getBarLength());
	auto const old_length = static_cast<uint32_t>(clip->loopLength);
	QuarterBars const count = stepBarsFromTicks(old_length, bar, offset, meter.beats);
	uint64_t const length = static_cast<uint64_t>(bar) * count / kOneBar;
	if (length > kMaxSequenceLength || (offset > 0 ? length <= old_length : length >= old_length)) {
		return true; // There is no further count that way
	}
	Action* const action = actionLogger.getNewAction(
	    offset > 0 ? ActionType::CLIP_LENGTH_INCREASE : ActionType::CLIP_LENGTH_DECREASE, ActionAddition::ALLOWED);
	currentSong->setClipLength(clip, static_cast<uint32_t>(length), action);
	clip->originalLength = static_cast<int32_t>(length);
	clip->renderData.xScroll = -1;
	char text[kBarsTextSize];
	barsText(count, text);
	display->displayPopup(text);
	redraw();
	return true;
}

bool slipTurned(int32_t offset) {
	AudioClip* const clip = heldLoop();
	if (clip == nullptr) {
		return false;
	}
	sessionView.markClipPressAsHold();
	SampleHolder& holder = clip->sampleHolder;
	auto const recorded = static_cast<int64_t>(static_cast<Sample*>(holder.audioFile)->lengthInSamples);
	auto const start = static_cast<int64_t>(holder.startPos);
	auto const end = static_cast<int64_t>(holder.endPos);
	// Without a little sound before its start, the loop can't cross over into itself, and clicks
	int64_t const earliest_start = std::min<int64_t>(start, kAntiClickCrossfadeLength);
	int64_t const latest_end = std::max(end, recorded);
	bool const reversed = clip->sampleControls.isCurrentlyReversed();

	int32_t const step = offset > 0 ? 1 : -1;
	int32_t ticks = 0;
	int32_t shift = 0; // In AudioClip::shiftHorizontally()'s sense: positive moves the loop back in the recording
	int64_t moved = 0;
	while (ticks != offset) {
		int32_t const next_shift = reversed ? -(ticks + step) : ticks + step;
		int64_t const next_moved = -clip->getSamplesFromTicks(next_shift);
		if (start + next_moved < earliest_start || end + next_moved > latest_end) {
			break;
		}
		ticks += step;
		shift = next_shift;
		moved = next_moved;
	}

	if (slip.clip != clip || slip.start != holder.startPos) {
		slip = {clip, holder.startPos, 0};
	}
	if (ticks != 0) {
		currentSong->setCurrentClip(clip); // Undo shifts the current one
		recordSlip(*clip, shift);
		holder.startPos = start + moved;
		holder.endPos = end + moved;
		holder.claimClusterReasons(reversed, CLUSTER_LOAD_IMMEDIATELY_OR_ENQUEUE);
		clip->renderData.xScroll = -1;
		if (playbackHandler.isEitherClockActive() && currentSong->isClipActive(clip)) {
			// A stretched loop goes over to its new place at the next hop. One at the song's own tempo fades across
			char model_stack_memory[MODEL_STACK_MAX_SIZE];
			clip->resumePlayback(setupModelStackWithTimelineCounter(model_stack_memory, currentSong, clip));
		}
		slip.start = holder.startPos;
		slip.ticks += ticks;
		redraw();
	}
	char text[24];
	std::copy_n("Slip ", 6, text);
	intToString(slip.ticks, text + 5);
	display->displayPopup(text);
	return true;
}

void inputAdvanced() {
	if (take != nullptr || playbackHandler.playbackState == 0 || playbackHandler.recording != RecordingMode::NORMAL) {
		pre_roll_pos = nullptr;
		return;
	}
	int32_t* const read_pos = AudioEngine::getInputReadPos(AudioInputChannel::STEREO);
	if (pre_roll_pos == nullptr) {
		pre_roll.clear();
		pre_roll_pos = read_pos;
		return;
	}
	if (read_pos < pre_roll_pos) {
		int32_t* const end = AudioEngine::getInputBufferEnd(AudioInputChannel::STEREO);
		pre_roll.feed({pre_roll_pos, end});
		pre_roll_pos = end - (SSI_RX_BUFFER_NUM_SAMPLES << NUM_MONO_INPUT_CHANNELS_MAGNITUDE);
	}
	pre_roll.feed({pre_roll_pos, read_pos});
	pre_roll_pos = read_pos;
}

void fed(SampleRecorder const* recorder, std::span<StereoSample const> audio) {
	if (take == nullptr || take->recorder != recorder) {
		return;
	}
	if (recorder->recordingNumChannels == 2) {
		take->meter.feed({reinterpret_cast<int32_t const*>(audio.data()), audio.size() * 2});
		return;
	}
	std::array<int32_t, 64> mono;
	while (!audio.empty()) {
		size_t const num_frames = std::min(audio.size(), mono.size());
		for (size_t i = 0; i < num_frames; i++) {
			mono[i] = recorder->mode == AudioInputChannel::BALANCED ? (audio[i].l / 2) - (audio[i].r / 2) : audio[i].l;
		}
		take->meter.feed({mono.data(), num_frames});
		audio = audio.subspan(num_frames);
	}
}

void routine() {
	if (take == nullptr || finishing || sdRoutineLock || currentlyAccessingCard) {
		return;
	}
	bool const playing = playbackHandler.isEitherClockActive() && currentPlaybackMode == &session;
	if (!clipIsStillThere() || take->recorder->status != RecorderStatus::CAPTURING_DATA
	    || take->recorder->reachedMaxFileSize || (!playing && take->press_end == 0)) {
		abandon();
		return;
	}
	if (take->press_end != 0 && take->recorder->numSamplesCaptured >= take->press_end + kTail) {
		finishing = true;
		finish();
		finishing = false;
	}
}

void abandon() {
	if (take == nullptr) {
		return;
	}
	if (clipIsStillThere()) {
		take->clip->armedForRecording = true;
	}
	take->recorder->pointerHeldElsewhere = false; // Must come before abort()
	take->recorder->abort();
	display->displayPopup("Take dropped");
	forget();
}

} // namespace deluge::fork::looper
