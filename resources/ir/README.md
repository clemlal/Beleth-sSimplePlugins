# Impulse responses

These recordings are **not** covered by the MIT licence of the code. Each one is licensed by its author under
[Creative Commons Attribution 4.0 International](https://creativecommons.org/licenses/by/4.0/). You may use, change and
redistribute them, also commercially, as long as you credit the author.

| File | Space | Credit | Source |
| --- | --- | --- | --- |
| `drawing-room.flac` | Commissioner's House, Drawing Room, Chatham Historic Dockyard | Sonic Palimpsest team, University of Kent, © 2022 | [Sonic Palimpsest](https://research.kent.ac.uk/sonic-palimpsest/impulse-responses/) |
| `covered-dock.flac` | No. 3 Covered Slip, ground floor, Chatham Historic Dockyard | Sonic Palimpsest team, University of Kent, © 2022 | [Sonic Palimpsest](https://research.kent.ac.uk/sonic-palimpsest/impulse-responses/) |
| `air-raid-shelter.flac` | Air Raid Shelter, centre, Chatham Historic Dockyard | Sonic Palimpsest team, University of Kent, © 2022 | [Sonic Palimpsest](https://research.kent.ac.uk/sonic-palimpsest/impulse-responses/) |
| `club-hall.flac` | Spokane Woman's Club | James Cadwallader, www.openairlib.net | [OpenAIR](https://web.archive.org/web/20231210142950/https://www.openair.hosted.york.ac.uk/?page_id=659) |
| `church.flac` | St. George's Episcopal Church | Adam Townsell, www.openairlib.net | [OpenAIR](https://web.archive.org/web/20231210143531/https://www.openair.hosted.york.ac.uk/?page_id=688) |
| `spring.flac` | AKIR Dual Springer no. 08, an emulated spring reverb | Kristoffer Ekstrand (Adventure Kid) | [AKRT](https://www.adventurekid.se/akrt/free-reverb-impulse-responses/) |

**Changes made to the originals:** silence before the sound removed, noise after the tail cut and faded, converted to
48 kHz, normalised, compressed to FLAC. See `tools/prepare_impulses.py`.

## Adding one

1. The licence must clearly allow redistribution inside software, including commercial use: CC0, CC BY or public domain.
   "Free to download" is not a licence. NC and ND licences cannot be accepted.
2. Read the licence on the author's own page, not on a site that re-hosts the file, and link to it here.
3. Run `tools/prepare_impulses.py`, add the file **at the end** of `index.txt`, and credit it in the table above.
