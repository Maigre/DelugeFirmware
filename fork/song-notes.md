# Notes on the screen

Your own notes for a song, read on the Deluge's screen while you play. Only in grid view, only on a Deluge with the
OLED screen.

## The file

A plain text file beside the song, with the song's name: `SONGS/My song.XML` has its notes in `SONGS/My song.TXT`.

```
Capo 2. Start with the lamp off.

[Section 1]
Wait for the drums, then four bars.

[Bass A]
Filter closed, open it slowly.
Am      F       C
```

- What comes before the first `[...]` line is the song's own note.
- `[Section 1]` is the top row of the grid, `[Section 2]` the one under it, and so on. The number is the row's: a section
  moved to another row takes that row's note.
- `[Bass A]` is a clip's name. A clip with no name, or no note of its own, shows the note under its track's name.
  Capitals don't matter. If a name comes twice, the first one counts.
- The screen shows 21 characters a line and 4 lines at a time, all in capitals, every character as wide as the next, so
  chords typed above words stay above them. Accents are dropped (é shows as E).
- The file is read once, when the song loads. After changing it, load the song again. 16 KB at most; the rest is cut.
- Saving the song under another name does not copy the file.

## On the Deluge

The notes pad is the third from the top of the last column, under green and blue. It is lit yellow when the song has notes.

- Hold it: the song's own note.
- Still holding it, press a clip or a section: its note, which stays when you let go of that pad. Nothing launches: as
  long as the notes pad is held, every other pad only shows notes.
- Turn the select knob to scroll. `4/12` at the top right: line 4 of 12 is the last one on the screen.
- Let go of the notes pad: back to the grid.

## The code

`src/deluge/fork/song_notes_text.*` (the file's meaning and the layout, no Deluge needed) and `src/deluge/fork/song_notes.*`
(card, pad, screen). Called from `session_view.cpp`, `load_song_ui.cpp` and the destructor in `song.cpp`. Tests:
`tests/unit/song_notes_text_tests.cpp` and `tests/unit/instruments/song_notes_tests.cpp`.
