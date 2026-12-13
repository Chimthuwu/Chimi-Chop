# Multisampler: Milestone A architecture report

**Revision 3**, for final review. It replaces Revision 2 and includes every reviewer decision to date.

**Status:** no multisampler code exists. Milestone B has not started.

**Commit assessed:** `3a68e29325e8dfbaf0ae2ec56c49cc452b93bed8`. **Base for Milestone B:** `724cfc6a5aab505eac6831fa4868c7da3d954add`, which adds only the CI repair. Both are on `main` of `Chimthuwu/Chimi-Chop`, version 1.3.0.

## 1. Decisions

| Decision | Where |
|---|---|
| Play from original-rate audio, without lowering quality | §7, §11 |
| Voices keep only the audio they play, never snapshots | §6 |
| Crossfade weight is `rawWeight / max(1.0, totalWeight)`, per mapping group | §8 |
| Limits: 256 zones, 128 of each group type, 96-byte names, one 1 GiB pool per plug-in instance | §5, §11 |
| At most 64 voices up to 96 kHz and 32 above. At 192 kHz, 24 if 32 lacks headroom | §7 |
| Freeze stays in E, using a windowed reader with defined behaviour | §10 |
| P1/P2/P3 deferred. No fields or controls in B to D; a concrete proposal comes in E | §10 |
| No velocity-to-level control. Velocity zones, layers and crossfades stay in C | §8 |
| Basic attack/release and forward loop in C | §10 |
| Packed, versioned saved state within the existing loader limits | §9 |
| Projects without multisampler state always select the chopper | §9 |
| CI repair merged before Milestone B | §2 |

**No design questions remain open for Milestones B to D.**

New since Revision 2:

1. **The simple Freeze reader was not stable.** Two overlapping windows alone wobble by up to 7.8 dB on a steady tone. Each window must be aligned with the one before it (§10).
2. **Loading memory counts towards the pool**, and identical files share one copy of their audio (§11).
3. **Zones over the 8-per-note limit are dropped before weighting**, not after, so a zone that never sounds cannot lower the others (§8).

## 2. Baseline and CI repair

### Baseline at `3a68e29`

Local Windows build: Release, MSVC 19.44.35230, CMake 4.4.3, Windows 10 19045, Ryzen 5 3600, 32 GB. **7 of 7 tests passed.** GitHub Actions run 48469865683: macOS passed; Windows, Linux and fuzz failed before running any test.

### Cause

The Internet Archive panel embeds a browser, so every target that compiles `Source/ui` began to need a browser library. That commit missed three builds.

| Build | Problem | Fix |
|---|---|---|
| Windows | JUCE finds WebView2 only in the user's NuGet folder, so it built only where that was already installed | CMake downloads the version JUCE names, pinned by SHA-256. The file's SHA-512 matches NuGet's published hash |
| Linux | `vst3_wrapper_test` switched the browser on without its libraries | Switched off again, as before `3a68e29`. It is only a host; the plug-in it loads has the browser |
| Fuzz | Targets compile the panel with the browser switched off | They use the project's existing `flayr_chop_use_browser()` helper |

The release workflow's Linux job lacked the same packages and now has them. It runs only on a version tag, so **that part is untested**.

No test, check or target was disabled or removed. Nothing under `Source/` or `tests/` changed.

### Result

