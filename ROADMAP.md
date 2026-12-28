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

## Next, in this order

1. **Drum synth**: kick, snare and hats made from simple oscillators and noise.
2. **MIDI control**: send controllers, programs and transposition to a track.
3. **Sampler**: play one file across the keyboard, with an envelope.
4. **Spectral processor**: FFT equaliser, gate and noise reduction.
5. **Vocoder**
6. **Pitch shifter**
7. **Tuner and pitch correction**
8. **Surround panner**: needs more than stereo, so the framework has to grow first.
9. **Network audio**: send audio between computers on a local network.

## Improvements to what exists

- Mono and mono-to-stereo versions of the effects
- Typing exact values in the window
- Presets
- Keyboard and screen reader access
- Signed and notarised macOS releases

## Not planned

- **Hardware inserts**: only the DAW itself can reach the audio interface.
- **Script host**: the open source project ysfx already does this well.
- **Online jamming**: NINJAM is already open source.
