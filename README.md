# Beleth's Simple Plugins

[![CI](https://github.com/clemlal/Beleth-sSimplePlugins/actions/workflows/ci.yml/badge.svg)](https://github.com/clemlal/Beleth-sSimplePlugins/actions/workflows/ci.yml)
[![Release](https://img.shields.io/github/v/release/clemlal/Beleth-sSimplePlugins)](https://github.com/clemlal/Beleth-sSimplePlugins/releases/latest)

Free, open source audio plugins that do one job each: simple, light, low latency, no accounts, no nonsense.

They are made for people who like the plain, practical effects that come with a DAW such as REAPER and want the same kind
of tools everywhere. Every plugin here is an original implementation with its own code, sound and interface.

![Beleth EQ](docs/images/eq.png)

## Plugins

### Level and dynamics

| Plugin | What it does | Added latency |
| --- | --- | --- |
| **Beleth Trim** | Gain, balance, width, polarity | None |
| **Beleth Gate** | Noise gate with hysteresis, hold, sidechain | None (lookahead optional) |
| **Beleth Compressor** | Soft knee, peak or RMS, sidechain, parallel mix | None (lookahead optional) |
| **Beleth Multiband** | Four-band compressor | None |
| **Beleth Limiter** | Brickwall limiter, optional true peak | 0.5 to 5 ms, your choice |
| **Beleth Transient** | Makes attacks and sustain louder or softer | None |

### Colour, space and movement

| Plugin | What it does | Added latency |
| --- | --- | --- |
| **Beleth EQ** | Eight bands, draggable curve, spectrum | None |
| **Beleth Saturator** | Tape warmth to fuzz, oversampled | 0.1 ms |
| **Beleth Echo** | Four-tap delay, in milliseconds or notes | None |
| **Beleth Reverb** | Algorithmic reverb, rooms to long halls | None |
| **Beleth Convolver** | Convolution reverb, six spaces included, loads WAV, AIFF and FLAC | None |
| **Beleth Chorus** | Chorus, flanger, doubler and vibrato | None |
| **Beleth Phaser** | Two to twelve stages | None |
| **Beleth Tremolo** | Tremolo, auto-pan and rhythmic gate | None |

### Pitch and spectrum

| Plugin | What it does | Added latency |
| --- | --- | --- |
| **Beleth Tune** | Tuner, and pitch correction for one voice | None as a tuner, 7 to 18 ms when correcting |
| **Beleth Pitch** | Pitch shifter with two voices, can keep the vowels | 21, 43 or 85 ms, your choice |
| **Beleth Spectral** | Removes noise and resonances, frequency by frequency | 21, 43 or 85 ms, your choice |
| **Beleth Vocoder** | Makes a synth, noise or the sidechain talk | None |

These have to hear a whole wave, or several, before they can work on it. That is where the latency comes from.

### Instruments

| Plugin | What it does |
| --- | --- |
| **Beleth Synth** | Small polyphonic synthesiser |
| **Beleth Sampler** | Plays one recording across the keyboard, six sounds included, loads WAV, AIFF and FLAC |
| **Beleth Drums** | Drum kit made from oscillators and noise, on the General MIDI keys |

### Tools

| Plugin | What it does | Added latency |
| --- | --- | --- |
| **Beleth Meter** | Loudness, true peak and stereo correlation | None |
| **Beleth Tone** | Test tones, noise and sweeps at exact levels | None |
| **Beleth Trigger** | Turns the hits in a recording into MIDI notes | None |
| **Beleth Surround** | Surround panner for stereo sounds, up to 7.1.4 | None |
| **Beleth Network** | Sends audio to other computers on the local network ([how](docs/network.md)) | None when sending, your buffer when receiving |

### MIDI

| Plugin | What it does |
| --- | --- |
| **Beleth Notes** | Transpose, fit to a scale, split the keyboard, change channel |
| **Beleth Velocity** | Velocity curve and limits, random force and timing |
| **Beleth Chord** | A chord for every key, with an optional strum |
| **Beleth Arp** | Arpeggiator in time with the song |
| **Beleth Note Echo** | Repeats notes, softer or higher each time |
| **Beleth Steps** | Sixteen-step sequencer |
| **Beleth Control** | Sends controllers, programs and pitch bend, by hand or from automation |
| **Beleth Monitor** | Shows every message that passes through |

They are made to be chained. Chord followed by Notes gives chords that always fit the key; Steps before Chord gives a
rhythm. Notes always end when they should, whatever you change while a key is down.

There is a [picture of every window](docs/images). What comes next is in the [roadmap](ROADMAP.md).

## Formats

| | CLAP | VST3 | Audio Unit |
| --- | --- | --- | --- |
| macOS 11 or later | yes | yes | yes |
| Windows 10 or later | yes | yes | |
| Linux (X11) | yes | yes | |

That covers REAPER, Ableton Live, Cubase, Bitwig, FL Studio, Studio One, Logic, GarageBand and Ardour. Pro Tools needs the
AAX format, whose plugins must be signed with a commercial tool, so it is not supported.

> **Status: 0.1, early.** Developed and used on macOS. Every version for Windows and Linux is installed and tested
> automatically, but still needs people to try it in real sessions.

## Installing

Get the [latest release](https://github.com/clemlal/Beleth-sSimplePlugins/releases/latest), then rescan plugins in your DAW.

- **macOS**: open the `.pkg`. It puts the plugins in your own account and nothing else on your computer.
- **Windows**: open the `.exe`. It can be removed like any other program, in Settings, Apps.
- **Linux**: unpack the `.tar.gz` and run `./install.sh`. To remove the plugins, run `./install.sh --remove`.

The installers are not signed yet, so your system warns you. On macOS, allow it in System Settings, Privacy & Security. On
Windows, choose More info, then Run anyway.

This is where the plugins go, if you want to copy or delete them by hand. All their names start with "Beleth".

| | CLAP | VST3 | Audio Unit |
| --- | --- | --- | --- |
| macOS | `~/Library/Audio/Plug-Ins/CLAP` | `~/Library/Audio/Plug-Ins/VST3` | `~/Library/Audio/Plug-Ins/Components` |
| Windows | `C:\Program Files\Common Files\CLAP` | `C:\Program Files\Common Files\VST3` | |
| Linux | `~/.clap` | `~/.vst3` | |

## Using them

- **Drag** a slider to change it. Hold **Shift** for fine steps.
- **Double-click** or **right-click** to go back to the default.
- The **mouse wheel** works everywhere. On the EQ curve it changes the width of the selected band.
- Drag the corner of the window to make everything bigger.

- **Presets**: click the name at the top for the list, or its arrows to step through it. **Save** keeps your own.

![The preset list](docs/images/presets.png)

Every plugin comes with a few presets for common jobs, each with a line saying when to use it. The
[preset page](docs/presets.md) lists them all with their settings.

### MIDI plugins in your DAW

- **REAPER, Bitwig**: put them in front of the instrument, on the same track. Audio passes through them.
- **Logic**: use the Audio Unit in the MIDI effect slot of the instrument track. GarageBand has no such slot.
- **Ableton Live, Cubase, Studio One**: these only take VST3 plugins with MIDI output as instruments. Load the MIDI plugin
  on one track and the instrument on another, then choose the first track as the MIDI input of the second.

Two audio effects use notes as well. **Trigger** sends them: choose its track as the MIDI input of the instrument to play.
**Vocoder** can receive them: send a MIDI track to it, and play the chords the voice should sing.

### Surround

**Beleth Surround** follows the track it is on. Set the track to 5.1, 7.1 or 7.1.4 first, then add the plugin. On a stereo
track it still pans, between the two speakers you have.

### In Ableton Live

In Settings, Plug-Ins, turn on Audio Units v2 and the VST3 system folders, then click Rescan. If the VST3 versions do not
show up, choose `~/Library/Audio/Plug-Ins/VST3` as the VST3 custom folder. The MIDI plugins only appear as VST3.

Live opens plugin windows separately and never draws them in the device chain. Its own panel does show every control of
these plugins as a slider: press the triangle in the device's title bar. From there you can map them to macros in a rack.

## Building

You need CMake 3.24 or later, Ninja and a C++20 compiler. On macOS: `brew install cmake ninja`. On Debian or Ubuntu:
`sudo apt install build-essential cmake ninja-build libx11-dev`.

```sh
cmake --preset release
cmake --build --preset release
ctest --preset release
```

The plugins end up in `~/.cache/beleth-simple-plugins/release/plugins`. Builds stay out of the source folder on purpose:
iCloud and similar services add hidden data to plugin bundles, and macOS then refuses to sign them.

To make the installer for your system from a finished build, run
`packaging/package.sh ~/.cache/beleth-simple-plugins/release`. It ends up in `dist`. For a version that runs on every Mac,
configure with `cmake --preset release "-DCMAKE_OSX_ARCHITECTURES=arm64;x86_64"` first.

## Contributing

Bug reports, ideas and code are welcome. Read [CONTRIBUTING.md](CONTRIBUTING.md) first, and especially its rule about
other people's plugins. [docs/architecture.md](docs/architecture.md) explains how the code is organised and how to add a
plugin.

## Licence

The code is [MIT](LICENSE): use it for anything, including commercial work. The bundled impulse responses are CC BY 4.0, by
the authors [credited here](resources/ir/README.md). The sounds in the sampler are in the public domain, thanks to
[Versilian Studios](resources/samples/README.md). Everything else we rely on is listed in
[THIRD_PARTY.md](THIRD_PARTY.md).
