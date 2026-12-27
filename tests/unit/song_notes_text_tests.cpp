#include "CppUTest/TestHarness.h"
#include "fork/song_notes_text.h"

#include <string>
#include <vector>

using namespace deluge::fork::song_notes;

namespace {

std::string screen(std::string text) {
	text.resize(toScreenText(text));
	return text;
}

std::vector<std::string> wrapped(std::string_view note, int32_t columns = kColumns) {
	std::vector<std::string_view> lines(wrap(note, columns, 0, {}));
	wrap(note, columns, 0, lines);
	return {lines.begin(), lines.end()};
}

void checkLines(std::vector<std::string> const& expected, std::vector<std::string> const& actual) {
	CHECK_EQUAL(expected.size(), actual.size());
	for (size_t i = 0; i < expected.size(); i++) {
		STRCMP_EQUAL(expected[i].c_str(), actual[i].c_str());
	}
}

void checkText(std::string_view expected, std::string_view actual) {
	STRCMP_EQUAL(std::string(expected).c_str(), std::string(actual).c_str());
}

constexpr std::string_view kFile = "Capo 2, in E minor\n"
                                   "\n"
                                   "[Section 1]\n"
                                   "\n"
                                   "Wait for the drums\n"
                                   "  then four bars\n"
                                   "\n"
                                   "[ Bass A ]\n"
                                   "Filter closed\n"
                                   "[Section 12]\n"
                                   "[Am] [F] twice\n"
                                   "[Am] [F]\n"
                                   "[Empty]\n"
                                   "\n"
                                   "[Bass A]\n"
                                   "never read\n";

} // namespace

TEST_GROUP(SongNotesText){};

TEST(SongNotesText, AccentsAndTypographyBecomePlain) {
	checkText("Entree a la 3eme, coeur \"doux\" - l'ete... NOEL",
	          screen("Entrée à la 3ème, cœur «doux» – l’été… NOËL"));
	checkText("F# Bb Cafe", screen("F♯ B♭ Cafe\u0301"));
	checkText("a?b", screen("a\U0001F3B8b"));
}

TEST(SongNotesText, LatinOneFilesReadToo) {
	checkText("Entree a gauche", screen("Entr\xE9"
	                                    "e \xE0 gauche"));
	// Never writes past what it has read, even where one byte would become two letters.
	checkText("caaaaa", screen("c\xE6\xE6\xE6\xE6\xE6"));
	// A character cut off at the end of a file cut to size.
	checkText("abA", screen("ab\xC3"));
}

TEST(SongNotesText, LineEndsAndControls) {
	checkText("a\nb\nc\n\nd e", screen("\uFEFFa\r\nb\rc\n\nd\te\x01\x7F"));
	checkText("", screen(""));
}

TEST(SongNotesText, FindsANoteByName) {
	checkText("Wait for the drums\n  then four bars", findNote(kFile, "Section 1"));
	checkText("Filter closed", findNote(kFile, "BASS a"));
	checkText("Filter closed", findNote(kFile, " bass a "));
	checkText("", findNote(kFile, "Empty"));
	checkText("", findNote(kFile, "Section 2"));
	checkText("", findNote(kFile, "Section"));
	checkText("", findNote(kFile, ""));
	checkText("", findNote("", "Bass A"));
}

TEST(SongNotesText, ALineOfChordsIsNoHeading) {
	checkText("[Am] [F] twice\n[Am] [F]", findNote(kFile, "Section 12"));
}

TEST(SongNotesText, TheSongsOwnNoteComesFirst) {
	checkText("Capo 2, in E minor", songNote(kFile));
	checkText("", songNote("[Bass]\nlow\n"));
	checkText("only this", songNote("\n\nonly this\n\n"));
}

TEST(SongNotesText, WrapsBetweenWords) {
	checkLines({"Wait for the drums,", "then come in with the", "filter closed"},
	           wrapped("Wait for the drums, then come in with the filter closed"));
	checkLines({"exactly twenty-one ch", "a"}, wrapped("exactly twenty-one ch a"));
	checkLines({"abcde", "fgh", "ij"}, wrapped("abcdefgh ij", 5));
	checkLines({}, wrapped(""));
}

TEST(SongNotesText, KeepsLeadingSpacesAndBlankLines) {
	checkLines({"Am      F", "  hold on", "", "end"}, wrapped("Am      F\n  hold on   \n\nend"));
	// Leading spaces are never a place to cut: that would leave an empty line.
	checkLines({"   ab", "cdef"}, wrapped("   abcdef", 5));
}

TEST(SongNotesText, APageScrollsWithinTheNote) {
	const std::string_view note = "1\n2\n3\n4\n5\n6";
	Page page = makePage("Bass A", note, 0);
	STRCMP_EQUAL("Bass A            4/6", page.header.data());
	checkText("1", page.lines[0]);
	checkText("4", page.lines[3]);

	page = makePage("Bass A", note, 9);
	CHECK_EQUAL(2, page.first_line);
	STRCMP_EQUAL("Bass A            6/6", page.header.data());
	checkText("6", page.lines[3]);

	CHECK_EQUAL(0, makePage("Bass A", note, -3).first_line);
}

TEST(SongNotesText, AShortNoteHasNoCounterAndALongTitleIsCut) {
	Page page = makePage("A name of thirty characters or so", "one\ntwo", 1);
	CHECK_EQUAL(0, page.first_line);
	STRCMP_EQUAL("A name of thirty char", page.header.data());
	checkText("two", page.lines[1]);
	checkText("", page.lines[2]);

	page = makePage("A name of thirty characters or so", "1\n2\n3\n4\n5\n6\n7\n8\n9\n10", 0);
	STRCMP_EQUAL("A name of thirty 4/10", page.header.data());
}
