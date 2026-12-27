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
#pragma once

#include "fork/song_notes_text.h"
#include "hid/display/oled_canvas/canvas.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

class Clip;
class Song;

namespace deluge::fork::song_notes {

/// A song's notes on the screen. They come from a text file beside the song, SONGS/<song>.TXT, read once when the song
/// is loaded. In grid view, holding the notes pad shows the song's own note; pressing a clip or a section meanwhile
/// shows that one's, and the select knob scrolls. While the pad is held no other pad does anything but show a note.
///
/// SessionView calls this from a few marked places; everything else is here. OLED only.
class SongNotes {
public:
	/// The notes pad: 18th column, third from the top. Upstream has nothing there (GridMode::Unassigned5).
	static constexpr int32_t kPadX = 17;
	static constexpr int32_t kPadY = 5;

	/// Reads the notes of a song that is being loaded, from `dir`/`file_name`.TXT. No file is not an error. Call while
	/// no other file is being read: it borrows the song reader's file and buffer.
	void load(Song const* song, char const* dir, char const* file_name);
	/// Keeps notes as typed for a song; `typed` is changed in place. load() without the card.
	void set(Song const* song, std::span<char> typed);
	/// Forgets a song's notes. The Song's destructor calls it.
	void songDestroyed(Song const* song);
	[[nodiscard]] bool has(Song const* song) const;

	/// Whether a pad press or release belongs to the notes and must do nothing else. A release does if its press did,
	/// even if the notes pad was let go first.
	bool takesPad(int32_t x, int32_t y, bool on);
	/// Whether notes are on the screen: the notes pad was pressed in grid view, and both are still so.
	[[nodiscard]] bool isOpen() const;

	void showSong();
	void showSection(int32_t section);
	void showClip(Clip const* clip);
	void scroll(int32_t offset);
	/// What is on the screen.
	[[nodiscard]] Page page() const { return makePage(title_.data(), note_, first_line_); }
	void render(hid::display::oled_canvas::Canvas& canvas) const;

private:
	/// Two, as the next song loads while the current one plays.
	struct Loaded {
		Song const* song = nullptr;
		char* text = nullptr;
		size_t length = 0;
	};

	[[nodiscard]] static bool available();
	[[nodiscard]] std::string_view text() const;
	void show(std::string_view title, std::string_view note);
	void showMessage(std::string_view title);

	std::array<Loaded, 2> loaded_{};
	/// Pads whose release is ours, one bit per column.
	std::array<uint32_t, 8> taken_{};
	bool open_ = false;

	std::array<char, 40> title_{};
	/// What to say when there is no note to show.
	std::array<char, 160> message_{};
	std::string_view note_;
	int32_t first_line_ = 0;
};

extern SongNotes songNotes;

} // namespace deluge::fork::song_notes
