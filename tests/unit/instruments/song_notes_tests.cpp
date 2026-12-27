// Fork: a song's notes in grid view (fork/song_notes.h). Holding the notes pad, a clip or a section shows its note and
// nothing launches.
#include "CppUTest/TestHarness.h"
#include "firmware_host.h"
#include "fork/song_notes.h"
#include "gui/ui/ui.h"
#include "gui/views/session_view.h"
#include "hid/matrix/matrix_driver.h"
#include "instruments.h"
#include "model/clip/clip.h"
#include "model/song/song.h"
#include "playback/mode/session.h"
#include "storage/flash_storage.h"
#include <span>
#include <string>
#include <string_view>

using deluge::fork::song_notes::SongNotes;
using deluge::fork::song_notes::songNotes;

namespace {

constexpr int32_t kSections = kDisplayWidth;

// The song in grid view, in its launching (green) mode, playing. Its clips are in section 0, the top row.
class NotesGrid {
public:
	explicit NotesGrid(std::string notes) : playing_(*world.song) {
		world.song->sessionLayout = SessionLayoutType::SessionLayoutTypeGrid;
		world.synth_clip->name.set("Lead");
		world.synth_clip->section = 0;
		setRootUILowLevel(&deluge::gui::sessionView);
		tap(kDisplayWidth + 1, GridMode::GREEN);
		songNotes.set(world.song, notes);
	}
	~NotesGrid() {
		// So that no pad stays down for the next test.
		for (int32_t x = 0; x < kDisplayWidth + kSideBarWidth; x++) {
			for (int32_t y = 0; y < kDisplayHeight; y++) {
				if (matrixDriver.isPadPressed(x, y)) {
					release(x, y);
				}
			}
		}
		tap(kDisplayWidth + 1, GridMode::BLUE); // the grid's mode as it was
		session.cancelAllLaunchScheduling();    // the session outlives the song
		firmware_host::showNoUI();
	}
	NotesGrid(const NotesGrid&) = delete;
	NotesGrid& operator=(const NotesGrid&) = delete;

	static void press(int32_t x, int32_t y) { matrixDriver.padAction(x, y, 1); }
	static void release(int32_t x, int32_t y) { matrixDriver.padAction(x, y, 0); }
	static void tap(int32_t x, int32_t y) {
		press(x, y);
		release(x, y);
	}
	static void holdNotes() { press(SongNotes::kPadX, SongNotes::kPadY); }
	static void letGoOfNotes() { release(SongNotes::kPadX, SongNotes::kPadY); }

	// The pad of the synth's clip.
	[[nodiscard]] int32_t clipX() const {
		for (int32_t x = 0; x < kDisplayWidth; x++) {
			if (deluge::gui::sessionView.getOutputFromPad(x, kTop) == world.synth) {
				return x;
			}
		}
		FAIL("the synth has no column");
		return 0;
	}
	// Anything about to launch, stop or be soloed, or any clip switched.
	[[nodiscard]] bool untouched() const {
		return world.synth_clip->armState == ArmState::OFF && world.kit_clip->armState == ArmState::OFF
		       && world.audio_clip->armState == ArmState::OFF && world.synth_clip->activeIfNoSolo == was_active_
		       && session.launchEventAtSwungTickCount == 0 && currentUIMode == UI_MODE_NONE;
	}
	static std::string title() {
		std::string header = songNotes.page().header.data();
		header.erase(header.find_last_not_of(' ') + 1);
		return header;
	}
	static std::string line(int32_t i) { return std::string(songNotes.page().lines[i]); }

	static constexpr int32_t kTop = kDisplayHeight - 1;
	Instruments world;

private:
	firmware_host::Playing playing_;
	bool was_active_ = world.synth_clip->activeIfNoSolo;
};

constexpr char const* kNotes = "Capo 2\n[Section 1]\nIntro\n[Section 3]\nBridge\n[Lead]\n1\n2\n3\n4\n5\n6\n";

} // namespace

TEST_GROUP(SongNotes){};

TEST(SongNotes, AClipShowsItsNoteAndDoesNotLaunch) {
	NotesGrid grid(kNotes);
	grid.holdNotes();
	CHECK_TRUE(songNotes.isOpen());
	STRCMP_EQUAL("Capo 2", grid.line(0).c_str());

	grid.tap(grid.clipX(), grid.kTop);
	STRCMP_EQUAL("Lead              4/6", grid.title().c_str());
	STRCMP_EQUAL("1", grid.line(0).c_str());
	CHECK_TRUE(grid.untouched());

	grid.letGoOfNotes();
	CHECK_FALSE(songNotes.isOpen());
	CHECK_TRUE(grid.untouched());
}

