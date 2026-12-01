# Shadows of the Empire Recompiled 0.9.9

## What's new

- The original Xbox download includes the game executable, a texture pack scaled for Xbox hardware, and a Windows GUI for preparing the install folder.
- Updated desktop flight camera controls, including right-stick look in Hoth and Outrider flight. Menu changes improve controller navigation, editing feedback, and the level carousel.
- The Windows build includes the audio shutdown change for #37. It may also address #33. If either crash returns on 0.9.9, please open a new ticket and include the level, what you were doing, and any crash log.
- Updated Dash's HD artwork and restored his original first-person blaster. Thanks to interceptor427 for the HD texture pack.

## Choose your download

All three platforms require your own big-endian USA revision 1.2 (Rev 2) ROM.

- **Windows** — Extract `SotE-Recomp-0.9.9.zip`, place the ROM beside `Shadows of the Empire.exe`, name it `sote.us.v1.2.z64`, and launch the executable.
- **Linux x86-64 (experimental)** — Extract the Linux archive on a Linux filesystem, put the ROM beside `Play.sh` under the same filename, and run `./Play.sh`. You need Vulkan, glibc 2.43+, and GLIBCXX 3.4.32+. Prior WSL testing found blue gameplay frames and slow HD startup. Steam Deck compatibility is unverified.
- **Original Xbox** — Extract the Xbox ZIP on Windows and run `SotE-Xbox-Prep.exe`. Choose the included `default.xbe`, your ROM, and a destination. Leave the texture field blank to use the included Xbox pack. Transfer the resulting `SotE` folder to the console and launch `default.xbe`. For manual setup, copy `default.xbe`, the complete `hdtextures` folder and your ROM named `sote.us.v1.2.z64` into the same Xbox game folder.

When updating, keep your saves, settings, custom texture packs and optional PC media. Each download has a companion SHA-256 checksum.
