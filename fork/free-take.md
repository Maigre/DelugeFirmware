# The free take

A loop from a source that knows nothing of the song's tempo (a drummer, an old synth, a voice), caught while the song
plays. The Deluge finds where the loop really starts and ends, counts its bars and stretches it to them, pitch kept.

## On the Deluge

1. An audio track that records an input: line, mic or USB. Its clip is empty, stopped and armed for recording, as a new
   clip is. The song plays in song view (grid or rows) and Record is on.
2. **Shift + press** the clip's pad where the loop starts. The pad turns red.
3. **Press it again** where the loop ends. Shift or not makes no difference.
4. The screen says how many bars it is, and the clip comes in on the next bar.

- Each press may be off by 150 ms either way: it goes to the nearest attack. With none nearby (a pad, a held voice) it
  stays where it was.
- The recording goes on for a fifth of a second after the second press, to hear the attack it was meant for. So a press
  that close to a bar line brings the loop in one bar later.
- Stopping the song before the second press drops the take. After it, the loop is kept, stopped.
- Undo empties the clip again.
- Without Shift, a press records to the grid as it always has.
- While another clip is soloed the loop doesn't start by itself.
- For the first fifth of a second after Record is switched on, and always on a USB input, a late first press is only
  made up for by 40 ms or so.
- Attacks are looked for in the first two minutes of a take.

## The code

`src/deluge/fork/free_take.*` decides (attacks, trim, bars; no Deluge needed) and `src/deluge/fork/looper.*` does it on
the machine. Called from `session_view.cpp` and `view.cpp` (pads and their colour), `audio_engine.cpp` (the sound),
`playback_handler.cpp` (the end of a take) and `audio_file_manager.cpp` (another song is loaded). Tests:
`tests/unit/free_take_tests.cpp` and `tests/unit/instruments/looper_tests.cpp`.
