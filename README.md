# ChimiChop

Free, open-source sample chopper for your DAW. Drop in any track and ChimiChop finds its tempo
and key, chops it onto pads, and lets you play it in any key at any tempo. It splits the track
into stems (vocals, drums, bass and more) on your own computer, and every pad can play just the
stems you want.

**VST3 on Windows, VST3 and LV2 on Linux.**

![ChimiChop](docs/main.png)

## What it does

- **Auto-chop.** Tempo, beat grid, key and transients are detected the moment a file loads
  (after separating stems, tempo and key are detected again from the drums and bass, which is
  more accurate). Uncertain detections are marked with a **?**; click the BPM or key for the
  ranked alternatives, or use **TAP** to tap the tempo in.
  Cues land on the strongest musical hits, or every beat, every 2 beats, every bar, or evenly.
  Drag any cue flag to move it (it snaps to the nearest transient), double-click to place one.
- **64 pads in 4 banks.** Each pad has its own level, pan, filter, attack, release, key shift and
  time stretch (both with HQ Stretch), Trigger / Gate / Loop mode, reverse and choke group.
  Pad A1 is C1 (MIDI note 36), like a drum rack.
- **Stems.** One click separates the track with Demucs v4, fully offline. Mix, mute and solo stems
  globally, and choose which stems each pad plays: an acapella on one pad and the drums of the
  same bar on the next.
- **HQ Stretch.** Change key and tempo independently with high-quality stretching. Pick a
  target key by name (with key-wheel codes like 8A) and ChimiChop takes the shortest route there. Host
  Sync follows your session tempo and knows about half and double time, so a 90 BPM loop in a
  180 BPM session isn't stretched to twice its speed. **FORMANT** keeps vocals sounding natural
  when shifted. Switch HQ Stretch off for tape-style speed and pitch together.
- **Keys mode.** Play the selected pad across the keyboard (C3 = original pitch). Every note is
  rendered with HQ Stretch, so high notes don't get shorter and low notes don't drag.
- **Quantize** hits to the session grid (1/32 to 1 bar).
- **Drag any pad out** of the plug-in to drop its slice into your DAW or Finder, at the current
  key and tempo. The exported file is rendered by the same engine you hear: its key shift, time
  stretch, stems, reverse, level, pan, filter and attack/release are all in it.
  **EXPORT** writes the whole track, its stems, or a bank of slices in the background (with
  progress and **Cancel**), streaming straight to disk. Drag-to-export prepares its file first,
  so it is ready the moment the drag starts.
- **MIDI in.** Channel-aware note handling (the same note on two channels releases independently),
  sustain pedal (CC64), and per-channel all-notes-off. Mono and stereo output tracks both work.
  Every pad's note can be remapped: click the note in the pad inspector, then play the note you
  want (**KIT ▸ Reset MIDI notes** puts the C1-upwards map back). Expression is not
  implemented yet, and the pitch wheel only in the multisampler.
- **Multisampler.** Press **KEYMAP** to see the same instrument as a key map: your chops are
  its first samples, on their pads' notes, still following the tempo, stems and pad effects. Drop more
  samples on a key or pad for round robin, layers, velocity splits or the **SELECT** knob. Map or list
  view, **DISTRIBUTE** (or right-click the map or list) for even key, velocity or select ranges, **TUNE** (semitones) and **FINE**
  (cents) per sample, start, end, play start, one-shot
  and loop (with crossfade, or ping-pong) per sample, edit points that snap to zero crossings
  (Ctrl/Cmd-drag for fine moves), double-click to hear one sample on its own, and envelopes, glide, pitch wheel and poly or
  mono for the whole instrument. **PADS** and **KEYMAP** are two views of one instrument: your notes
  reach both, a slice plays once, through its pad, and every sample goes through a pad's
  level, pan, filter, choke group, effects and output (the **PAD** knob picks which), and its
  envelopes are on the **GLOBAL** tab.
