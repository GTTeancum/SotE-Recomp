# Shadows of the Empire Recompiled 0.9.12 for Linux x86-64

Extract the archive on a Linux filesystem. Place your own big-endian USA Rev 2 ROM beside Play.sh, name it sote.us.v1.2.z64, and run `./Play.sh`. Keep your saves, settings and optional PC media when updating.

This experimental build uses Vulkan. It requires glibc 2.43+, GLIBCXX 3.4.32+, and a working Vulkan driver. Install DejaVu Sans or Liberation Sans for the Modern font. The archive includes the desktop texture packs. The accompanying guides cover controls, HD textures and optional music, voices and movies.

Short 0.9.12 test runs of Echo Base and Battle of Hoth rendered correctly with software Vulkan under WSL. Longer runs of earlier versions showed solid blue frames, and HD packs start slowly from Windows-mounted drives. Graphics cards and Steam Deck have not been tested. See BUILD_INFO.json for the executable and library details.

## What changed

- Fixed the blank strip along the bottom of the screen in some first-person spots, most noticeable with **First Person Blaster** off (#68).
- Reduced the graphics work done on every frame. This helps most at high resolutions and in heavy scenes such as Battle of Hoth explosions (#69).
