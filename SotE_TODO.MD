# SotE TODO

Updated December 16, 2026.

## Pending playtests

- [ ] **Xbox vertical look** — Test Modern controls with a physical controller and Invert Y both off and on. Scripted checks passed in Echo Base.
- [ ] **Windows Bluetooth** — Verify [#53](https://github.com/GTTeancum/SotE-Recomp/issues/53) on a physical Switch Online N64 controller. Check C-down crouches in Echo Base, all four C directions work across levels, and R and Z work together.

## Xbox follow-up

- [ ] **Frame time** — Profile gameplay in Echo Base and address slow frames. Compare frame times in the same scene before and after changes.
- [ ] **Native audio** — Investigate the intermittent native audio supply gaps logged during the five-minute music test. Listen through the analog output from the title through save selection, level selection and gameplay to check for audible interruptions.

## Working boundaries

- Preserve the dirty main-repository and nested-submodule changes during work;
  they include runtime, rendering, audio, and ROM-compatibility changes.
- Use source, files, logs, non-interactive commands, and the game's own capture
  facilities for diagnosis. Do not automate the user's desktop or send host
  keyboard/controller/mouse input. Any simulated gameplay input must remain
  inside the targeted game process.
