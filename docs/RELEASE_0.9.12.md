# Shadows of the Empire Recompiled 0.9.12

All three downloads require your own big-endian USA revision 1.2 (Rev 2) ROM named `sote.us.v1.2.z64`. Keep your saves, settings, custom textures and optional PC media when updating.

## What changed

- Windows and Linux: fixed the blank strip along the bottom of the screen in some first-person spots, most noticeable with **First Person Blaster** off (#68).
- Windows and Linux: reduced the graphics work done on every frame. This helps most at high resolutions and in heavy scenes such as Battle of Hoth explosions (#69).
- Original Xbox: the two problems above do not affect this version, so the game is unchanged from 0.9.11.

## Choose your download

| Platform | Archive | Getting started |
| --- | --- | --- |
| Windows x64 | `SotE-Recomp-0.9.12.zip` | Extract the ZIP, put your ROM beside `Shadows of the Empire.exe` and run it. |
| Linux x86-64 (experimental) | `SotE-Recomp-0.9.12-linux-x86_64.tar.gz` | Extract on a Linux filesystem, place your ROM beside `Play.sh` and run `./Play.sh`. Requires Vulkan, glibc 2.43+ and GLIBCXX 3.4.32+. |
| Original Xbox | `SotE-Recomp-0.9.12-original-xbox.zip` | Extract on Windows and run `SotE-Xbox-Prep.exe`. Transfer the prepared folder to an Xbox that can run homebrew. |

Each archive has a matching SHA-256 checksum. The ROM and optional PC movies, voices and music are not included.

## Optional Xbox artwork

[Download the separate Xbox artwork pack](https://github.com/GTTeancum/SotE-Recomp/releases/download/0.9.12/SotE-Recomp-0.9.12-Xbox-Artwork.zip). It includes the full printable sleeve, matching disc label, editable layouts, previews and XBMC4Gamers artwork. The designs are unchanged from 0.9.11.

## Original Xbox

1. In the prep tool, select the included `default.xbe`, your ROM and a destination without an existing `SotE` folder. Leave desktop textures blank to use the included Xbox texture bundle.
2. To add your PC media, select the `Sdata` folder containing SAN movies, WAV voices or the `MUSIC` folder with Ogg Vorbis tracks. Select **PC** under **Options → Cutscenes** for the movies.
3. Copy the resulting `SotE` folder to your console and launch `default.xbe`. For manual installation, keep the XBE, named ROM and entire `hdtextures` folder together. Optional `Sdata` goes alongside them.

Press **LT + RT + Back + Black** together to return to the dashboard.

**Linux limitations** — Short 0.9.12 test runs of Echo Base and Battle of Hoth rendered correctly with software Vulkan under WSL. Longer runs of earlier versions showed blue gameplay frames, and HD packs start slowly from Windows-mounted drives. Graphics cards and Steam Deck have not been tested.

[Source and build instructions](https://github.com/GTTeancum/SotE-Recomp/tree/0.9.12) · [Report an issue](https://github.com/GTTeancum/SotE-Recomp/issues)
