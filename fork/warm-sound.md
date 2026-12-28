# The warm sound

Four effects of the fork's own, as a plain library with no Deluge in it: `src/dsp/float/warm/`. Nothing in the firmware calls it yet.
It exists to be listened to first: before/after files, at equal loudness, then only what is chosen goes on the machine.

| File | What it does |
|---|---|
| `saturation.h` | A warmer saturation: a curve a little off centre, so it adds even harmonics too; the lows (under 140 Hz) go round it. |
| `pedal.h` | Warmth the pedal way: low cut, slow compressor, soft uneven saturation, high cut, on one knob. |
| `balance.h` | Warmth the balance way: eight bands read and corrected all the time, those that stick out down, the buried ones up. |
| `old_sampler.h` | Old samplers: a filter in, a lower rate, fewer bits, a filter out. Three machines; the rate can be turned down. |
| `lanes.h` | What they share: a stereo frame as one vector, the filters. |

- **It builds on `main` and on `next`**: it includes nothing of either, and its lanes are the compiler's own vector types. Going to 2.0
  redoes the connection only.
- **Levels**: any scale of float samples, with a `unit`, the level normal signals peak at (as the firmware's own smooth distortions).
- **Off costs nothing**: at 0 the sound is not touched.
- **Loudness along each knob**, measured on the four listening sounds: the warmer saturation within 1.5 dB of what came in (the
  Deluge's own comes out 4 to 9 dB louder there), the balance and the samplers within 0.5 dB, the pedal 1.5 to 5 dB louder, as a
  compressor with its gain made up is. The listening files are then matched exactly, so none of this is heard in them.
- **Not models**: the samplers are in the manner of the machines (their rate, bits and filters), the balance is the idea of a
  self-adjusting equaliser and no one's method. The grit of an old sampler's repitching is not there: it belongs to sample playback.

Tests: `tests/unit/warm_tests.cpp`, in upstream's `UnitTests`.

## What each costs

Counted from the code the Deluge's own compiler makes (Cortex-A9, `-O2`), not yet on a Deluge. One effect on one stereo track, in full
blocks of 128 frames; the processor has about 9,070 cycles a frame (400 MHz at 44.1 kHz).

| Effect | Cycles a frame | Of the processor |
|---|---|---|
| Warmer saturation | 94 to 114 | 1.0 to 1.3 % |
| Pedal | 114 to 136 | 1.3 to 1.5 % |
| Old samplers | 125 to 183 | 1.4 to 2.0 % |
| Balance | 361 to 381 | 4.0 to 4.2 % |

- The low figure is llvm-mca's Cortex-A9 model, which lets vector instructions overtake each other; the high one makes them wait their
  turn, as that processor does. Neither counts a wait for memory, so the machine may read higher.
- The logarithms and exponentials each effect works out a block at a time are in it. The samplers' range runs from the rate turned down
  to the 26 kHz one: the more often the old clock ticks, the more it costs.
- The balance is meant for the whole song, once. Its eight bands do not fit in the vector registers, and close to half of its
  instructions only move them to memory and back: that is where to look first if it has to come down.

## Listening

`WarmRender <folder> [song.wav ...]` (built with the tests, `tests/spec/warm_render.cpp`) writes each sound before and after each
effect, beside the Deluge's own effects run from their real code. Without a song it makes its own drums, bass, chords and full mix;
with one (44.1 kHz stereo WAV, 16 or 24 bits) it does the same to it. Every file of a sound has the same measured loudness (BS.1770),
and loops. The files stay out of git.
