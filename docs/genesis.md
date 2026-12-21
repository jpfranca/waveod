# Genesis Reverb (RVB › Genesis Reverb)

One module, four reverbs: `src/blocks/genesis_reverb.c` (id `WVFX_ID(RVB, 0x8101)`, category Genesis). It replaces
the four modules of the first version (Genesis Spring, Cathedral, Luna and Steel, ids 0x8101..0x8104, never
released): pick the reverb with **Type**. It shares `src/blocks/modfx/rvb.h` with the Reverb, Plate and Spring
blocks (docs/plate.md, docs/reverb.md) and is built on their engines; the types are anchored to theirs.

| Type | Engine | Anchored to |
|---|---|---|
| Spring | two springs of four lines at a quarter of the rate, 64 all-passes per line, a drive, the spring's tone | Spring block, Combo Spring |
| Steel | 16 lines at half the rate, 32 all-passes per line, modulated lines | Plate block, Steel Plate |
| Cathedral | 16 long lines at half the rate, input diffusion, early reflections 62 ms behind the input | Reverb block, Cathedral |
| Luna | the same network, longer lines, a slow bloom, modulated lines | Reverb block, Cloud A |

`src/blocks/modfx/genesis_fdn.h` is the network of the last three, `genesis_spring.h` the spring,
`genesis_tail.h` the tail modulation. A type is a table in `genesis_reverb.c` (`struct gf_cfg` / `struct gs_cfg`
and a `struct gtype`): line delays, dispersion, decay ratios, output taps, the calibration constants.

## Parameters

| Knob | Range | |
|---|---|---|
| Type | Spring / Steel / Cathedral / Luna | |
| Time | 0.2..30 s | the decay (RT60) at 1 kHz, on every type |
| Predelay | 0..500 ms | |
| Mix | 0..100 % | the law of the Reverb, Plate and Spring blocks: the wet is full at 50 %, the dry fades after |
| Level | −24..+12 dB | |
| High Cut | 0.5..20 kHz | 12 dB/oct; on the input of Steel / Cathedral / Luna, on the output of Spring |
| Low Cut | 20..1000 Hz | 12 dB/oct, on the input |
| Damping | 0..100 % | how fast the highs die: 50 % is the type's own; 100 % shortens the decay time at the engine's Nyquist to 1/4, 0 % lengthens it 4x |
| Diffusion | 0..100 % | 50 % is the type's own: the Householder mixing and the input all-passes (Steel, Cathedral, Luna), the coupling of the lines (Spring) |
| Width | 0..200 % | the type's own stereo image x this: 0 = both sides the same, 100 % = as designed |
| Tail Mod | Off / Vibrato / Chorus / Phaser / Tremolo | on the wet |
| Mod Rate | 0.1..10 Hz | |
| Mod Depth | 0..100 % | |
| Mod Mix | 0..100 % | the modulated tail against the plain one |
| Trails | Off / On | the tail rings when the block is bypassed |

The first version tied one modulation to each reverb (Spring: Vibrato, Cathedral: Chorus, Luna: Phaser, Steel:
Tremolo) and defaulted to it. Here the modulation is a choice and defaults to Off; the reverbs are what they are
without it.

## What was wrong in the first version, and what changed

Measured on the first version's blocks with the same harness that measures the references (below):

- **Trails did nothing.** Bypassed with Trails On the wet gain ramped to 0 in one block: the tail was cut. Now
  it rings (the Plate's logic: wet open while bypassed with Trails).
- **Predelay did nothing.** The front's flags asked for the input before the predelay (bit 2 unset). The first wet
  sound came at the same frame at Predelay 0 and 200 ms.
- **The decay ratios were read backwards.** `r13 > 1` was taken for "darker"; it is the HF decay time relative to
  Time, so Cathedral (1.65) and Luna (1.40) decayed *longer* in the highs than in the mids (Cathedral 8 kHz:
  3.7 s against 2.8 s at 1 kHz at Time 3). The output tone filter had the same inversion.
- **Time was off by up to 12 %.** At Time 3 s the decay at 1 kHz was 2.64 (Steel) .. 2.97 s (Spring). Now each type has a
  calibration (`tcal`) so Time is the decay at 1 kHz: 2.96 .. 3.02 s on the four.
- **The Steel and the Spring had no dispersion** (4 all-passes per line; the Plate block uses 32..64, the Spring
  48..128): no plate shimmer, no spring chirp. The Spring's lines were 2.5x longer than a spring's (first echo
  92 ms, a round trip of 180 ms, where the Accutronics-like springs of the Spring block give 33 and 66 ms).
- **Wet levels differed by 5 dB** between types, and the modulation's mode changes clicked (hard switch, a linear
  interpolated delay, a phaser coefficient computed per frame with two `pow` calls each). Types are now trimmed to the same
  pink-noise gain (−6 dB at Time 3 s), the modulation blends through zero on every change, reads with the 4-point
  cubic and computes the phaser's coefficients at the ends of the 16-frame block.
