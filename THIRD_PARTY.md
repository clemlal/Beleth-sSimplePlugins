# Third-party material

Our own code is under the [MIT licence](LICENSE). Release packages also contain:

| What | Used for | Licence |
| --- | --- | --- |
| [CLAP](https://github.com/free-audio/clap) | Plugin format | MIT |
| [clap-wrapper](https://github.com/free-audio/clap-wrapper) | VST3 and Audio Unit versions | MIT |
| [VST 3 SDK](https://github.com/steinbergmedia/vst3sdk) 3.8 | VST3 format | MIT |
| [AudioUnitSDK](https://github.com/apple/AudioUnitSDK) | Audio Unit format | Apache 2.0 |
| [dr_wav, dr_flac](https://github.com/mackron/dr_libs) | Reading audio files | Public domain or MIT-0 |
| [stb_truetype](https://github.com/nothings/stb) | Drawing text | Public domain or MIT |
| [Inter](https://github.com/rsms/inter) 4.1, reduced to the characters we use | Interface font | [SIL OFL 1.1](third_party/inter/LICENSE.txt) |
| Impulse responses | Beleth Convolver | CC BY 4.0, see [credits](resources/ir/README.md) |
| Six notes from VSCO 2: Community Edition | Beleth Sampler | CC0 1.0, see [credits](resources/samples/README.md) |

Only used while building or testing: CPM.cmake (MIT) and stb_image_write (public domain or MIT).

VST is a registered trademark of Steinberg Media Technologies GmbH. Audio Units is a trademark of Apple Inc. REAPER is a
trademark of Cockos Incorporated. This project is not affiliated with, or endorsed by, any of them.
