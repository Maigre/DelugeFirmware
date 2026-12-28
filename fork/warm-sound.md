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

## Listening

`WarmRender <folder> [song.wav ...]` (built with the tests, `tests/spec/warm_render.cpp`) writes each sound before and after each
effect, beside the Deluge's own effects run from their real code. Without a song it makes its own drums, bass, chords and full mix;
with one (44.1 kHz stereo WAV, 16 or 24 bits) it does the same to it. Every file of a sound has the same measured loudness (BS.1770),
and loops. The files stay out of git.