- **Four modules for one family**: four ELFs of ~18 KB, four slots in the library. One ELF of 36 KB.

New: Damping, Diffusion and Width; early reflections and input diffusion for Cathedral and Luna (the Reverb block's
tables); modulated lines in Steel and Luna; the spring's two springs left and right.

## The engines

### Steel, Cathedral, Luna (`genesis_fdn.h`)

16 lines at 22.05 kHz behind the 64-tap decimator of rvb.h and in front of its 2x interpolator, per 16 frames:

1. The front (rvb.h): input fade, Predelay, Low Cut, High Cut.
2. Early reflections (Cathedral, Luna): 8 taps a side of the predelay line, read at `onset + tap`, the sum through
   four short all-passes mixed in by the type's amount. The Reverb block's tables, scaled to 44.1 kHz.
3. Input diffusion: four Schroeder all-passes (0.707) on the decimated input, mixed in by `ap_mix` x Diffusion.
4. Per line: read (linearly interpolated at a position moved by one of four LFOs on every `mod_step`-th line),
   `nst` first-order all-passes of coefficient `ap_g` (the dispersion), the damping one-pole and the low shelf.
5. The Householder feedback `−2/16 x diff`; L from the lines with the odd ones negated; R from 16 short output lines.
6. Two tone filters (the Plate block's: a first-order HF restoring section and the low shelf's mean), the 2x
   interpolator, the early reflections added, mid / side width.

The damping design is the Reverb's (`rvb_damp_design`): per line of D frames at the engine's rate, gains
`10^(−3D/(f T))` at Time, at Time x `r13` (Nyquist of the engine) and at Time x `p37` (DC), the pole from the first
two, a low shelf from the last, corner `p38`. `r13` and `p37` are decay *times* relative to Time: above 1 = longer.

| | Steel | Cathedral | Luna |
|---|---|---|---|
| lines (ms) | 27..138 | 50..232 | 80..370 |
| dispersion | 32 x 0.5 | none | none |
| input diffusion | none | 0.74 | 0.6 |
| early reflections | none | 62 ms onset | 103 ms onset |
| line modulation | 4 frames, 0.22 Hz | none | 22 frames, 0.19 Hz |
| `r13` / `p37` / `p38` | 0.17 / 1.25 / 750 | 0.42 / 2.2 / 230 | 0.8 / 0.35 / 146 |

### Spring (`genesis_spring.h`)

Two springs a side, lines a b c d (quarter rate, 190 190 205 205 and 231 231 260 260 frames at 48 kHz): `out += C`,
`c <- (1 − k) A + k D`, `b <- (1 − k) D + k A`, `d <- C`, `a <- allpass(B) + X`, k = 0.025 x (0.2 + 0.8 x Diffusion / 50). Before
the tank a drive `u = clamp(10 d X + 1, 0, 4) -> (u² − u³/6 − 5/6) / (15 d)` with d = 0.08 (small-signal gain 1);
64 all-passes of −0.5 per line (the highs travel later: the chirp); after it the 4x interpolator and the spring's
tone, a first-order high-pass at 355 Hz. First echoes 33 and 41 ms after the input, round trips of 66 and 82 ms.

### Tail Mod (`genesis_tail.h`)

On the wet, after the width: Vibrato (a delay of 4.5 ms ± 3.2 ms x Depth, left and right a quarter turn apart),
Chorus (12 ms ± 5.5 ms, mixed with the signal, 15 % cross-feedback x Depth), Phaser (four all-passes a side,
220 Hz .. 2.8 kHz swept, 45 % feedback x Depth), Tremolo (1 .. 1 − Depth, the right side 120° behind). The delay
lines are written in every mode; the blend with the plain tail goes to 0 before the mode changes and back up after.

## Type changes and bypass