// What the test above would see if the notes pad let the press through.
TEST(SongNotes, WithoutTheNotesPadTheSameTapActs) {
	NotesGrid grid(kNotes);
	grid.tap(grid.clipX(), grid.kTop);
	CHECK_FALSE(grid.untouched());
}

TEST(SongNotes, ASectionShowsItsNoteAndDoesNotLaunch) {
	NotesGrid grid(kNotes);
	grid.holdNotes();
	grid.tap(kSections, grid.kTop);
	STRCMP_EQUAL("Section 1", grid.title().c_str());
	STRCMP_EQUAL("Intro", grid.line(0).c_str());
	grid.tap(kSections, grid.kTop - 2);
	STRCMP_EQUAL("Bridge", grid.line(0).c_str());
	grid.tap(kSections, grid.kTop - 1);
	STRCMP_EQUAL("No note under", grid.line(0).c_str());
	CHECK_TRUE(grid.untouched());
}

TEST(SongNotes, TheSelectKnobScrolls) {
	NotesGrid grid(kNotes);
	grid.holdNotes();
	grid.tap(grid.clipX(), grid.kTop);
	deluge::gui::sessionView.selectEncoderAction(1);
	STRCMP_EQUAL("2", grid.line(0).c_str());
	deluge::gui::sessionView.selectEncoderAction(5);
	STRCMP_EQUAL("6", grid.line(3).c_str());
	deluge::gui::sessionView.selectEncoderAction(-1);
	STRCMP_EQUAL("2", grid.line(0).c_str());
}

TEST(SongNotes, LettingGoInAnyOrderLaunchesNothing) {
	NotesGrid grid(kNotes);
	const int32_t x = grid.clipX();
	// The notes pad first.
	grid.holdNotes();
	grid.press(x, grid.kTop);
	grid.letGoOfNotes();
	grid.release(x, grid.kTop);
	CHECK_TRUE(grid.untouched());

	// A section too.
	grid.holdNotes();
	grid.press(kSections, grid.kTop);
	grid.letGoOfNotes();
	grid.release(kSections, grid.kTop);
	CHECK_TRUE(grid.untouched());

	// The next press is the grid's again.
	grid.tap(x, grid.kTop);
	CHECK_FALSE(grid.untouched());
}

TEST(SongNotes, AClipAlreadyHeldIsLetGoOf) {
	const bool green_selection = FlashStorage::gridAllowGreenSelection;
	FlashStorage::gridAllowGreenSelection = true; // launches on release
	{
		NotesGrid grid(kNotes);
		const int32_t x = grid.clipX();
		grid.press(x, grid.kTop);
		CHECK_EQUAL(UI_MODE_CLIP_PRESSED_IN_SONG_VIEW, currentUIMode);
		grid.holdNotes();
		grid.release(x, grid.kTop);
		CHECK_TRUE(grid.untouched());
	}
	FlashStorage::gridAllowGreenSelection = green_selection;
}

TEST(SongNotes, AClipWithoutANoteShowsItsTracks) {
	NotesGrid grid("[Moog]\nOctave down\n");
	grid.world.synth->name.set("Moog");
	grid.holdNotes();
	grid.tap(grid.clipX(), grid.kTop);
	STRCMP_EQUAL("Moog", grid.title().c_str());
	STRCMP_EQUAL("Octave down", grid.line(0).c_str());
}

TEST(SongNotes, ASongWithoutNotesSaysSo) {
	NotesGrid grid("");
	CHECK_FALSE(songNotes.has(grid.world.song));
	grid.holdNotes();
	STRCMP_EQUAL("No notes. They go in", grid.line(0).c_str());
	grid.tap(grid.clipX(), grid.kTop);
	CHECK_TRUE(grid.untouched());
}

// The next song's notes are read while the current one plays, and go with their song.
TEST(SongNotes, EachSongKeepsItsOwn) {
	NotesGrid grid(kNotes);
	const auto* next = reinterpret_cast<Song const*>(&grid); // only ever compared
	std::string notes = "Next";
	songNotes.set(next, notes);
	CHECK_TRUE(songNotes.has(next));
	grid.holdNotes();
	STRCMP_EQUAL("Capo 2", grid.line(0).c_str());

	songNotes.songDestroyed(grid.world.song);
	CHECK_FALSE(songNotes.has(grid.world.song));
	STRCMP_EQUAL("", grid.line(0).c_str());
	CHECK_TRUE(songNotes.has(next));
	songNotes.songDestroyed(next);
}
