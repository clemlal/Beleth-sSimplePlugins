# Changelog

This project follows [Semantic Versioning](https://semver.org). Until 1.0, parameters may still change between versions.

## [Unreleased]

### Added

- First ten plugins: Trim, Gate, Echo, Compressor, Limiter, EQ, Reverb, Multiband, Convolver and Synth.
- CLAP and VST3 on macOS, Windows and Linux, Audio Unit on macOS.
- Six impulse responses with the convolver, all CC BY 4.0.
- Factory presets for every plugin, also listed in the preset browser of the DAW, and saving your own.
- Long lists open as a menu.
- Eight MIDI plugins: Notes, Velocity, Chord, Arp, Note Echo, Steps, Control and Monitor.
- Eleven audio plugins: Chorus, Phaser, Tremolo, Saturator, Transient, Tone, Meter, Pitch, Spectral, Tune and Vocoder.
- Sampler, with six public domain sounds from VSCO 2: Community Edition, and Drums.
- Trigger, which turns hits into MIDI notes.
- Surround, up to 7.1.4. The plugin follows the speaker layout of its track.
- Network, which sends audio between computers on a local network.
- An installer for macOS.
- Note output to the DAW, and the song position for plugins that follow it.
- A test that opens the finished Audio Units.

### Changed

- Blue accent instead of green.

### Fixed

- Synth: the triangle and saw waves partly cancelled the sine and square waves when mixed.
- Negative whole numbers were rounded the wrong way.
- macOS: configuring a second time left Audio Units that no DAW would list, until they were built again.
- Convolver: opening your own file did not switch to it.
- Effects told the DAW too short an ending, so a reverb or echo could be cut off when rendering.
