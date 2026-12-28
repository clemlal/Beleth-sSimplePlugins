# Roadmap

The goal is one good, simple plugin for each everyday job covered by the effects that ship with REAPER, from the simplest
to the hardest. We follow the *job*, never the original's code, presets, texts or look.

## Done

| Job | Plugin |
| --- | --- |
| Gain and stereo utility | Beleth Trim |
| Gate | Beleth Gate |
| Delay | Beleth Echo |
| Compressor | Beleth Compressor |
| Limiter | Beleth Limiter |
| Equaliser | Beleth EQ |
| Algorithmic reverb | Beleth Reverb |
| Multiband compressor | Beleth Multiband |
| Simple synthesiser | Beleth Synth |
| Convolution reverb | Beleth Convolver |
| Transposing, key and channel filters for notes | Beleth Notes |
| Velocity curve and humanising | Beleth Velocity |
| Chords from one key | Beleth Chord |
| Arpeggiator | Beleth Arp |
| MIDI delay | Beleth Note Echo |
| Step sequencer | Beleth Steps |
| MIDI controllers and programs | Beleth Control |
| MIDI monitor | Beleth Monitor |

## Next, in this order

1. **Drum synth**: kick, snare and hats made from simple oscillators and noise.
2. **Sampler**: play one file across the keyboard, with an envelope.
3. **Spectral processor**: FFT equaliser, gate and noise reduction.
4. **Vocoder**
5. **Pitch shifter**
6. **Tuner and pitch correction**
7. **Surround panner**: needs more than stereo, so the framework has to grow first.
8. **Network audio**: send audio between computers on a local network.

## Improvements to what exists

- Mono and mono-to-stereo versions of the effects
- Typing exact values in the window
- Keyboard and screen reader access
- Signed and notarised macOS releases
- An optional Max for Live version, the only way to show our window inside Ableton Live's device chain

## Not planned

- **Hardware inserts**: only the DAW itself can reach the audio interface.
- **Script host**: the open source project ysfx already does this well.
- **Online jamming**: NINJAM is already open source.
