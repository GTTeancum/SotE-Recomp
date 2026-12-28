# Shadows of the Empire Recompiled 0.9.11 for Linux x86-64

Extract the archive on a Linux filesystem. Place your own big-endian USA Rev 2 ROM beside Play.sh, name it sote.us.v1.2.z64, and run `./Play.sh`. Keep your saves, settings and optional PC media when updating.

This experimental build uses Vulkan. It requires glibc 2.43+, GLIBCXX 3.4.32+, and a working Vulkan driver. Install DejaVu Sans or Liberation Sans for the Modern font. The archive includes the desktop texture packs. The accompanying guides cover controls, HD textures and optional music, voices and movies.

Earlier testing with software Vulkan under WSL showed solid blue frames in later gameplay and long HD pack startup times on Windows-mounted drives. Steam Deck compatibility remains unverified. See BUILD_INFO.json for the executable and library details.

## What changed

- Fixed the frozen strip of snow at the bottom of the screen during Battle of Hoth enemy introductions (#58).
- Hid the crosshair in external camera mode, including when you select that view yourself or enter the Echo Base elevator (#62).
- Separated first-person and third-person blaster aiming. Switching views and aiming slightly down now keeps shots aligned with the crosshair (#63).
- Added up and down arrows beside the level preview to show that you can change levels (#64).
- Desktop Controls now warns about unsaved changes and highlights **Apply**. Select it to save, or leave again to keep changes for this session only (#65).
- Added separate **Crosshair** and **First Person Blaster** settings. Hiding the blaster restores the original firing position (#67).
- Updated the bundled V1 HD textures and corrected panel and pickup artwork. Thanks to interceptor427 for the texture pack.