The lines of a type are laid out in one pool (`gf_layout`, `gs_layout`: the lines of Luna take 63,840 of 64,000
frames, the Spring's 2,688). A change of Type does not stop the audio interrupt for the clearing of 0.4 MB:
1. the tail of the old type fades out over one block (the engine still runs for it);
2. the pool is cleared 4,096 floats a block (about 40 blocks, 55 ms; the dry signal passes meanwhile);
3. the new layout is attached, the design runs, the wet fades in.

Switching off without Trails does the same, so the lines are clean for the next time and nothing runs while
bypassed. With Trails the tail rings until it is below −140 dB for 0.1 s, then nothing runs (the lines are left as
they are: they are quiet).

## Cost and memory

State 2.4 KB; buffer 0.40 MB (the same for every type; the predelay line is 0.13 MB of it).

On the PC, per 64-frame block, against the blocks they are anchored to (`gcc -O2`, one core; the ratio is what is
meaningful, the pedal has not been measured):

| | µs | reference block |
|---|---|---|
| Steel | 73 | Plate, Steel Plate, Normal: 73 |
| Spring | 41 | Spring, Combo Spring: 38 (the second interpolation and tone) |
| Cathedral | 15 | Reverb: not compared |
| Luna | 16 | |
| Tail Mod | +2 | |

The Plate is 140..151 k cycles on the pedal (docs/plate.md), the Spring 45..117 k: Steel and Spring should be in
that range, Cathedral and Luna well below.

## Verification

Measured with a harness outside the repository (an impulse through the block at Mix 100 %, Time 3 s, cuts open, then
band-passed octaves, Schroeder integration), the same on the blocks they are anchored to:

RT60 per octave, Time 3 s (the references have their own calibration: Cathedral 2.93 s at 1 kHz, Steel Plate 2.72):

| Hz | 125 | 250 | 500 | 1k | 2k | 4k | 8k |
|---|---|---|---|---|---|---|---|
| Spring | 2.90 | 2.91 | 3.00 | 2.96 | 2.98 | 3.17 | 3.20 |
| *Combo Spring* | 2.69 | 2.85 | 2.75 | 2.82 | 2.75 | 2.95 | 2.99 |
| Steel | 4.40 | 4.06 | 3.65 | 3.00 | 2.03 | 1.15 | 0.63 |
| *Steel Plate x 1.1* | 4.33 | 4.09 | 3.66 | 2.99 | 2.02 | 1.12 | 0.63 |
| Cathedral | 4.17 | 3.45 | 3.21 | 3.02 | 2.68 | 2.08 | 1.63 |
| *Cathedral* | 3.74 | 3.54 | 3.09 | 2.93 | 2.66 | 2.14 | 1.55 |
| Luna | 2.54 | 2.80 | 2.94 | 2.97 | 2.83 | 2.62 | 2.42 |
| *Cloud A x 1.35* | 2.34 | 2.69 | 2.90 | 3.01 | 2.84 | 2.62 | 2.65 |

Echo density (Abel and Huang) at 80 / 150 / 300 ms: Steel 0.89 / 0.98 / 1.01 (Plate 0.88 / 0.99 / 1.01); Cathedral 0.38 /
0.64 / 0.87 (0.19 / 0.60 / 0.93); Luna 0.08 / 0.56 / 0.53 (0.07 / 0.41 / 0.66); Spring 0.92 / 1.03 / 1.08 (0.91 / 1.06 / 1.02).
The energy of the first 800 ms by slice and the spectral balance by octave of every type are within 1..3 dB of its
reference (Steel and Spring: 0.1 dB), except Luna's 50..100 ms (−13 dB against −8), its 400..800 ms (−6.8 against
−9.3) and 125 Hz octave (3 dB more), and the Cathedral's 8 kHz octave (3.8 dB against 6.5): the Luna's bloom starts
later and the Cathedral's top is darker than the reference's.
Left-right correlation (IACC) 0.16 or less on every type. Wet gain on pink noise at Mix 100 %: −5.5 .. −6.0 dB on the four.

`tests/test_genesis.c` (host): the descriptor and the four layouts; every type decaying 60 dB in 0.3..3 s at Time 1; Time
2 s giving 1.6..2.5 s at 1 kHz on every type; Damping 100 % darker than 0 %; Predelay 100 ms moving the first wet frame by
100 ms; Width 0 and 100 %; bypass bit for bit; Trails on and off for every type; a change of Type between every pair
leaving nothing of the old tail (silence for 1.2 s afterwards) and the new type ringing; Tail Mod with Mod Mix 0 = Off
bit for bit, every mode and a mode change every 70 blocks under a tail without a jump; random knobs, Type included.
Reintroducing the first version's Trails and Predelay faults fails 5 of the 24 checks.

Also checked: a guard of 32 KB either side of the buffer, dirty memory, random and extreme knobs (Predelay 500 ms, Time
30 s, every type, on / off) over 64,000 blocks: nothing written outside the buffer, `init` clears what it uses.

Not done: the ARM build against the PC (`tools/check_modfx.py genesis_reverb` has its scenarios, but needs Unicorn,
which is not installed here), the cycles on the pedal (docs/bench.md), listening. The repository's own `waveod-tests`
target did not build here for a reason older than this change (`tests/test_tuner.c:115`, a `static float x[STRUM_N]`
that gcc refuses), so `tests/test_genesis.c` was built and run on its own. The module builds (`python tools/wvfx.py build src/blocks/genesis_reverb.c`:
36 KB, no writable sections).
