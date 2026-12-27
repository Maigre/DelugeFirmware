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

#include "dsp/stereo_sample.h"
#include <span>

class Clip;
class SampleRecorder;

/// The free take on the machine: a loop from a source that knows nothing of the song's tempo, caught while the song
/// plays. With Record on, Shift + press on an empty audio clip that is armed for recording starts it, and the next
/// press on that pad ends it, both there and then rather than on the grid. free_take.h then says where the loop is and
/// how many bars, and the clip comes in on the next bar, stretched to them with its pitch kept.
///
/// The clip stays stopped and empty until then: the take has a recorder of its own, so none of the firmware's recording
/// to the grid is involved. Only for a clip that records an input (line, mic, USB): the Deluge's own sounds are in
/// time.
namespace deluge::fork::looper {

/// A clip's launch pad went down. True if the press was the take's, and must do nothing else.
bool padPressed(Clip* clip, bool shift);

/// The tempo knob was turned. True if a clip with a recording is held in song view, whose number of bars it has then
/// changed instead of the song's tempo. The loop is stretched to them where it is, without starting again.
bool tempoTurned(int32_t offset);

/// The ◄► knob was turned while pressed. True if a clip with a recording is held in song view: it now plays that many
/// ticks later, or earlier if negative, without starting again, as far as there is sound recorded around the loop.
bool slipTurned(int32_t offset);

/// For the pads: whether this clip is the one being recorded.
bool isTaking(Clip const* clip);

/// Audio engine: the inputs' read position has moved on.
void inputAdvanced();
/// Audio engine: `recorder` was just given this audio.
void fed(SampleRecorder const* recorder, std::span<StereoSample const> audio);

/// Regularly, outside the audio engine: ends the take once what follows the second press is in.
void routine();

/// Drops the take, if there is one. Must be called before the samples recorded for a song are thrown away with it.
void abandon();

} // namespace deluge::fork::looper
