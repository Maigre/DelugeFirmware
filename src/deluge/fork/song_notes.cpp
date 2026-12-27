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
#include "fork/song_notes.h"

#include "definitions_cxx.hpp"
#include "gui/ui/ui.h"
#include "gui/views/session_view.h"
#include "hid/display/display.h"
#include "hid/display/oled.h"
#include "hid/matrix/matrix_driver.h"
#include "memory/general_memory_allocator.h"
#include "model/clip/clip.h"
#include "model/output.h"
#include "model/song/song.h"
#include "storage/storage_manager.h"
#include "util/d_string.h"
#include "util/functions.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

extern XMLDeserializer smDeserializer;

namespace deluge::fork::song_notes {

namespace {

/// Longer files are cut here. About eight hundred full lines on the screen.
constexpr size_t kMaxFileSize = 16384;

/// A name as it is on the unit, made comparable with the note file and drawable.
template <size_t N>
std::string_view screenName(std::array<char, N>& buffer, char const* name) {
	const size_t length = std::min(std::strlen(name), N);
	std::copy_n(name, length, buffer.begin());
	return {buffer.data(), toScreenText(std::span{buffer.data(), length})};
}

} // namespace

SongNotes songNotes;

static_assert(SongNotes::kPadX == kDisplayWidth + 1);
static_assert(SongNotes::kPadY == static_cast<int32_t>(GridMode::Unassigned5));

void SongNotes::load(Song const* song, char const* dir, char const* file_name) {
	String path;
	if (path.set(dir) != Error::NONE || path.concatenate("/") != Error::NONE
	    || path.concatenate(file_name) != Error::NONE || path.concatenate(".TXT") != Error::NONE) {
		return;
	}
	if (f_open(&smDeserializer.readFIL, path.get(), FA_READ) != FR_OK) {
		return;
	}
	UINT length = 0;
	const FRESULT result = f_read(&smDeserializer.readFIL, smDeserializer.fileClusterBuffer, kMaxFileSize, &length);
	f_close(&smDeserializer.readFIL);
	if (result == FR_OK) {
		set(song, std::span{smDeserializer.fileClusterBuffer, length});
	}
}

void SongNotes::set(Song const* song, std::span<char> typed) {
	songDestroyed(song); // if it had some
	auto* slot = std::ranges::find(loaded_, nullptr, &Loaded::song);
	const size_t length = toScreenText(typed);
	if (slot == loaded_.end() || length == 0) {
		return;
	}
	auto* text = static_cast<char*>(GeneralMemoryAllocator::get().allocLowSpeed(length));
	if (text == nullptr) {
		return; // a song short of memory plays without its notes
	}
	std::copy_n(typed.begin(), length, text);
	*slot = {.song = song, .text = text, .length = length};
}

void SongNotes::songDestroyed(Song const* song) {
	for (Loaded& loaded : loaded_) {
		if (loaded.song == song && loaded.text != nullptr) {
			note_ = {}; // it may be in the text about to go
			delugeDealloc(loaded.text);
			loaded = {};
		}
	}
}

bool SongNotes::has(Song const* song) const {
	return song != nullptr && std::ranges::find(loaded_, song, &Loaded::song) != loaded_.end();
}

std::string_view SongNotes::text() const {
	for (Loaded const& loaded : loaded_) {
		if (loaded.text != nullptr && loaded.song == currentSong) {
			return {loaded.text, loaded.length};
		}
	}
	return {};
}

bool SongNotes::available() {
	return display->haveOLED() && currentSong != nullptr
	       && currentSong->sessionLayout == SessionLayoutType::SessionLayoutTypeGrid && getCurrentUI() == &sessionView;
}

bool SongNotes::isOpen() const {
	return open_ && available() && matrixDriver.isPadPressed(kPadX, kPadY);
}

bool SongNotes::takesPad(int32_t x, int32_t y, bool on) {
	const uint32_t bit = 1u << x;
	const bool notes_pad = (x == kPadX && y == kPadY);
	if (!on) {
		const bool taken = (taken_[y] & bit) != 0;
		taken_[y] &= ~bit;
		if (notes_pad) {
			open_ = false;
		}
		return taken;
	}
	if (notes_pad && available()) {
		open_ = true;
	}
	else if (!isOpen()) {
		taken_[y] &= ~bit;
		return false;
	}
	taken_[y] |= bit;
	return true;
}

void SongNotes::show(std::string_view title, std::string_view note) {
	const size_t length = std::min(title.size(), title_.size() - 1);
	std::copy_n(title.begin(), length, title_.begin());
	title_[length] = '\0';
	note_ = note;
	first_line_ = 0;
}

/// Shows message_ in place of a note.
void SongNotes::showMessage(std::string_view title) {
	message_.back() = '\0';
	show(title, message_.data());
}

void SongNotes::showSong() {
	std::array<char, 40> buffer{};
	const std::string_view name = screenName(buffer, currentSong->name.get());
	const std::string_view title = name.empty() ? "UNSAVED" : name;
	if (const std::string_view note = songNote(text()); !note.empty()) {
		show(title, note);
	}
	else if (has(currentSong)) {
		snprintf(message_.data(), message_.size(), "Press a clip or a section to read its note");
		showMessage(title);
	}
	else {
		snprintf(message_.data(), message_.size(),
		         "No notes. They go in a text file beside the song, with its name: %.40s.TXT",
		         name.empty() ? "SONG" : currentSong->name.get());
		showMessage(title);
	}
}

void SongNotes::showSection(int32_t section) {
	if (section < 0) {
		return;
	}
	// Numbered from the top of the grid, as in the firmware's own menus.
	std::array<char, 16> name{};
	snprintf(name.data(), name.size(), "Section %d", static_cast<int>(section + 1));
	if (const std::string_view note = findNote(text(), name.data()); !note.empty()) {
		show(name.data(), note);
		return;
	}
	snprintf(message_.data(), message_.size(), "No note under [%s]", name.data());
	showMessage(name.data());
}

void SongNotes::showClip(Clip const* clip) {
	if (clip == nullptr) {
		return;
	}
	std::array<char, 40> clip_buffer{};
	std::array<char, 40> track_buffer{};
	const std::string_view clip_name = screenName(clip_buffer, clip->name.get());
	const std::string_view track_name = screenName(track_buffer, clip->output->name.get());
	// A clip without a name, or without a note of its own, shows its track's.
	for (const std::string_view name : {clip_name, track_name}) {
		if (const std::string_view note = findNote(text(), name); !name.empty() && !note.empty()) {
			show(name, note);
			return;
		}
	}
	const std::string_view name = clip_name.empty() ? track_name : clip_name;
	if (name.empty()) {
		snprintf(message_.data(), message_.size(), "This clip has no name to look its note up by");
		showMessage("NO NAME");
		return;
	}
	snprintf(message_.data(), message_.size(), "No note under [%.*s]", static_cast<int>(name.size()), name.data());
	showMessage(name);
}

void SongNotes::scroll(int32_t offset) {
	first_line_ = makePage({}, note_, first_line_ + offset).first_line;
}

void SongNotes::render(hid::display::oled_canvas::Canvas& canvas) const {
	// The visible rows are 5 to 47: a header line, a rule under it, then four lines 9 pixels apart, the last one down
	// to the bottom edge.
	constexpr int32_t kTextHeight = 8;
	constexpr int32_t kRuleY = OLED_MAIN_TOPMOST_PIXEL + 7;
	constexpr int32_t kFirstLineY = OLED_MAIN_TOPMOST_PIXEL + 9;
	static_assert(kFirstLineY + (kBodyLines - 1) * kTextSpacingY + 7 <= OLED_MAIN_HEIGHT_PIXELS);
	static_assert(kColumns * kTextSpacingX <= OLED_MAIN_WIDTH_PIXELS);

	hid::display::OLED::clearMainImage();
	auto draw = [&](std::string_view line, int32_t y) {
		canvas.drawString(line, 0, y, kTextSpacingX, kTextHeight, 0, OLED_MAIN_WIDTH_PIXELS, true);
	};
	const Page shown = page();
	draw(shown.header.data(), OLED_MAIN_TOPMOST_PIXEL);
	canvas.drawHorizontalLine(kRuleY, 0, OLED_MAIN_WIDTH_PIXELS - 1);
	for (int32_t i = 0; i < kBodyLines; i++) {
		draw(shown.lines[i], kFirstLineY + i * kTextSpacingY);
	}
	hid::display::OLED::markChanged();
}

} // namespace deluge::fork::song_notes
