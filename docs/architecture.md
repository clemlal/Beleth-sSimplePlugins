# How it is built

Each plugin is written once, against the open [CLAP](https://cleveraudio.org) interface. clap-wrapper turns it into a VST3
and an Audio Unit.

```
host  <->  clap-wrapper (VST3, AU)  <->  clap_adapter  <->  Processor   (sound)
                                                      <->  Editor      (window)
                                         ParamStore, Telemetry: shared, lock-free
```

| Folder | Contents |
| --- | --- |
| `src/bsp/core` | Parameters, saved state, and the only code that talks to the host |
| `src/bsp/dsp` | Filters, delays, dynamics, FFT, convolution, audio files |
| `src/bsp/gui` | Software canvas, the self-building editor, one small window file per system |
| `plugins/<name>` | One file per plugin |
| `resources/ir` | Impulse responses and their credits |
| `tests` | Tests, screenshots and benchmark |

## Threads

- **Audio thread**: `Processor::process`, notes, `reset`. No allocation, no locks, no files. A test enforces the first.
- **Main thread**: everything else. Slow work goes in `runOnMainThread`, requested through `wantsMainThread`. The convolver
  is the example to follow: it builds a new engine there, hands it over with an atomic pointer, and crossfades.
- `ParamStore` and `Telemetry` hold atomics, so both sides may use them at any time.

The adapter splits blocks at every event, so automation and notes are sample accurate without any work in the plugin.

## Presets

Factory presets sit next to the parameter table, written with the same keys and the same text the window shows. Hosts refer
to them by position, so new ones go at the end. A note says when to use each one, and tests hold the plugins to it.

`PresetBank` loads and saves. A user preset is the saved state plus one line naming the plugin, in a `.belethpreset` text
file. The host sees the factory presets through CLAP preset discovery, which clap-wrapper turns into VST3 programs and Audio
Unit factory presets. After changing presets, run `beleth_preset_doc docs/presets.md`.

## MIDI effects

They derive from `NoteEffect`, which passes audio through and takes care of the hard part: `press` returns a handle, and only
that handle releases the note, so transposing while a key is down cannot leave it hanging. `StepClock` finds where musical
steps fall in a block and copes with loops, tempo changes and hosts that round the song position. MIDI leaves the plugin
through `MidiOut`, in order of time and without allocating.

VST3 has no category for MIDI effects, so clap-wrapper lists them as instruments. As Audio Units they are MIDI processors
(`aumi`).

## Limits

At most 64 parameters per plugin: above that, Ableton Live no longer shows them in its device chain.

## Latency

Report it from `latency()` and base it on stepped parameters only. When it changes, the adapter asks the host to restart
the plugin, and the new value applies from the next `prepare`.

## Adding a plugin

1. Copy `plugins/trim` to `plugins/<name>`. Rename the namespace, the file and the id.
2. Fill in the parameter table. The window builds itself from it; `onPage` groups parameters into tabs. Add a few presets
   that each do a real job.
3. Write the `Processor`. Optionally add a `Graph`.
4. Add a line to `plugins/CMakeLists.txt` with a new four-character Audio Unit code, and `INSTRUMENT` or `NOTE_EFFECT` when
   it is one.
5. Add it to `tests/rig.hpp`. The `all_` and `host_` tests then cover it: random settings, block sizes, silence, allocation,
   saved state. Add tests for what makes it special. MIDI effects go in `tests/test_midi.cpp`.
6. Look at it with `beleth_screenshots <folder>`, and check its cost with `beleth_benchmark`.