Pull request [#1](https://github.com/Chimthuwu/Chimi-Chop/pull/1) passed all four jobs (commit `dbbf2d1`, run 48981785707) and was merged by rebase as `724cfc6`. The files are identical to the tested commit.

CI on the merged `main` commit, `724cfc6`, run 48985671466:

| Job | Result |
|---|---|
| Windows (VST3) | Passed, 7 of 7 tests |
| macOS (AU + VST3) | Passed, 9 of 9 tests |
| Linux (VST3 + LV2) | Passed, 8 of 8 tests |
| Fuzz smoke, 60 s per target | Passed: `sample_load` 1,328 runs, `state_restore` 2,172, `model_parser` 4,855, `stem_cache` 1,301 |

A local Windows build with an empty user profile, so no cached WebView2, also configured and built, and passed 7 of 7.

`follow_midi_host_test` is not registered on Linux, and the two release script tests are not registered on Windows. That was already so.

## 3. Single-source and pad-centric assumptions

All of these are correct for the chopper and stay where they are.

| Assumption | Where | Why it stays |
|---|---|---|
| One sample, one source, one stem set | `PluginProcessor.h`: `sample`, `source`, `stemNames` | The chopper's model is one track cut 64 ways |
| One main render at the current tempo and key | `Rendered`, `RenderSettings`, `Renderer` | Pads are positions inside that render |
| 64 pads, one pad per note | `PadTable::noteToPad` | Cannot express several zones per note |
| A slice ends at the next cue | `resolveEnds` | Zones have explicit ends |
| Keys mode: one pad, 25 rendered semitones | `KeysRender` | Time-kept keys, not a multisample |
| 64 pad strips and scratch buffers | `Sampler::strips`, `padL/padR` | Per-pad effects and outputs |
| 16 voices, stolen one at a time with a hard cut | `Sampler::freeVoice` | Existing behaviour must not change |
| Note-off releases **every** voice on that note and channel | `Sampler::noteOff` | Differs from the FIFO rule, so it cannot be shared |
| A note on an empty pad writes a cue | `processBlock`, `cueFifo` | **Edits the chopper from MIDI.** Must not see multisampler notes |
| Follow MIDI, MIDI learn, quantize, patterns | `processBlock`, `generatePattern` | All resolve notes to pads |
| One background job; a new one cancels the old and waits on the message thread | `runJob` | Sharing it would let an import cancel stem separation |
| History holds pads, note map, tempo and key | `HistoryEntry` | Separate history needed |
| Saved state is one `Sample` with 64 `Pad` children | `buildSampleState`, `cleanSampleState` | `.flayrkit` uses the same tree |
| Waveform, overview, analysis, mixer and grid read the one sample | `Source/ui/*` | None can show a zone's asset |
| A drop loads the first file only | `firstAudioFile`, `filesDropped` | Must route by active view |
| Delete, arrows, `+ - *`, Page Up/Down, undo, select-all, space and letter keys act on pads | `keyPressed`, `keyStateChanged` | **Deleting a zone would delete pads** unless keys are routed first |

## 4. Engine boundary

```
                     processBlock
                          |
            router (selected engine, audio thread)
             |                                  |
   chopper MIDI path                    multisampler MIDI path
   (unchanged; gets an empty            resolver -> ledger -> 64 voices
    buffer when not selected)                   |
             |                           own scratch, own gain
   Sampler::renderBuses                         |
   + chopper filter / OTT / volume              |
             |______________ sum ______________|
                          |
              existing finite check and clamp
```

1. Both engines render every block, so tails ring out after a switch. Only the selected one receives notes.
2. When the multisampler is selected, the chopper runs on an empty, preallocated `MidiBuffer`. That isolates cue-dropping, Follow MIDI, learn, quantize and patterns without editing them.
3. The multisampler is added **after** `renderBuses`. That function applies the chopper's filter, OTT and volume to the whole bus in place, so anything already there would be processed too.
4. The chopper's global controls do not affect the multisampler. It has its own gain and uses the main output only at first.
5. Pad auditions and transport preview always go to the chopper.
6. On a switch, the outgoing engine releases its notes at the block boundary. Later note-offs go only to the new engine, where an unmatched one does nothing. Sustain goes to both.
7. The engine choice is saved state, **not** a host parameter. JUCE's parameter restore therefore never touches it (§9).

**With the chopper selected, output must be bit-identical to the baseline.** Golden renders prove this (§12).

### Shared and separate

| Component | Decision | Reason |
|---|---|---|
| `detail::openChecked`, `detail::readAll` | Share | All file validation, without tempo and key analysis |
| `loadSample`, `analysis::overview`, `buildSource`, `resample` | Not used for playback | Full analysis per file, full-length temporary copies, stems, and host-rate copies |
| `libraryCopyOf`, `isSafeProjectPath`, `remapLegacyProductPath` | Share | Copies are already named by SHA-256, which gives content identity |
| `Published<T>` | Share, unmodified | Sound when used within a block (§6) |
| Onset detection | Share | Pure functions, used from E |
| `Renderer`, `Pad`, `PadTable`, `Context`, `Voice` | Separate | Required by the brief |
| Worker thread | Separate, **same 8 MB stack** | The default stack was once overflowed by a crafted file |

## 5. Data model

| Type | Owner | Read by |
|---|---|---|
| `AssetRecord`: ID, name, paths, hash, load state, progress, error | Message-thread model, mutable | UI, saved state |
| `DecodedAsset`: original-rate PCM, rate, channels, overview | Registry, immutable | Workers, waveform UI |
| `PreparedAsset`: pointer to the decoded PCM, its rate, optional reduced-rate copies (§7), pin count | Registry and snapshots; only the pin count changes | Audio thread, by raw pointer |
| `Zone`, groups, instrument settings | Message-thread model, mutable | UI, saved state, snapshot builder |
| `InstrumentSnapshot` | `Published<InstrumentSnapshot>`, immutable | Audio thread, within one block |

- **`PreparedAsset` never copies the original.** It stays a separate type, so later engines can add their own buffers. Those are built off-thread and charged to the budget.
- **IDs** are 32-bit counters, separate per type, saved, never reused. Zero means none. List position is never identity.
- **Runtime indices:** the builder turns IDs into dense slots and gives each of the 128 keys a bitset of zones. The audio thread never searches by string or list.
- **Sanitising** happens once, in the snapshot builder, for UI edits, presets and projects alike.
- **Mono files** decode to two identical channels today. Left and right will share one buffer, halving their memory.

The zone has the fields in §3.4 of the brief, **without P1/P2/P3**. Fields for features not yet built (loop modes beyond forward, loop crossfade, note-off loop policy) join the model and saved format in the milestone that implements them. The format's versioning covers that.

### Approved limits

| Resource | Limit | Reason |
|---|---:|---|
| Zones per instrument | 256 | Bounds the resolver, snapshot and saved size |
| UI / mapping / round-robin / layer groups | 128 each | Bounds snapshot and saved size |
| Zone and group display names | 96 bytes of UTF-8 | 96 Latin, 48 Cyrillic or 32 Japanese characters |

**Names** are shortened only at a whole character, so the text is always valid UTF-8. Invalid input is replaced with a default name, not repaired byte by byte.

**Asset paths, file names and any attribution data are never shortened.** They have their own bounds: paths follow the existing 32,767-character and path-safety rules, and other metadata fields are limited to 1,024 bytes. A value over its bound is refused and reported, not cut.

## 6. Lifetimes: what a held note keeps alive

### The problem

`Published<T>` frees only what is older than the oldest generation in use. If a voice held a snapshot, one sustained note would keep every later snapshot. **Measured: 1,801 snapshots after 60 s of 30 Hz edits, 176 MiB at 512 zones × 200 bytes.**

### The design

1. The audio thread uses a snapshot only within a block, as the chopper uses `PadTable`.
2. At note-on, a voice copies its zone's settings and takes a raw `PreparedAsset*`.
3. It adds one to that asset's atomic pin count, and subtracts one when the voice ends. This is a counter, not ownership. The audio thread never holds or releases a `shared_ptr`.
4. The registry keeps an owning reference. It frees an asset off-thread only when no snapshot owns it **and** its pin count is zero.

So a held voice keeps **one asset and one small struct**, whatever happens to the instrument.

**Why this is safe.** A pin is taken while the snapshot that owns the asset is still protected by the watermark. The audio thread stores the watermark with release ordering after the pin. The reclaimer reads it with acquire ordering before destroying the snapshot, so it cannot miss a pin.

### Evidence

A throwaway prototype outside the repository used the real `Published<T>`. One note was held throughout while 63 other voices started and stopped. Every edit published a full snapshot, and every tenth edit replaced an asset. Freed audio was overwritten, so a stale read would be detected.

| Run | Edits | Assets replaced | Peak snapshots | Peak retired assets | Errors |
|---|---:|---:|---:|---:|---|
| Release | 20,000 | 2,000 | 1 | 3 | None |
| AddressSanitizer | 8,000 | 800 | 1 | 3 | None |
| ThreadSanitizer (Linux) | 4,000 | 400 | 1 | 3 | None |

At 25, 50, 75 and 100 % of each run there was one snapshot and one or two retired assets, so memory is flat. After the note ended, no retired assets remained. As a control, the same test with the pin check removed crashed at once, so it does catch the fault.

The prototype waited for two audio blocks after each edit before reclaiming. In the plug-in, reclaiming runs on the 30 Hz timer, so a few snapshots may wait between ticks. The number depends on edits since the last completed block, not on how long a note is held.

### Rules

- **Edits to sounding notes:** gain, pan, mute and solo are found by zone ID in the current snapshot and applied with a short ramp. Asset, range, root, reverse and loop changes apply from the next note.
- **Publishing** is limited to one snapshot per 30 Hz tick.
- **If the host stops calling `processBlock`,** nothing can be reclaimed. Once 8 snapshots are waiting, publishing pauses and only the newest edit is kept, so an idle plug-in cannot accumulate them. Retired assets still count towards the budget.
- **Undo** holds model data and asset IDs, never audio.

The stress test becomes a permanent repository test in Milestone C (§12).

## 7. Playback from original-rate audio

### Pitch

```
increment = (file rate / host rate) × 2^(semitones / 12)
semitones = (note − root) × tracking + cents / 100 + global pitch
```

A host sample-rate change alters one number per voice. No asset is rebuilt.

### Quality

An increment above 1 skips source samples, so content above the host's range folds back as aliasing. This happens when pitching up, and **at the root key if the file's rate is above the host's**.

| Increment | Method | Extra memory |
|---|---|---|
| Up to 1 | 16-tap windowed sinc | None |
| 1 to 2 | 32-tap sinc whose cutoff follows the increment, 8 steps per octave | None |
| Above 2 | The same 32-tap kernels, reading a half-, quarter- or eighth-rate copy | +50 %, +75 % or +87.5 % of that asset |

Reduced copies are built off-thread, only for assets whose zones can reach that increment, and are charged to the budget. While one is being built, or if the budget refuses it, the note still plays with the 1-to-2 kernel and some aliasing, and the UI marks the asset. Beyond the eighth-rate copy (increments above 16), aliasing is accepted.

Measured on sine waves:

| | Chopper's 4-point Hermite | Proposed |
|---|---:|---:|
| Interpolation error, 5 kHz | −49 to −54 dB | −92 to −95 dB |
| Interpolation error, 10 kHz | −29 to −30 dB | −79 to −81 dB |
| Aliasing from 1.25 × the output limit, pitched up | Not filtered | −74 to −90 dB |
| Level at 0.7 × the output limit, pitched up | Not measured | Within 0.11 dB |
| Level at 0.8 × the output limit, pitched up | Not measured | −0.7 to −1.3 dB |

**Weak spot:** near an increment of 2, content just above the limit (1.1 ×) is reduced by only 30 dB, and at 0.9 × the limit the level is down 5 to 7 dB. Milestone C will tune the kernel and compare against the repository's offline resampler. Longer kernels are the fallback, at higher CPU cost.

The interpolation errors come from a scalar 16-tap prototype with the same method but a slightly different window. Reduced-rate copies have not been prototyped.

### Worst-case CPU

64 stereo voices at every rate, filter on every voice, each on a different asset to defeat the cache, at random positions. Vectorised prototype with SSE, one thread at high priority. Figures are a share of the block's deadline.

| Host rate | Block | 16-tap mean | 32-tap mean | 32-tap p99.9 | 32-tap worst |
|---|---:|---:|---:|---:|---:|
| 44.1 kHz | 32 | 7.0 % | 8.8 % | 23 % | 41 % |
| 48 kHz | 32 | 7.5 % | 9.5 % | 24 % | 72 % |
| 48 kHz | 512 | 7.5 % | 8.9 % | 13 % | 13 % |
| 96 kHz | 32 | 15.0 % | 18.9 % | 48 % | 80 % |
| 96 kHz | 512 | 14.9 % | 17.8 % | 26 % | 27 % |
| 192 kHz | 32 | 29.8 % | 37.9 % | 95 % | **154 %** |
| 192 kHz | 512 | 29.3 % | 35.5 % | 54 % | 55 % |

Worst cases on a desktop include interruptions by Windows. Even so, 192 kHz at 32 samples is too close.

**Voice limits**

| Host rate | Hard limit |
|---|---:|
| Up to 96 kHz | 64 |
| Above 96 kHz | 32 |
| 192 kHz, if 32 lacks headroom in the final engine | 24 |

The same prototype at 192 kHz, every voice on the 32-tap kernel with a filter, over two runs of 20 s of audio:

| Voices | Block | Mean | p99.9 | Worst |
|---:|---:|---:|---:|---:|
| 32 | 32 | 18–19 % | 43–45 % | 144–195 % |
| 32 | 64 | 18 % | 39–40 % | 54–66 % |
| 24 | 32 | 13–14 % | 30–32 % | 88–106 % |
| 24 | 64 | 13 % | 30–31 % | 48–54 % |

The mean and p99.9 leave room at 32 voices. The single worst blocks do not, but isolated spikes also appeared with 24 voices and once with 64 at 96 kHz (103 %), so they may be Windows interruptions. This does not settle the question.

**Rule for Milestone C:** at 192 kHz, the final engine must run 32 filtered voices at 32-sample blocks with a mean under 25 %, p99.9 under 60 %, and no more blocks over the deadline than an empty engine on the same machine. If it fails, the limit at that rate becomes 24. **Interpolation quality is never reduced to keep a voice count.**

This prototype leaves out note resolution, full envelope logic, loop seams and Freeze. Milestone C repeats the table with the real engine.

## 8. Notes, voices and stealing

### Resolving a note

1. Validate. Velocity zero becomes a note-off.
2. Read the key's zone bitset. Drop zones failing velocity, Select, mute or solo.
3. For each round-robin group with eligible members, choose the one after the last played. Advance that group once.
4. Weight = key fade × velocity fade × Select fade.
5. If more than 8 zones remain, keep the 8 highest weights, ties broken by zone ID, and count the overflow.
6. Normalise within each mapping group.
7. Reserve voices and a ledger entry, then start all voices or none.

Velocity chooses and crossfades zones. **It never scales level otherwise:** a zone at full weight plays at its set gain at any velocity.

### Crossfades and groups

Fades are linear, from the range edge inward. Zero length is a hard edge. Notes 0 and 127 and velocity 127 reach full weight in an unfaded zone.

For each mapping group:

```
normalisedWeight = rawWeight / max(1.0, totalWeight)
```

| Case | Raw weights | Result |
|---|---|---|
| One zone fading in at the edge of the map | 0.3 | 0.3: the fade is kept |
| Complementary overlap | 0.3 + 0.7 | 0.3 + 0.7 |
| Overfull overlap | 1.0 + 1.0 | 0.5 + 0.5 |
| Underfull overlap | 0.2 + 0.3 | 0.2 + 0.3: not boosted |

- `totalWeight` covers only zones still eligible after mute, solo and round-robin selection. A muted zone or an unselected round-robin member never affects it.
- **Each mapping group is separate.** Zones in different mapping groups, or in different layer groups, never affect each other's level.
- A zone with no mapping group keeps its raw weight.
- Groups and layers are added with no overall scaling.

| Import mode | Mapping group | Layer group | Round-robin group |
|---|---|---|---|
| Tuned | One shared | None | None |
| Layered | None | One per file | None |
| Round robin | None | None | One shared |

**Invalid round-robin groups:** members need identical ranges, fades, mapping group and layer group. The lowest-ID member is the reference. Mismatched members do not play and are flagged in the UI and load report. The editor applies range edits to the whole group by default, so this should be rare.

**Sequence state** stores the last played member's ID per group, so adding or muting a member does not disturb the order.

**The 8-zone limit is tight:** one layer crossfading in key, velocity and Select can need 8 zones alone. Keep 8 for C, with a warning when an instrument can exceed it.

### Stealing

Whole notes only: the oldest released note first, then the oldest held. Capacity for the full new note is reserved first. To avoid clicks without extra voices, each stolen voice's last output value joins one shared residual that decays over about 3 ms.

### Note ledger

256 fixed entries, in one FIFO per channel and note.

| Event | Behaviour |
|---|---|
| Note-off, or velocity-zero note-on | Releases the oldest entry for that channel and note |
| Note matching no zone | **Still gets an entry**, or its note-off would release a different note |
| Finished or stolen note | Entry stays, silent, until its note-off |
| Sustain | Per channel. Note-offs mark entries; pedal-up releases them |
| All Notes Off (123) | Normal release of that channel, regardless of pedal |
| All Sound Off (120) | About 3 ms fade, then silence |

**Overflow.** A host that never sends note-offs would fill the ledger with silent entries and block every new note. When full:

1. Evict the oldest silent entry that is first in its FIFO and record one "owed" note-off for that key. The next note-off there is absorbed, so pairing stays exact.
2. If no such entry exists, reject the new note and count it. Its note-off is absorbed once that key's FIFO is empty.

Known limit: if a note is rejected and the same key is accepted again while held, those two may swap pairing.

## 9. Saved state

### Format

The loader's limits stay as they are: 256 KB, 512 elements, 4,096 attributes, 4,096 entities. The whole project is refused above any of them. One attribute per property would break the attribute limit at about 100 zones.

One `Multisampler` child is added beside `Sample`, with one text attribute per section:

```
<Multisampler format="1" engine="chopper" instrument="..." assets="..." groups="..." zones="..."/>
```

- **Explicit text records**, not memory dumps: a record count, then fixed-order fields with separators. Numbers are decimal and locale-independent. `PadFx::toString` sets the precedent.
- **Names and paths are base64url-encoded UTF-8.** JUCE writes each non-ASCII character as an entity, and 128 paths in a non-Latin script could pass 4,096.
- **New fields** are appended with a new format number. Readers accept older formats and fill defaults.
- The library path is not stored; it is rebuilt from the hash and extension.

### Size

Estimates at every limit, to be replaced by the maximum-size test:

| Part | Worst case |
|---|---:|
| Existing chopper project (measured in `hardening_test`) | 26 KB |
| 256 zones × about 300 bytes | 75 KB |
| 128 named UI groups, and other groups | 25 KB |
| 128 assets without original paths | 32 KB |
| **Left for original paths and margin** | **about 98 KB** |

The writer measures the branch against a 192 KB quota, and the finished project against the loader's own limits. If long paths would exceed either, the longest are left out and those assets are found by hash. **The plug-in must never write a project it would refuse to open**, and a test enforces that.

### Validation

| Case | Result |
|---|---|
| Wrong record count, bad number, wrong field count, over any limit | Multisampler is rejected as a whole and starts empty |
| Number valid but out of range, or not finite | Clamped or defaulted |
| Zone refers to a missing asset or group, or an ID repeats | Reference cleared or record dropped, and reported |
| Newer format number | Not loaded; the original text is kept and saved back |
| Unsafe or network path | Never opened; reported as missing, can be relinked |

Counts are checked against the limits **before** anything is allocated.

**Malformed data cannot stop the chopper.** The chopper is restored first, by the existing code. The multisampler is then decoded into a temporary instrument, inside its own exception guard, and swapped in only if it is accepted. A rejected branch's text, if within the quota, is kept and saved back until the user edits the multisampler, so a fault here does not destroy work.

This covers damage inside the branch. A file that is not valid XML, or exceeds the loader's limits, is still refused whole, as today.

### Engine selection and legacy projects

`applyState` sets the engine explicitly on **every** restore:

1. Reset the multisampler to empty and **select the chopper**.
2. Reset all multisampler parameters the project lacks to their defaults. From JUCE's source, `replaceState` keeps the *current* value of a missing parameter, so this cannot be left to JUCE.
3. Restore the chopper as today.
4. If a valid `Multisampler` branch exists, load it and its saved engine choice.

Any project without a valid branch therefore ends with the chopper selected.

**Regression test:** select the multisampler and play it, load a legacy project, then check that the chopper is selected, the multisampler is empty, its parameters are at defaults, and a MIDI note produces the same audio as in a fresh instance. It is repeated for a malformed branch and for a restore from another thread.

### Other rules

- `Sample` and `.flayrkit` are untouched. `saveKit` never sees the new branch.
- Zones and asset records are restored at once, with audio marked pending. Saving writes the model, so saving during a load is always complete.
- Missing assets are reported one by one. A generation number discards results from an earlier project.
- The branch is rebuilt only when its model changes, because off-thread saves refresh state about ten times a second.
- **Going backwards:** an older version opens a new project and plays the chopper, but drops the multisampler when it saves. This belongs in the release notes.

## 10. Parameters and milestone scope

| Host parameter | Milestone |
|---|---|
| Gain, Select, pitch | C |
| Attack, release | C |
| Decay, hold, sustain, curves; filter envelope | E |
| Filter cutoff, resonance, tracking, envelope amount | E |
| Glide time, Freeze position | E |

Filter type, envelope mode, glide mode, Freeze on/off and playback engine are saved but not automatable. All zone fields are internal data. New parameters use version hint 2, so AU hosts keep the existing order.

**Basic envelope (C):** linear attack 1–2,000 ms and release 1–4,000 ms, one setting for the instrument. The 1 ms minimum prevents clicks.

**Basic loop (C):** per zone, on or off, forward only, with editable start and end. The loop continues through the release. Ends are kept inside the playback range and at least 64 frames apart. Near the seam, the interpolator reads around the loop, so a correctly set loop has no interpolation click. There is no crossfade until E, so a badly placed loop can still click. C sets loops through the model and saved state; D adds the editor controls.

### Freeze (Milestone E)

A stopped playhead on a plain repitch engine repeats one sample value, which is silence. Freeze therefore keeps reading short windows of audio around the frozen position.

**Windowing**

1. Two windows overlap by half. Each is 60 ms of output with a Hann shape, so together they always add up to 1.
2. Each window reads forward at the voice's normal pitch increment, through the same interpolator, centred on the frozen position. Pitch therefore works as in normal playback.
3. **Each new window is aligned with the one before it.** Its start moves by up to 12 ms to where the two waveforms match best over their overlap.
4. The search is spread over the preceding half window, so many frozen voices cannot all search in one block. Its cost per block is fixed.

**Why alignment is needed.** Tested at −12, 0, +7 and +12 semitones, at 44.1 and 96 kHz:

| Source | Level change within the source | Windows only | Aligned windows |
|---|---:|---:|---:|
| Sine, 110 Hz | 0.7 dB | up to 7.3 dB | up to 0.8 dB |
| Sine, 447 Hz | 0.1 dB | up to 7.8 dB | up to 0.6 dB |
| Sawtooth, 220 Hz | 0.9 dB | up to 6.2 dB | up to 1.0 dB |
| Three-note chord | 9.6–9.9 dB | up to 6.8 dB | up to 7.6 dB |

A chord beats naturally, so its level changes in the source too. Noisy or percussive material has not been tested; repeated windows may give it an audible 33 Hz flutter.

**Transitions**

| Event | Behaviour |
|---|---|
| Position moves | Smoothed, then picked up by the next window. A window never jumps while sounding, so the change is a crossfade of about 30 ms |
| Freeze on | 10 ms crossfade from normal playback to the windows, starting at the current playhead |
| Freeze off | 10 ms crossfade back. Normal playback resumes from the frozen position |
| Near the zone's edges | The window moves inward to stay inside the playback range. If the range is shorter than one window, it reads back and forth inside it |
| Note-off, stealing, loops | Release and stealing work as usual. Loop settings are kept but ignored while frozen |

In the test, jumping the position by half a second produced no step larger than the source's own steepest one: no clicks.

**Cost:** two reads per voice plus the search, so the voice limits must be measured again in E.

**Tests in E:** level stability against the source, pitch, position jumps and sweeps, on/off at any point, range edges, very short ranges, noise and drums, at several pitches and at 44.1, 48, 96 and 192 kHz. **No Freeze control appears until these pass.**

### P1/P2/P3 (deferred)

Milestones B to D add no fields, saved data, controls or modulation code for them. Milestone E returns with a concrete proposal of what they would control, for approval before any implementation. The format number lets fields be added later without breaking older projects.

### Remaining conflicts in the brief

| Issue | Proposal |
|---|---|
| D's zone inspector lists loop mode, loop crossfade and P1/P2/P3 | D shows on/off, start and end. Loop mode and crossfade follow in E |
| D's instrument inspector lists filter, glide and Freeze | D shows only what C implemented |
| "Instrument-level modulation" is undefined | Deferred with P1/P2/P3 |
| Pitch bend and aftertouch are not mentioned | Out of scope unless requested |

The Bitwig 6.1 notes support treating Freeze on/off, engine and envelope mode as non-automatable. Its online guide predates 6.1, so the release notes take precedence.

## 11. Memory

| | 44.1 kHz file | 48 kHz | 96 kHz | 192 kHz |
|---|---:|---:|---:|---:|
| Stereo, per minute | 20.2 MiB | 22.0 MiB | 43.9 MiB | 87.9 MiB |
| Minutes in 1 GiB | 50.7 | 46.6 | 23.3 | 11.7 |

Cost now depends mainly on the **file**. The host rate matters only for reduced copies: a lower rate can require more of them. If one does not fit, the asset still loads and plays, so changing a project's sample rate cannot cost the user an asset.

**One pool of 1 GiB per plug-in instance**, shared by every multisampler asset. It is not per instrument or per asset. With 128 assets, that allows about 24 s each at 44.1 kHz stereo, or less where reduced copies are needed.

**What counts**

| Counted | Detail |
|---|---|
| Decoded audio | Once per unique file |
| Reduced copies and any later engine buffers | Yes |
| Stems | Yes, if the multisampler ever has them. It has none now |
| Replaced audio still sounding or waiting to be freed | Yes |
| Temporary loading memory | Yes, for as long as it exists |
| Display overviews | Separate, bounded at 16 MiB |
| The chopper's audio | No. It is a separate engine with its own rules |

**Loading memory.** Audio is decoded straight into its final buffer. The overview is built block by block instead of from a full mono copy. A mono file briefly needs twice its final size, because the existing reader always produces two channels, so that peak is reserved first and the excess returned afterwards. Files decode one at a time.

**Identical files** share one decoded buffer, matched by the SHA-256 of the file. Each asset keeps its own name, path and zones. To be sure the hash matches the audio, the plug-in decodes the library copy, which is stored under that hash. If no library copy could be made, the file is not shared. The same recording in two formats counts as two files.

**Enforcement**

- Peak space is reserved from the checked header before decoding.
- Originals come first. Reduced copies use what is left, and are dropped if an original needs the space.
- A file that does not fit is rejected by name, with its path kept for retry. Existing originals are never evicted.
- **Opening another project** can leave old audio waiting to be freed. New files wait up to 5 s for that space before being rejected, so a project that fits is not refused because of the one before it.
- The existing per-file guards still apply.

**Limits to note:** the pool is per instance, so several instances can exceed physical memory. Imports are also copied into the sample library, as the chopper does.

## 12. Files and tests

**New, under `Source/msampler/`**

| File | Contents | JUCE | Milestone |
|---|---|---|---|
| `Types.h` | Limits, IDs, zone, groups, sanitising | No | B |
| `Assets.h/.cpp` | Registry, budget, import worker, reduced copies | Yes | B |
| `Snapshot.h/.cpp` | Snapshot and builder | No | B |
| `State.h/.cpp` | Saved format and validation | Yes | B |
| `Instrument.h/.cpp` | Message-thread model, history, publishing | Yes | B |
| `Resolver.h`, `Ledger.h`, `Engine.h`, `Dsp.h` | Audio engine | No | C |

`Source/ui/msampler/*` follows in D.

**Modified:** `PluginProcessor.h/.cpp` (one member and hooks in `prepareToPlay`, `processBlock`, the timer, state build and apply); `PluginEditor.*` and `ui/TransportBar.*` in D; `CMakeLists.txt`, `cmake/Fuzzers.cmake` and `ci.yml` for new sources and tests.

**Untouched:** `Sampler.h`, `Renderer.*`, `SampleLoader.*`, `PadFx.h`, `Ott.h`, `Pattern.h`, `Analysis.h`, `stems/*` and the existing chopper panels.

**New tests**

| Test | Proves | From |
|---|---|---|
| Golden chopper renders | Output matches renders recorded before the first edit | B |
| Engine isolation | Multisampler notes never drop cues, move pads or trigger learn | C |
| Legacy selection | §9, including malformed and off-thread restores | B, with multisampler audio in C |
| Maximum-size project | Every limit reached, with long and non-Latin names and paths; saves, reopens and matches | B |
| Malformed branch | Truncated, bad counts, bad numbers, huge counts, duplicate IDs: **the chopper restores identically each time** | B |
| Fuzzing | `fuzz_state_restore` seeds for the new branch | B |
| Names | Cut only at whole characters, in 1- to 4-byte scripts; invalid UTF-8; paths and metadata never cut | B |
| Memory accounting | Peak and steady use, identical files shared, mono peak, replacing a full project with another full project | B |
| Loading | Budgets, cancellation, missing assets, relink, save during load, legacy kit | B |
| **Edit while holding** | §6: 20,000 edits with a held note; snapshot and asset counts stay flat and return to the start. Also under ASan and TSan in a new Linux CI job | C |
| Engine | Everything in §17 of the brief that falls in C, with generated tones | C |
| Crossfades | Single-zone fade in and out, complementary, overfull and underfull overlaps, round-robin alternatives, muted and soloed zones, independent mapping groups and layers | C |
| Playback quality | Pitch, aliasing and level at file and host rates from 44.1 to 192 kHz; rate change without reloading | C |
| Allocation | No `new` or `delete` on the audio path | C |

Golden renders may differ between compilers, so they are recorded per platform.

**Existing issue, left alone:** the chopper adds pattern and UI notes to the host's `MidiBuffer` on the audio thread, which can allocate. The multisampler uses fixed arrays.

## 13. UI, plan and risks

**UI (D).** A `CHOP | MULTI` switch in the header swaps everything below the transport bar. A fifth workspace tab would not work, because the waveform above it always shows the chopper's sample. Keys, drops and undo buttons go to the active view **before** any chopper handling. The multisampler has its own undo and change messages.

| Step | Scope |
|---|---|
| CI repair | Done: merged, and checked on `main` |
| B1 | Record golden chopper renders |
| B2 | Types, registry, loader, budget |
| B3 | Snapshot, saved state, engine selection, legacy rules, fuzz seeds |
| C | Engine, MIDI routing, basic envelope and loop, stress test |
| D to G | As in the brief, with the changes in §10 |

During B the multisampler makes no sound, so users see no engine switch until it works.

**Benchmarks in C:** the §7 table with the real engine, blocks from 32 to 4,096 samples, eight-zone chords, continuous stealing, and edits while holding. Memory is measured at the full budget and after 100 instrument swaps.

**Pass marks** on this machine, with every voice on the 32-tap kernel and a filter, at 32-sample blocks: mean under 25 % and p99.9 under 60 % of the deadline, for 64 voices at 96 kHz and for the final limit at 192 kHz. Memory returns to its starting level after the swaps.

| Risk | Mitigation |
|---|---|
| A `processBlock` change alters the chopper | Golden renders recorded first |
| A saved project becomes unopenable | Quota on save, encoding, maximum-size test |
| A lifetime race | Tested design, ASan and TSan in CI |
| Aliasing near an increment of 2 | Kernel tuning in C, longer kernel as fallback |
| 192 kHz overload | 32-voice limit above 96 kHz, 24 at 192 kHz if needed |
| Freeze sounds unstable on some material | Alignment, plus tests on noise and drums before any control appears |

## 14. Approval

No questions are open for Milestones B to D. Two items return to the reviewer later, as agreed:

- **Milestone C:** the measured voice limit at 192 kHz, 32 or 24.
- **Milestone E:** the proposal for P1/P2/P3.

**Milestone B starts only once this report is approved.**

## Appendix: method and confidence

- **Measured:** builds, tests and CI; the §6 stress test; CPU, interpolation and aliasing in §7; Freeze windows in §10; snapshot retention. Prototypes were throwaway programs outside the repository, not the final engine.
- **Read from source or logs:** existing behaviour, JUCE's parameter restore and its entity escaping. Neither JUCE behaviour was run as a test; the §12 tests will cover both.
- **Estimated:** saved-state sizes. The full cost of Freeze is unknown until E.
- **Bitwig material** was read as summaries made by a fetch tool.
