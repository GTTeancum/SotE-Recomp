# TODO

## Local playtest and prototype

Maintainer completed a full playthrough with no noticeable issues.

- [ ] Use Dash's existing first-person blaster model for every on-foot weapon selection, matching what he carries in third person. Check that switching weapons keeps the model visible and fires the selected shot.

- [ ] Review the first-person pose of Dash’s original forearm, hand, and blaster in Escape from Echo Base, including walking bob and firing recoil.

- [ ] In first person, the bolt appears to the left of the visible muzzle. Investigate a view-specific alignment correction and verify the third-person shot trajectory stays intact.

## XBOX

- [ ] Verify continuous audio on retail Xbox through the title, save selection, level selection, and gameplay before asking the maintainer to playtest.

- [x] All ten HD level-select previews use the V1 artwork. Verified all 120 tile draws on the retail Xbox at 720p.
- [ ] Verify the retail Xbox's analog audio by listening. On December 4 the buffered build logged zero PCM supply gaps during a 17.8-second save-picker window and a 15.1-second Echo Base window. The old build logged 20 and two gaps in comparable windows. Both reported zero DMA halts in those windows.
- [x] Confirm A skips the Xbox startup sequence to the title. A held across the transition leaves the title awaiting a fresh confirmation.
- [x] Shorten the retail save-to-level transition. The estimated time from A to level-picker mode fell from 3.4 seconds to 1.0 second. The save-picker framebuffer matched the baseline pixel for pixel, and the level preview rendered correctly.
- [x] Verified crisp stock N64 text at 720p. The captured Cheats label, value, help, navigation, and return text match the original glyph pixels at 1x or 2x.

- [ ] Confirm Modern vertical look with a physical controller. The retail Xbox passed scripted up/down inputs in Echo Base with Invert Y off and on.
- [x] Verified B resumes gameplay from all three root pause rows on the retail Xbox. B inside Options returns to the root with Options highlighted.

## Open GitHub issues

Checked November 29, 2026.

- [#30](https://github.com/GTTeancum/SotE-Recomp/issues/30) Modern right-stick free look is implemented for the Hoth snowspeeder and piloted Outrider. See the [flight camera notes](docs/ISSUE_30_FLIGHT_CAMERA.md).
- [#33](https://github.com/GTTeancum/SotE-Recomp/issues/33) Windows 0.9.8 faulted while restoring the return address from the guest audio thread's stack. It is the same slot and call chain as #37. The reporter's last action is unknown. See the [release binary analysis](docs/ISSUES_33_37_AUDIO_SHUTDOWN.md).
- [#37](https://github.com/GTTeancum/SotE-Recomp/issues/37) Closing Windows 0.9.8 could release guest memory while the audio thread was still using it. The current runtime joins all guest threads before releasing that memory. See the [release binary analysis](docs/ISSUES_33_37_AUDIO_SHUTDOWN.md).

## Working boundaries

- Preserve the dirty main-repository and nested-submodule changes during work;
  they include runtime, rendering, audio, and ROM-compatibility changes.
- Use source, files, logs, non-interactive commands, and the game's own capture
  facilities for diagnosis. Do not automate the user's desktop or send host
  keyboard/controller/mouse input. Any simulated gameplay input must remain
  inside the targeted game process.