- **Tracks.** Load several samples and each gets a tab above the waveform: chop one,
  switch, chop the next. Every track's pads keep playing at the project's tempo and key; clicking a
  pad puts its track back on screen. **+** loads files or opens the multisampler's samples as tracks,
  and projects and kits keep them all.
- **Undo and redo.** Every edit is reversible, one step per gesture: a cue drag, a multi-pad knob
  move, an auto-chop or a whole kit load is a single **Cmd/Ctrl+Z** (**Shift+Cmd/Ctrl+Z** redoes).
- **Kits.** **KIT ▸ Save kit** writes the pad layout (cues, levels, pitch, envelopes, stem masks,
  choke groups, playback modes, note map and tempo/key) to a `.flayrkit` file, so the same layout
  can be opened in another project. Kits reference the source audio rather than embedding it, and
  refuse to load when that file has gone, instead of opening an empty layout.
- DJ-style filter, velocity sensitivity, mono or polyphonic playback.

## The interface

One window, three contextual workspaces under the waveform. The waveform stays the centre of the
instrument; the workspace below it changes with what you are doing.

![PAD workspace, Two Banks](docs/ui/after-banks-two.png)

- **PAD.** The 4 x 4 banks use all the room they are given: one bank fills the whole area, two
  share it evenly, and 2x2 or All Banks lay all four out together. Any bank can be popped out into
  its own always-on-top window and brought back. Pad names, durations and keys scale with the pad.
  The inspector on the right edits the selected pads, or every selected pad at once.

- **Pad FX.** Every pad has its own channel strip, opened from the **FX** button in the inspector
  (it shows a dot when the pad has effects set). The button swaps the level / pan / filter knobs
  for the effects (**drive**, **bitcrush**, **chorus**, **delay** with time and feedback,
  **reverb** with size) and swaps the pad grid for a **5-band parametric EQ** drawn as a curve:
  drag a point for frequency and gain, wheel for bandwidth, double-click to flatten it. The button
  turns into a return arrow; press it to go back to the normal controls and the pads. The effects
  panel also holds the pad's **output** selector and a reset. Edits apply to every selected pad
  and are saved with the project and in undo. A pad with a flat EQ and no effects skips the strip
  entirely, so 64 idle pads cost nothing.
  **Separate mixer channels:** the plug-in offers 16 stereo outputs. Route a pad to *Out 2-16* and
  enable that output in your host (FL Studio: the plug-in's output routing; Ableton: the extra
  outputs; Bitwig: its multi-out); each routed pad then gets its own mixer channel. A pad routed to
  an output the host has not enabled plays on the main output, so nothing goes silent.

![Pad FX: EQ replaces the pad grid, effects replace the knobs](docs/ui/after-fx.png)

