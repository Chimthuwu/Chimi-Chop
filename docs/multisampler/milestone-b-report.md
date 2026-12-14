# Milestone B report: model, loading and saved state

**Status:** complete, waiting for review. Milestone C has not started.

**Code:** pull request [#2](https://github.com/Chimthuwu/Chimi-Chop/pull/2), branch `feature/multisampler-b`, commit `ab1bfc4`. Not merged.

**Nothing is visible or playable yet.** The multisampler makes no sound, has no controls, and no build lets a user select it.

## 1. What was built

| Part | What it does |
|---|---|
| Model | Samples, zones and four separate kinds of group. Fixed limits, stable IDs that are never reused, every value checked |
| Loading | Background loading with progress, cancellation, retry, relinking, and a separate error for each file |
| Memory | One 1 GiB pool per plug-in instance. It counts loading memory and replaced audio not yet freed. Identical files share one copy |
| Original-rate audio | Files stay at their own sample rate. A host rate change reloads nothing |
| Lower-rate copies | Made for zones pitched up more than an octave, if there is room. Given up when a file needs the space |
| Snapshots | An immutable copy of the instrument for the audio thread, at most one per 30 Hz tick |
| Saved state | A separate, versioned `Multisampler` element next to the chopper's |
| Engine choice | Saved with the project. Every restore starts on the chopper |

## 2. Files

**New:** `Source/msampler/` (`Types.h`, `Audio.h`, `Assets.h/.cpp`, `Snapshot.h`, `Instrument.h/.cpp`, `State.h/.cpp`), `tests/golden_chopper_test.cpp`, `tests/golden/*.flac` (about 130 KB), `tests/msampler_test.cpp`.

**Changed:** `PluginProcessor.h/.cpp` (one member, one timer call, and saving and restoring), `CMakeLists.txt`, `CONTRIBUTING.md`, `tests/fuzz/fuzz_state_restore.cpp` and its dictionary.

**Not changed:** `processBlock`, `Sampler.h`, `SampleLoader`, `Renderer`, and everything in `Source/ui`.

## 3. Decisions made during the work

1. **The audio thread marks itself idle between blocks.** The approved design kept old snapshots until the next block, and paused publishing once 8 were waiting. If a host stopped processing, opening a second large project could then be refused for lack of memory. Now everything old is freed as soon as no block is running, so the pause is not needed. `Published<T>` is still unmodified.
2. **A reopened project tries the library copy first,** after checking its contents. The instrument then sounds as saved even if the original file was edited. If only a changed original remains, it loads with a warning.
3. **Decimals are saved as whole numbers** (thousandths of a dB, for example). Language settings cannot affect them, and a reopened instrument equals the live one exactly.
4. **A damaged or newer multisampler state is kept and saved back** until the user edits the multisampler. This applies only if it contains plain characters that cannot push a project over the loader's limits.

## 4. Tests

| Test | Result |
|---|---|
| Chopper against the untouched build, same machine, 9 scenes | **Bit-identical** |
| Chopper against committed references, 8 scenes, all platforms | Passed |
| `msampler_test`, 1,579 checks | Passed |
| `msampler_test` under AddressSanitizer (Windows) | Passed |
| Model, loading, memory and snapshot tests under ThreadSanitizer, and under AddressSanitizer with UBSan (Linux) | Passed |
| Restoring 5,300 randomly damaged projects under AddressSanitizer (Windows) | Passed |

The ninth chopper scene uses HQ Stretch, whose output varies between platforms, so it is checked only on one machine.

**The tests can fail.** With the snapshot protection removed, AddressSanitizer reported a use-after-free. A 0.1 dB change to the chopper's volume failed the golden test.

Requested cases covered:

- **Legacy projects:** select the multisampler, load an older project, and check that the chopper is selected, the instrument is empty and the audio matches a fresh instance. Also from another thread.
- **Damaged data:** seven kinds of damage through the whole plug-in. Each time the chopper's saved project and audio are identical to a project without it. Another 22 damaged sections are refused by the reader.
- **Maximum size:** every limit at once, beside a full chopper.
- **Memory:** peak and steady use, shared files, mono files, a full project replaced by another.
- **Names:** cut only at whole characters, for 1- to 4-byte characters.
- **Kits:** identical with and without a multisampler in use.

## 5. CI

Run 48993949541 on commit `ab1bfc4`:

| Job | Result |
|---|---|
| Windows (VST3) | Passed, 9 of 9 tests |
| macOS (AU + VST3) | Passed, 11 of 11 tests |
| Linux (VST3 + LV2) | Passed, 10 of 10 tests |
| Fuzz smoke, 60 s per target | Passed: `sample_load` 1,269 runs, `state_restore` 2,558, `model_parser` 12,682, `stem_cache` 1,438 |

The local Windows Release build also passed 9 of 9. The ThreadSanitizer run was local, not CI; that CI job is planned for Milestone C.

## 6. Performance and memory

Ryzen 5 3600, Release build. A full instrument is 256 zones and 128 samples.

| Measurement | Result |
|---|---:|
| One edit to a full instrument (build, publish, free) | 0.3 ms |
| Timer tick with nothing to do | 0.1 ms |
| Saving a project, empty / full instrument | 1.6 ms / 3.8 ms |
| Opening a project with a full instrument, before samples load | 12.6 ms |
| Snapshot of a full instrument | 33 KB |
| 3-minute stereo file, first load / reopened | 364 ms / 319 ms |
| Memory for that file | 60.6 MiB |
| Largest project: full chopper and full instrument | 224,254 of 262,144 bytes |

## 7. What does not work yet

- **No sound.** The engine choice is stored but does not route notes. That is Milestone C.
- No editor, import modes or undo.
- No round-robin or crossfade playback. Groups are stored and checked only.

## 8. Known limitations

- **A full instrument uses nearly all its space in the project.** With every limit reached and names at full length, it takes 190 KB of the 192 KB allowed. Section 9 of the Milestone A report estimated less. If longer file paths do not fit, the longest are left out and those samples are found through the library copy. If that copy was deleted too, the sample needs relinking by hand.
- **Older versions drop the multisampler** if they open and save a newer project. This belongs in the release notes.
- **Relinking replaces at once:** if the new file fails to load, the zone stays silent until it is relinked again.
- **Imports that turn out not to fit** have already been copied to the sample library.

## 9. Deviations from the brief and the Milestone A report

| Deviation | Reason |
|---|---|
| Undo moved to D | Nothing edits the instrument until the editor exists |
| Analysis data (pitch, confidence) not saved | Nothing produces it until tuned import in E |
| No modulation, loop mode or loop crossfade fields | Your decision: no placeholders. They join the format with their feature |
| Library-copy path not saved | Rebuilt from the content hash, as approved |
| Snapshot release changed | Section 3, item 1 |
| Golden references use a small tolerance in CI | Compilers differ in the last bits. The bit-exact check runs on one machine, before against after |

## 10. The chopper is still independent

Yes. Its audio code is unchanged, its output is bit-identical to the build before this work, and its saved data is the same with or without a multisampler in the project. The two engines share only file checking and decoding, library copies, the resampler, and `Published<T>`.
