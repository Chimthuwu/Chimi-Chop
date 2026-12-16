Chimi Chop 1.4.2

Closing a track no longer asks first, and Undo brings it back. Download the Windows installer or the portable zip below; the Linux package is attached too. Installing over any 1.4 keeps your projects and settings.

- **Close a track with one click.** A track tab's X closes it straight away, with no pop-up. Closing is now one undo step: the track, its audio and its pads come back together, on screen if it was (before, closing a track wiped the undo history). Right-click a tab for the menu.
- **Menus open where you click.** The INIT, KIT and EXPORT menus opened at the far left of the top bar, away from the button, so INIT's confirmation was easy to miss and INIT seemed to do nothing. They now open under their buttons.
- The status after INIT no longer shows garbled characters.

## Fixed in 1.4.1

- **INIT works straight away.** In 1.4.0 it did nothing while a job was running: the standalone reopens your last session at launch and loads its tracks one by one, and INIT waited for all of them. It now cancels whatever is running (loading, stems or an export) and resets.
- **The LFO graph follows the wave and rate.** It changes as soon as you pick another wave or turn RATE, even before the LFO moves anything, and shows one second of it: 2 Hz is two cycles, 8 Hz is eight.
- **Right-click to DISTRIBUTE.** Right-click the keymap's map or list for the DISTRIBUTE menu, at the pointer.

## New in 1.4

A multisampler built in, several tracks at once, and a step sequencer you can edit.

- **Multisampler.** Press **KEYMAP** above the pads: your chops are its first samples, on their pads' notes. Drop more samples on a key or a pad and they take turns (round robin), layer, split by velocity, or wait for the **SELECT** knob to pick one, even while a note is held. See them as a map over the keyboard or as a list, and **DISTRIBUTE** keys, velocities or SELECT evenly.
- **Per-sample editing.** **TUNE** (semitones) and **FINE** (cents) for each sample without moving its keys; start, end and play start for every sample, one-shot or loop, with a crossfade or ping-pong. Edit points snap to zero crossings so loops don't click; hold Ctrl while dragging for fine moves. Double-click a sample to hear it on its own.
- **One instrument.** **PADS** and **KEYMAP** are two views of the same instrument: every sample plays through a pad's level, pan, filter, choke group, EQ, effects and output. Amp, filter and pitch envelopes, glide, the pitch wheel, and poly or mono are on the **GLOBAL** tab. Your notes reach the pads and the keymap together, and a slice is played once, not twice.
- **Tracks.** Load several samples and each gets a tab above the waveform. Chop one, switch, chop the next: every track's pads keep playing at the project's tempo and key. Clicking a pad brings its track back on screen. Projects and kits save every track; older ones open as one.
- **Step sequencer.** The pattern tab becomes a sixteen-step row on **GLOBAL**. Each step plays a pad or a keymap note with its own velocity, length and gate, and shows all three at once: a cyan velocity fill, a pink pitch dash and a purple gate bar. Give a step a **CHANCE** below 100 % and it plays only some of the time (50 %: one time in two). Drag steps by **VELOCITY**, **PAD / KEY**, **GATE** or **CHANCE**. The old patterns are presets, the LFO (now with a live scope of its wave) and random can move each step's pad, note and velocity, and **DRAG MIDI** still drops the row into your piano roll.
- **ARCHIVE.** Browse the Internet Archive's audio collection inside the plug-in and grab a recording straight onto the waveform. No account needed.
- **Edit while it plays.** MIDI from your DAW or controller no longer changes the selected pad, so you can tweak a pad while a pattern runs. Switch on **FOLLOW** on the GLOBAL tab to have the selection follow MIDI again. Projects from 1.3 open with it off.
- **INIT.** Puts the plug-in back to how it starts (your appearance settings stay).
- **Smaller minimum window.** It now fits a 1080p screen, and all 16 track tabs stay reachable at any width.
- **Upgrading.** Projects and kits from 1.3 open sounding as they did: each pad's attack and release, the old global offsets and velocity sensitivity carry over to the new envelope controls. A project saved in 1.4 won't open fully in 1.3.
- **Platforms.** Windows (VST3 and standalone) and Linux (VST3 and LV2). macOS is no longer supported.

The stem model (84 MB) downloads on first use. ARCHIVE talks to archive.org only when you open it. See the README for install steps and SECURITY.md for how to verify your download.
