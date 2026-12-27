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

#include "fork/song_notes_text.h"

#include <algorithm>
#include <cstring>

namespace deluge::fork::song_notes {

namespace {

/// Reads one UTF-8 character at `pos` and moves past it. A byte that starts no valid sequence is read as Latin-1.
char32_t nextCharacter(std::span<const char> text, size_t& pos) {
	auto byteAt = [&](size_t i) { return static_cast<uint8_t>(text[i]); };
	const uint8_t lead = byteAt(pos);
	int32_t extra = 0;
	char32_t character = lead;
	if (lead >= 0xC2 && lead <= 0xDF) {
		extra = 1;
		character = lead & 0x1F;
	}
	else if (lead >= 0xE0 && lead <= 0xEF) {
		extra = 2;
		character = lead & 0x0F;
	}
	else if (lead >= 0xF0 && lead <= 0xF4) {
		extra = 3;
		character = lead & 0x07;
	}
	for (int32_t i = 1; i <= extra; i++) {
		if (pos + i >= text.size() || (byteAt(pos + i) & 0xC0) != 0x80) {
			pos++;
			return lead;
		}
		character = (character << 6) | (byteAt(pos + i) & 0x3F);
	}
	pos += 1 + extra;
	return character;
}

/// Latin-1 letters from U+00C0 without their accents. A space stands for the ones handled apart.
constexpr std::string_view kLatin1Letters = "AAAAAA CEEEEIIIIDNOOOOOxOUUUUY  "
                                            "aaaaaa ceeeeiiiidnooooo/ouuuuy y";
static_assert(kLatin1Letters.size() == 0x40);

/// What to draw for a character: never longer than the character is in UTF-8.
std::string_view plain(char32_t character) {
	switch (character) {
	case 0xA0:   // no-break space
	case 0x202F: // narrow no-break space
	case 0x2009: // thin space
		return " ";
	case 0xAB:   // «
	case 0xBB:   // »
	case 0x201C: // “
	case 0x201D: // ”
	case 0x201E: // „
		return "\"";
	case 0xB4:   // ´
	case 0x2018: // ‘
	case 0x2019: // ’
		return "'";
	case 0xB0: // °
		return "o";
	case 0xB7:   // ·
	case 0x2010: // ‐
	case 0x2011: // non-breaking hyphen
	case 0x2013: // –
	case 0x2014: // —
	case 0x2022: // •
	case 0x2212: // −
		return "-";
	case 0xC6: // Æ
		return "AE";
	case 0xE6: // æ
		return "ae";
	case 0xDF: // ß
		return "ss";
	case 0x152: // Œ
		return "OE";
	case 0x153: // œ
		return "oe";
	case 0x2026: // …
		return "...";
	case 0x2190: // ←
		return "<-";
	case 0x2192: // →
		return "->";
	case 0x266D: // ♭
		return "b";
	case 0x266F: // ♯
		return "#";
	case 0xAD:   // soft hyphen
	case 0x200B: // zero-width space
	case 0xFE0F: // emoji style
	case 0xFEFF: // byte order mark
		return "";
	default:
		break;
	}
	if (character >= 0xC0 && character <= 0xFF && kLatin1Letters[character - 0xC0] != ' ') {
		return kLatin1Letters.substr(character - 0xC0, 1);
	}
	if (character >= 0x300 && character <= 0x36F) { // an accent on its own, after its letter: how macOS may write é
		return "";
	}
	return "?";
}

constexpr bool isBlank(char c) {
	return c == ' ';
}

std::string_view trimSpaces(std::string_view text) {
	while (!text.empty() && isBlank(text.front())) {
		text.remove_prefix(1);
	}
	while (!text.empty() && isBlank(text.back())) {
		text.remove_suffix(1);
	}
	return text;
}

/// Takes the first line off `rest`, without its line end.
std::string_view takeLine(std::string_view& rest) {
	const size_t end = rest.find('\n');
	const std::string_view line = rest.substr(0, end);
	rest = (end == std::string_view::npos) ? std::string_view{} : rest.substr(end + 1);
	return line;
}

/// Whether a line is a heading, and its name. A line with more brackets inside, e.g. chords "[Am] [F]", isn't one.
bool isHeading(std::string_view line, std::string_view& name) {
	line = trimSpaces(line);
	if (line.size() < 2 || line.front() != '[' || line.back() != ']') {
		return false;
	}
	name = line.substr(1, line.size() - 2);
	if (name.find_first_of("[]") != std::string_view::npos) {
		return false;
	}
	name = trimSpaces(name);
	return !name.empty();
}

constexpr char lower(char c) {
	return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c;
}

bool sameName(std::string_view a, std::string_view b) {
	return std::ranges::equal(a, b, [](char x, char y) { return lower(x) == lower(y); });
}

/// Without the blank lines before and after. The first line kept keeps its leading spaces.
std::string_view trimBlankLines(std::string_view text) {
	while (!text.empty()) {
		std::string_view rest = text;
		if (!trimSpaces(takeLine(rest)).empty()) {
			break;
		}
		text = rest;
	}
	while (!text.empty() && (isBlank(text.back()) || text.back() == '\n')) {
		text.remove_suffix(1);
	}
	return text;
}

/// The text from the start of `text` to the next heading, or to the end.
std::string_view upToHeading(std::string_view text) {
	std::string_view rest = text;
	while (!rest.empty()) {
		const size_t line_start = text.size() - rest.size();
		std::string_view name;
		if (isHeading(takeLine(rest), name)) {
			return trimBlankLines(text.substr(0, line_start));
		}
	}
	return trimBlankLines(text);
}

} // namespace

size_t toScreenText(std::span<char> text) {
	size_t out = 0;
	size_t pos = 0;
	while (pos < text.size()) {
		const size_t start = pos;
		const char32_t character = nextCharacter(text, pos);
		if (character == '\r') { // Windows ends lines with \r\n, old Macs with \r
			if (pos < text.size() && text[pos] == '\n') {
				pos++;
			}
			text[out++] = '\n';
		}
		else if (character == '\t') {
			text[out++] = ' ';
		}
		else if (character == '\n' || (character >= 0x20 && character < 0x7F)) {
			text[out++] = static_cast<char>(character);
		}
		else if (character >= 0xA0) {
			// Written over what was read, so cut to its length: in a Latin-1 file æ has one byte, and becomes 'a'.
			const std::string_view drawn = plain(character).substr(0, pos - start);
			std::ranges::copy(drawn, text.begin() + static_cast<std::ptrdiff_t>(out));
			out += drawn.size();
		}
		// Control characters are dropped.
	}
	return out;
}

std::string_view findNote(std::string_view text, std::string_view name) {
	name = trimSpaces(name);
	std::string_view rest = text;
	while (!rest.empty()) {
		std::string_view heading;
		if (isHeading(takeLine(rest), heading) && sameName(heading, name)) {
			return upToHeading(rest);
		}
	}
	return {};
}

std::string_view songNote(std::string_view text) {
	return upToHeading(text);
}

int32_t wrap(std::string_view note, int32_t columns, int32_t first_line, std::span<std::string_view> lines) {
	const auto width = static_cast<size_t>(std::max<int32_t>(columns, 1));
	int32_t count = 0;
	auto emit = [&](std::string_view line) {
		while (!line.empty() && isBlank(line.back())) {
			line.remove_suffix(1);
		}
		const int32_t slot = count - first_line;
		if (slot >= 0 && slot < static_cast<int32_t>(lines.size())) {
			lines[slot] = line;
		}
		count++;
	};

	while (!note.empty()) {
		std::string_view line = takeLine(note);
		while (!line.empty() && isBlank(line.back())) {
			line.remove_suffix(1);
		}
		while (line.size() > width) {
			// The last space that leaves at most `width` characters before it, but not one of the line's leading
			// spaces.
			size_t cut = line.rfind(' ', width);
			if (cut == std::string_view::npos || trimSpaces(line.substr(0, cut)).empty()) {
				emit(line.substr(0, width)); // a word longer than the screen
				line.remove_prefix(width);
				continue;
			}
			emit(line.substr(0, cut));
			line.remove_prefix(cut);
			while (!line.empty() && isBlank(line.front())) {
				line.remove_prefix(1);
			}
		}
		emit(line);
	}
	return count;
}

Page makePage(std::string_view title, std::string_view note, int32_t first_line) {
	Page page;
	const int32_t total = wrap(note, kColumns, 0, {});
	page.first_line = std::clamp<int32_t>(first_line, 0, std::max<int32_t>(total - kBodyLines, 0));
	wrap(note, kColumns, page.first_line, page.lines);

	page.header.fill(' ');
	page.header.back() = '\0';
	size_t room = kColumns;
	if (total > kBodyLines) {
		// Written from the right: total, '/', last line shown.
		auto put_number = [&](int32_t number) {
			do {
				page.header[--room] = static_cast<char>('0' + number % 10);
				number /= 10;
			} while (number > 0);
		};
		put_number(total);
		page.header[--room] = '/';
		put_number(page.first_line + kBodyLines);
		room--; // a space before it
	}
	std::ranges::copy(title.substr(0, room), page.header.begin());
	return page;
}

} // namespace deluge::fork::song_notes
