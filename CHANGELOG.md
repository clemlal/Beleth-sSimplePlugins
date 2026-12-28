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
- Note output to the DAW, and the song position for plugins that follow it.
- A test that opens the finished Audio Units.

### Changed

- Blue accent instead of green.

### Fixed

- Synth: the triangle and saw waves partly cancelled the sine and square waves when mixed.
- Negative whole numbers were rounded the wrong way.
- macOS: configuring a second time left Audio Units that no DAW would list, until they were built again.
