# Samples

All from [VSCO 2: Community Edition](https://versilian-studios.com/vsco-community/) by Versilian Studios, recorded by
Sam Gossner and Simon Dalzell, and dedicated to the public domain under
[CC0 1.0](https://creativecommons.org/publicdomain/zero/1.0/). No credit is required; we give it gladly.

| File | Sound | Original in the [VSCO 2 CE repository](https://github.com/sgossner/VSCO-2-CE) |
| --- | --- | --- |
| `piano.flac` | Upright piano, C4 | `Keys/Upright Nr1/UR1_C4_mf_RR1.wav` |
| `harp.flac` | Harp, D4 | `Strings/Harp/KSHarp_D4_mf.wav` |
| `marimba.flac` | Marimba, C5 | `Percussion/Marimba/Marimba_hit_Outrigger_C4_loud_01.wav` |
| `glock.flac` | Glockenspiel, C6 | `Percussion/Glock/glock_medium_C5.wav` |
| `cellos.flac` | Cello section with vibrato, C4 | `Strings/Cello Section/susvib/susvib_C3_v3_1.wav` |
| `horn.flac` | French horn, C4 | `Brass/F Horn/sus/MOHorn_sus_C3_v2_1.wav` |

Middle C is C4 here. The names of some originals are an octave lower, because they count from another middle C.

**Changes made to the originals:** silence before the sound removed, shortened with a fade, normalised, converted to
16 bits, compressed to FLAC. See `tools/prepare_audio.py`.

## Adding one

The same rules as for [impulse responses](../ir/README.md#adding-one): a licence that clearly allows redistribution inside
software, read on the author's own page. Sounds here should also be small, below about 500 KB, and be useful on their own
as a single note. Add the file **at the end** of `index.txt` with its exact pitch, so
that it plays in tune with everything else.
