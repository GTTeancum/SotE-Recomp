# Shadows of the Empire Recompiled 0.9.11

All three downloads require your own big-endian USA revision 1.2 (Rev 2) ROM named `sote.us.v1.2.z64`. Keep your saves, settings, custom textures and optional PC media when updating.

## What changed

- Fixed the frozen strip of snow at the bottom of the screen during Battle of Hoth enemy introductions (#58).
- Added **Invert On Foot Y** to Xbox Modern controls. Flight inversion stays independent (#59).
- Hid the crosshair in external camera mode, including when you select that view yourself or enter the Echo Base elevator (#62).
- Separated first-person and third-person blaster aiming. Switching views and aiming slightly down now keeps shots aligned with the crosshair (#63).
- Added up and down arrows beside the level preview to show that you can change levels (#64).
- Desktop Controls now warns about unsaved changes and highlights **Apply**. Select it to save, or leave again to keep changes for this session only (#65).
- Added separate **Crosshair** and **First Person Blaster** settings. Hiding the blaster restores the original firing position (#67).
- Updated the bundled V1 HD textures and corrected panel and pickup artwork. Thanks to interceptor427 for the texture pack.

## Choose your download

| Platform | Archive | Getting started |
| --- | --- | --- |
| Windows x64 | `SotE-Recomp-0.9.11.zip` | Extract the ZIP, put your ROM beside `Shadows of the Empire.exe` and run it. |
| Linux x86-64 (experimental) | `SotE-Recomp-0.9.11-linux-x86_64.tar.gz` | Extract on a Linux filesystem, place your ROM beside `Play.sh` and run `./Play.sh`. Requires Vulkan, glibc 2.43+ and GLIBCXX 3.4.32+. |
| Original Xbox | `SotE-Recomp-0.9.11-original-xbox.zip` | Extract on Windows and run `SotE-Xbox-Prep.exe`. Transfer the prepared folder to an Xbox that can run homebrew. |

Each archive has a matching SHA-256 checksum. The ROM and optional PC movies, voices and music are not included.

## Optional Xbox artwork

[Download the separate Xbox artwork pack](https://github.com/GTTeancum/SotE-Recomp/releases/download/0.9.11/SotE-Recomp-0.9.11-Xbox-Artwork.zip). It includes the full printable sleeve, matching disc label, editable layouts, previews and XBMC4Gamers artwork. The designs are unchanged from the 0.9.10 Disc Update.

## Original Xbox

1. In the prep tool, select the included `default.xbe`, your ROM and a destination without an existing `SotE` folder. Leave desktop textures blank to use the included Xbox texture bundle.
2. To add your PC media, select the `Sdata` folder containing SAN movies, WAV voices or the `MUSIC` folder with Ogg Vorbis tracks. Select **PC** under **Options → Cutscenes** for the movies.
3. Copy the resulting `SotE` folder to your console and launch `default.xbe`. For manual installation, keep the XBE, named ROM and entire `hdtextures` folder together. Optional `Sdata` goes alongside them.

Press **LT + RT + Back + Black** together to return to the dashboard.

**Linux limitations** — Earlier WSL testing with software Vulkan showed blue gameplay frames and long HD startup times on Windows-mounted drives. Steam Deck compatibility remains unverified.

[Source and build instructions](https://github.com/GTTeancum/SotE-Recomp/tree/0.9.11) · [Report an issue](https://github.com/GTTeancum/SotE-Recomp/issues)
