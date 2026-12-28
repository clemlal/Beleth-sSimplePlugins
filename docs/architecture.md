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
| `src/bsp/net` | Local network audio, see [network.md](network.md) |
| `src/bsp/gui` | Software canvas, the self-building editor, one small window file per system |
| `plugins/<name>` | One file per plugin |
| `resources/ir`, `resources/samples` | Impulse responses and sampler sounds, with their credits |
| `packaging` | Installers for each system, made by `package.sh` |
| `tests` | Tests, screenshots and benchmark |

## Threads

- **Audio thread**: `Processor::process`, notes, `reset`. No allocation, no locks, no files. A test enforces the first.
- **Main thread**: everything else. Slow work goes in `runOnMainThread`, requested through `wantsMainThread`. The convolver
  is the example to follow: it builds a new engine there, passes it on with `Handover`, and crossfades. `Handover` also
  brings the old one back, so that the audio thread never frees memory.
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

## Tails

`tail()` says how long the sound goes on after the input stops, until it is 80 dB down. The adapter adds the latency and a
little margin. `kEndless` is for plugins that may sound at any time.

## More than stereo

A plugin that lists `outputLayouts` lets the host choose one of them. The processor learns which from
`Telemetry::outputLayout` and writes to as many of `AudioBlock::out` as it has speakers. All others are stereo.

## Audio files inside a plugin

`beleth_embed_audio(<plugin> <folder>)` in `plugins/CMakeLists.txt` puts the files listed in the folder's `index.txt` into
the binary, as `kBuiltIn`. Projects store the position in that list, so new files go at the end. `tools/prepare_audio.py`
trims, normalises and compresses recordings. Set `PluginInfo::fileParam` to the parameter that chooses between them, so that
opening a file selects it.

## Adding a plugin

1. Copy `plugins/trim` to `plugins/<name>`. Rename the namespace, the file and the id.
2. Fill in the parameter table. The window builds itself from it; `onPage` groups parameters into tabs. Add a few presets
   that each do a real job.
3. Write the `Processor`. Optionally add a `Graph`.
4. Add a line to `plugins/CMakeLists.txt` with a new four-character Audio Unit code, `INSTRUMENT` or `NOTE_EFFECT` when
   it is one, and `NOTES_IN` for an audio effect that listens to notes.
5. Add it to `tests/rig.hpp`. The `all_` and `host_` tests then cover it: random settings, block sizes, silence, allocation,
   saved state. Add tests for what makes it special. MIDI effects go in `tests/test_midi.cpp`.
6. Look at it with `beleth_screenshots <folder>`, and check its cost with `beleth_benchmark`.
