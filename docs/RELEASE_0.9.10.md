# Shadows of the Empire Recompiled 0.9.10

**Original Xbox joins Windows and experimental Linux x86-64.** All three downloads require your own big-endian USA revision 1.2 (Rev 2) ROM named `sote.us.v1.2.z64`. Keep your saves, settings, custom textures and optional PC media when updating.

## Choose your download

| Platform | Archive | Getting started |
| --- | --- | --- |
| Windows x64 | `SotE-Recomp-0.9.10.zip` | Extract the ZIP, put your ROM beside `Shadows of the Empire.exe` and run it. |
| Linux x86-64 (experimental) | `SotE-Recomp-0.9.10-linux-x86_64.tar.gz` | Extract on a Linux filesystem, place your ROM beside `Play.sh` and run `./Play.sh`. Requires Vulkan, glibc 2.43+ and GLIBCXX 3.4.32+. |
| Original Xbox | `SotE-Recomp-0.9.10-original-xbox.zip` | Extract on Windows and run `SotE-Xbox-Prep.exe`. Transfer the prepared folder to an Xbox that can run homebrew. |

Each archive has a matching SHA-256 checksum. The ROM and optional PC movies, voices and music are not included.

## Original Xbox

1. In the prep tool, select the included `default.xbe`, your ROM and a destination without an existing `SotE` folder. Leave desktop textures blank to use the included Xbox texture bundle.
2. To add your PC media, select the `Sdata` folder containing SAN movies, WAV voices or the `MUSIC` folder with Ogg Vorbis tracks. Select **PC** under **Options → Cutscenes** for the movies.
3. Copy the resulting `SotE` folder to your console and launch `default.xbe`. For manual installation, keep the XBE, named ROM and entire `hdtextures` folder together. Optional `Sdata` goes alongside them.

Press **LT + RT + Back + Black** together to return to the dashboard.

- Improved retail boot, dashboard icons, startup skipping and the transition from save selection to level selection.
- Reduced sound effect delay and fixed HD music falling back to the original track at a loop boundary. Echo Base completed four HD loops in a five-minute retail Xbox test.
- Fixed the Echo Base intro timing and elevator transition, stray Options lines, widescreen damage flashes and the mirrored gunner cockpit in Asteroid Field.
- Added independent flight Y inversion. Frame times still vary during gameplay.

## Desktop and shared fixes

- Restored the desktop frame pacing used in 0.9.8. The forced 60 FPS interpolation in 0.9.9 could cause missing geometry.
- Added a separate flight mouse pitch setting for the Hoth snowspeeder and Outrider.
- Added automatic Switch Online N64 controller detection and corrected C-button mapping on desktop. Physical Bluetooth verification is pending for [#53](https://github.com/GTTeancum/SotE-Recomp/issues/53).
- Dash's first-person blaster now stays visible across all six on-foot selections. Shots start at the visible muzzle. The desktop renderer also fixes missing faces on Dash's model and improves crosshair visibility.
- Improved V1 HD texture matching and updated Dash's lives portrait. Thanks to interceptor427 for the HD texture pack.

**Linux limitations** — Earlier WSL testing with software Vulkan showed blue gameplay frames and long HD startup times on Windows-mounted drives. Steam Deck compatibility remains unverified.

[Source and build instructions](https://github.com/GTTeancum/SotE-Recomp/tree/0.9.10) · [Report an issue](https://github.com/GTTeancum/SotE-Recomp/issues)