- **GLOBAL.** A sixteen-step row sits at the top: each step plays a pad (a slice is a pad) or, when
  it names none, a MIDI note for the multisampler. Push a step to add it or take it out, drag up
  and down on it for its velocity (or, with the mode above the row, its **PAD / KEY** or its **GATE**),
  and set the selected step's pad, note, length, velocity and gate in the row below. Every step
  shows all three at once: velocity as a cyan fill, its pad or key as a pink dash at its pitch, and
  its gate as a purple bar along the bottom. **CHANCE** sets how likely a step is to play each time
  the row comes round (100 % always, 50 % one time in two); a step below 100 % shows it in its corner. The built-in rhythms (Up, Down, Up-Down, Random, 8ths, Gallop, Offbeat, 3-3-2,
  Stutter) fill the row as presets, and editing a step makes it **CUSTOM** from there. **START**
  runs it in time with the host tempo and position (free-running at the track tempo when the host
  is stopped); it plays the selected pads (two or more), otherwise every chopped pad in the current
  bank, and slices are pads. Rate (1/8, 1/16, 1/32, triplets) and gate are adjustable. Pull the
  **DRAG MIDI** chip into your DAW's piano roll or a MIDI track to get the row as a MIDI clip on
  its pads' keys (saved in `Music/ChimChops/Sequences`), ready to edit.
  Below the row: Volume, filter, velocity and **OTT**, then **Pitch** (the same transpose as the key target),
  **Attack** and **Release** (added to every pad's own envelope, 0 = as set), and the **Mono**,
  **Keys**, **Follow** and **Stretch / Repitch** toggles. Stretch / Repitch switches every slice
  between time-kept stretching and tape-style pitch in one undoable step. Quantize and Auto-Chop
  sit below, and the stem mixer fills the right-hand side as a 2 x 2 grid. **OTT** is a one-knob
  multiband upward/downward compressor on the output (three bands, high downward thresholds so it
  mostly lifts what is quiet, with the mids lifted a little less for a smile shape); 0 % is off.
  The **ENVELOPES / LFO + RANDOM** switch shows the instrument's amp, filter and pitch envelopes,
  or an LFO (with a scope of its wave, scrolling while it runs) and random (sample and hold) that move volume, pan, cutoff, pitch, play start, select
  and glide on the pads, and the PAD, NOTE and VELOCITY each step of the row plays. **PER NOTE** on
  the random and **+/- PER NOTE** on the envelopes make every hit vary at random on its own.

![GLOBAL workspace](docs/ui/after-global.png)

- **STEMS.** The dedicated mixer: one wide channel per stem with a waveform preview, level fader,
  dB readout, mute and solo.

![STEMS workspace](docs/ui/after-stems-tab.png)

- **Header.** **PADS / KEYMAP**, play, **ARCHIVE** (browse and grab audio from the Internet Archive),
  the position readout, load, kit, **undo / redo**, a **master volume** knob,
  **EXPORT**, **INIT** (back to how the plug-in starts) and appearance. The waveform is a cyan-to-pink gradient by default; Appearance has a
  switch for a calmer cyan/teal, plus hue, colour, contrast and glow.

More captures (every bank layout, a floating bank, the minimum and expanded window sizes) are in
[`docs/ui`](docs/ui/README.md).

## Install

Grab the latest version from **[Releases](https://github.com/Chimthuwu/Chimi-Chop/releases/latest)**.

| Your computer | Download | Formats |
|---|---|---|
| Windows 10/11 (64-bit) | `ChimiChop-<version>-Windows-Setup.exe` (installer) or `ChimiChop-<version>-Windows-Portable.zip` (VST3 + standalone app) | VST3, standalone |
| Linux (x64) | `ChimiChop-<version>-Linux-x64.tar.gz` | VST3 + LV2 |

### Windows
Run the installer. It puts the plug-in in `C:\Program Files\Common Files\VST3`.

### Linux
```sh
tar xzf ChimiChop-*-Linux-x64.tar.gz
cd ChimiChop-*-Linux-x64 && ./install.sh     # installs to ~/.vst3 and ~/.lv2
```

### The stem model

The first time you press **SEPARATE STEMS**, ChimiChop downloads the Demucs model (84 MB, once)
and checks it against a pinned SHA-256. After that everything runs offline. On Linux, or to
install it ahead of time, run `scripts/fetch-model.sh`. Stems are cached per file, so reopening a
project doesn't separate again.

## Using it

1. Drag a track onto the plug-in (or press **LOAD**). WAV, AIFF, FLAC and MP3 work on every
   platform, from your file browser or your DAW's browser. Formats the operating system or the build
   can decode load too (WMA on Windows, Ogg Vorbis where its decoder is built in); the file chooser
   lists exactly what this machine can read.
2. **Create slices:** select an empty pad and use **Create Slice at Playhead**. While the track
   plays, MIDI hits on empty pads still drop cues and **SNAP** can move a late tap back to its
   transient. **AUTO-CHOP** also offers beat, bar, random, and transient-based slicing.
3. **Edit on the waveform:** drag a cue flag or line to move its start and drag a selected slice's
   bottom handle to change its end. Shift-drag a range, then select an empty pad and choose
   **Assign Waveform Range**. Alt-drag a slice onto an empty pad to copy it. Use **Reverse** or **R**
   to change direction for selected slices, or right-click a pad or waveform region to reverse
   that slice. Use **Page Up** or **Page Down** to transpose selected slices by a semitone.
   Hold **Shift** to transpose by an octave. Numpad **+** doubles slice speed and numpad **?** halves it.
   Numpad **\*** switches the selection between Stretch and Repitch. Repitch raises the pitch as the
   slice speeds up and lowers it as the slice slows down. Press Enter on the waveform to audition the selected slice.
4. **Work across banks:** choose **Single**, **2 Banks**, **2x2**, or **All Banks**. The editor's
   minimum size grows with the workspace so all controls fit. Use **A?D** to show or hide banks. Click a bank's header to set the computer-keyboard bank and **Float Bank**
   to open it separately. Use **Always on Top** to pin it and **Reattach** to put it back in the
   workspace. Shift-click pads to select across banks. Drag to move, Alt-drag to copy, or hold
   Alt+Shift to move across windows. The bank menu selects or clears just that bank. MIDI from
   your controller or DAW plays pads without changing the one you're editing; switch on **FOLLOW**
   (GLOBAL tab) to have the inspector follow MIDI hits instead. To remap a pad, click its note in
   the inspector and play the new note.
5. Set the **KEY** and **TEMPO** you want. If a detection is off (marked **?** when unsure),
   click the BPM or key for alternatives, use **/2**, **x2** or **TAP**, or type the tempo in.
6. **Drag pads out** of the plug-in into your DAW (several at once when selected). Slices are
   saved in `Music/ChimChops/Slices`, so your project keeps finding them.

The plug-in takes your computer keyboard while you're working in it; click your DAW to give it
back.

Projects remember the file path, cues, pad settings and detected tempo and key. Every sample you
load also gets a copy in `Music/ChimChops/Samples` (a clone that takes no extra space where the
disk supports it, and one copy per sound however often you use it), so projects reopen even in
hosts that only let plug-ins read a few folders, such as Logic. If both the file and its copy are
gone, drop the file on the plug-in again to relink. Samples on network shares are never opened
automatically when a project loads; drop them on the plug-in to relink.

**Where ChimiChop keeps files, and how to clear them.** On every platform the copies in
`Music/ChimChops/Samples` stay until you delete them, and on Windows and Linux (no clones) each one
takes the full size of the sample. Projects store the copy's path, whose name is a SHA-256 checksum
of the audio. Delete the folder whenever you like: projects whose original files are still in
place just make a new copy the next time they load. Separated stems are cached per sample (Windows
`%APPDATA%\ChimChops\stems`, Linux `~/.config/ChimChops/stems`) and can be deleted the same way:
stems are separated again when needed. The stem model is in `ChimChops/models` (Windows `%APPDATA%`,
Linux `~/.local/share` or `$XDG_DATA_HOME`).

## Building from source

Needs CMake 3.24+ and a C++17 compiler. JUCE, Signalsmith Stretch and Eigen are downloaded at
configure time. Windows (VST3 and standalone) and Linux (VST3, LV2 and standalone) are the
supported platforms; configuring anywhere else stops with an error. The Linux release tarball
contains the VST3 and LV2 only, as in the install table above.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

The plug-ins are copied into your user plug-in folders after building
(`-DFLAYR_CHOP_COPY_AFTER_BUILD=OFF` to skip). `-DFLAYR_CHOP_BUILD_TOOLS=ON` adds
`FlayrChopSnapshot`, which loads a track without a DAW, renders the UI to a PNG and plays every
pad into a WAV.

## License

GNU AGPLv3 (see [LICENSE](LICENSE)), because JUCE is used under its AGPLv3 option. Third-party
components and their licenses are listed in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
