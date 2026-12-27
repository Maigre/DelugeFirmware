# The free take

A loop from a source that knows nothing of the song's tempo (a drummer, an old synth, a voice), caught while the song
plays. The Deluge finds where the loop really starts and ends, counts its bars and stretches it to them, pitch kept.

## On the Deluge

1. An audio track that records an input: line, mic or USB. Its clip is empty, stopped and armed for recording, as a new
   clip is. The song plays in song view (grid or rows) and Record is on.
2. **Shift + press** the clip's pad where the loop starts. The pad turns red.
3. **Press it again** where the loop ends. Shift or not makes no difference.
4. The screen says how many bars it is, and the clip comes in on the next bar.

Then, in song view, with the clip's pad held (this works on any audio clip that has a recording, playing or not):

- **Turn the tempo knob** to correct the number of bars: 1/4, 1/2, 1, 2, 3... The song's tempo doesn't change.
- **Press ◄► and turn it** to slip the loop, one tick a step (a 96th of a beat, 5 ms at 120), right for later. The
  screen says how far it has gone. There is sound for about 35 ticks each way at 120, less if the press was late.

Neither starts the loop again: a stretched one moves over at its next splice, a quarter of a second at most. One that is
already at the song's tempo plays unstretched, and fades out and in again very briefly. Letting go of the pad doesn't
launch or stop the clip. Undo takes back either.

About the take:

- Each press may be off by 150 ms either way: it goes to the nearest attack. With none nearby (a pad, a held voice) it
  stays where it was.
- The recording goes on for a fifth of a second after the second press, to hear the attack it was meant for. So a press
  that close to a bar line brings the loop in one bar later.
- Stopping the song before the second press drops the take. After it, the loop is kept, stopped.
- Undo empties the clip again.
- While the notes pad is held (`song-notes.md`) the clip's pad only shows its note: let go of the notes pad before the press
  that ends the take.
- Without Shift, a press records to the grid as it always has.
- While another clip is soloed the loop doesn't start by itself.
- For the first fifth of a second after Record is switched on, and always on a USB input, a late first press is only
  made up for by 40 ms or so.
- Attacks are looked for in the first two minutes of a take.

## The code

`src/deluge/fork/free_take.*` decides (attacks, trim, bars; no Deluge needed) and `src/deluge/fork/looper.*` does it on
the machine. Called from `session_view.cpp` and `view.cpp` (pads, their colour, the ◄► knob), `audio_engine.cpp` (the sound),
`playback_handler.cpp` (the end of a take, the tempo knob) and `audio_file_manager.cpp` (another song is loaded). Tests:
`tests/unit/free_take_tests.cpp` and `tests/unit/instruments/looper_tests.cpp`.
