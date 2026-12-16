# Editor snapshots

Before/after captures from `FlayrChopSnapshot`, built with `-DFLAYR_CHOP_BUILD_TOOLS=ON`.
They are rendered off-screen at three host window sizes, plus the contextual workspaces, the
multi-selection and the appearance popover.

| File | Size | State |
|---|---|---|
| `after-empty.png` | 1240 × 890 | Nothing loaded: drop affordance, empty pads, PAD workspace |
| `after.png` | 1240 × 890 | Track loaded, auto-chopped, pad A3 selected |
| `after-banks-single.png` | 1240 × 873 | PAD, Single bank: the bank fills the whole bank area, no unused strip beside it |
| `after-banks-two.png` | 1240 × 873 | PAD, Two Banks: the area is shared evenly |
| `after-banks-2x2.png` / `after-banks-all.png` | 1240 × 899 | PAD, 2x2 and All Banks: four banks share the area, no width cap |
| `after-banks-floating.png` | 1240 × 899 | Bank B detached: the main editor gives Bank A the freed space |
| `after-banks-floating-window.png` | 344 × 307 | The detached Bank B window itself |
| `after-pad.png` | 1240 × 860 | PAD workspace with a multi-selection |
| `after-pad-min.png` / `after-pad-max.png` | 1040 × 873 / 1600 × 1000 | PAD at the minimum and an expanded window |
| `after-fx.png` | 1240 × 860 | Pad FX open: the parametric EQ curve replaces the pad grid, the effect knobs replace level / pan / filter, and the FX button has become a return arrow |
| `after-pad-fxdot.png` | 1240 × 860 | PAD with effects set on the selected pad: the FX button carries a dot |
| `after-global.png` | 1240 × 873 | GLOBAL workspace: the sixteen-step row (preset, rate, gate, START and the Drag MIDI chip) above the envelopes / LFO + RANDOM tabs, the two rows of knobs (volume, filter, velocity, OTT / pitch, attack, release), toggle group with STRETCH/REPITCH, Quantize, Auto-Chop, and the four-stem compact mixer |
| `after-global-lfo.png` | 1240 × 897 | GLOBAL with LFO + RANDOM open: the LFO's scope beside its wave buttons (dimmed: it moves nothing yet), and the random's card |
| `after-global-min.png` / `after-global-max.png` | 1040 × 873 / 1600 × 1000 | GLOBAL at the minimum and an expanded window (controls and mixer scale with the height) |
| `after-stems-tab.png` | 1240 × 873 | STEMS workspace: the dedicated four-across channel rack |
| `after-stems-min-tab.png` / `after-stems-max-tab.png` | 1040 × 873 / 1600 × 1000 | STEMS at the minimum and an expanded window |
| `after-stems.png` | 1240 × 860 | STEMS waveform view: one lane per separated stem, last stem muted |
| `after-compact.png` | 1000 × 700 | Compact host window |
| `after-expanded.png` | 1600 × 1000 | Expanded window: taller waveform, larger pads |
| `after-multi.png` | 1240 × 860 | Pads A3 and A6 selected with different level, pan and mode |
| `after-appearance.png` | 1240 × 860 | Appearance popover, including the multicolour waveform toggle |
| `after-ultraviolet.png` | 1240 × 860 | The Ultraviolet palette applied to the whole interface |

All current captures use a 35 second, 96 BPM synthetic loop (drums, bass, chords and a lead) with
four stems separated by the real Demucs model. They are off-screen renders, not DAW-host captures,
and the loop is synthetic rather than a recording. The default waveform is the rainbow
cyan-to-pink gradient; the *Multicolour waveform* appearance toggle switches it to a calmer cyan/teal.
The window minimum is layout dependent (the editor raises it when 2x2 or All Banks need more rows).

The `before-*` captures are the pre-overhaul editor and were taken at 1180 × 780; the default window
grew to 1240 × 890 so the contextual workspace fits without scrolling at the default size, and the
window minimum stays inside a 1080p screen once the host's own chrome is counted.

The waveform gradient, the stem lanes, the pad thumbnails and the channel previews share one display
gain derived from the track's peak, so quiet material still reads as audio; the amplitude shape
itself is unchanged.

## Regenerating

With a desktop session (on Linux, under `xvfb-run`), and `stems` as the fifth argument so the
stem lanes and the mixer have real separated audio:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DFLAYR_CHOP_BUILD_TOOLS=ON
cmake --build build --parallel --target FlayrChopSnapshot
xvfb-run -a build/FlayrChopSnapshot_artefacts/Release/FlayrChopSnapshot \
    docs/ui/after.png track.wav 0 0 stems sizes
```

On Windows the same tool is built with the Visual Studio generator and runs directly:

```sh
cmake --build build-windows --config Release --target FlayrChopSnapshot
build-windows/FlayrChopSnapshot_artefacts/Release/FlayrChopSnapshot.exe \
    docs/ui/after.png "C:/path/track.wav" 0 0 stems sizes
```

The `sizes` argument writes `-empty`, `-compact`, `-expanded`, `-multi`, `-stems`, `-pad`,
`-global`, `-stems-tab`, `-appearance` and `-ultraviolet` as well, plus the `-banks-*` layouts, the
detached bank, and `-pad|-global|-stems` at the minimum (`-min`) and expanded (`-max`) sizes. The snapshot tool also plays
every populated pad into a WAV and runs the cue/state workflow checks.
