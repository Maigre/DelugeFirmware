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

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

/// The text half of a song's notes: what a note file means and how it is cut for the screen. Nothing here touches the
/// card, the screen or the song, so it is tested on a computer (tests/unit/song_notes_text_tests.cpp).
///
/// A note file is plain text. A line holding only `[a name]` starts the note of that section or clip, up to the next
/// such line; what comes before the first one is the song's own note.
namespace deluge::fork::song_notes {

/// The screen, in characters of the 7-pixel font at a fixed pitch, so that chords typed above words stay above them.
constexpr int32_t kColumns = 21;
/// Lines of note under the header line.
constexpr int32_t kBodyLines = 4;

/// Turns text as typed on a computer into what the Deluge's font can draw, in place (it never grows): accents dropped,
/// typographic quotes and dashes made plain, line ends made '\n'. Takes UTF-8, and Latin-1 where it isn't valid UTF-8.
/// @return the new length
size_t toScreenText(std::span<char> text);

/// The note under `[name]`, without the blank lines around it: any case, spaces around the name ignored, the first one
/// if several. Empty if there is none. Both arguments are screen text.
[[nodiscard]] std::string_view findNote(std::string_view text, std::string_view name);

/// The song's own note: what comes before the first heading.
[[nodiscard]] std::string_view songNote(std::string_view text);

/// Cuts a note into lines of at most `columns` characters, between words where it can. Spaces at the start of a typed
/// line and blank lines are kept.
/// @param first_line the line that goes in lines[0]
/// @return how many lines the whole note takes
int32_t wrap(std::string_view note, int32_t columns, int32_t first_line, std::span<std::string_view> lines);

/// One screenful.
struct Page {
	/// The title, cut if need be, and at its right "last line shown/lines in all" if the note is longer than the
	/// screen.
	std::array<char, kColumns + 1> header{};
	std::array<std::string_view, kBodyLines> lines{};
	/// The line actually at the top: the one asked for, held within the note.
	int32_t first_line = 0;
};

[[nodiscard]] Page makePage(std::string_view title, std::string_view note, int32_t first_line);

} // namespace deluge::fork::song_notes
