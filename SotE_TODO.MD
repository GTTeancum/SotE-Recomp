# SotE TODO

Updated December 27, 2026.

## Xbox follow-up

- [ ] **Native audio** — Investigate the intermittent native audio supply gaps logged during the five-minute music test. Listen through the analog output from the title through save selection, level selection and gameplay to check for audible interruptions.

## Working boundaries

- Preserve the dirty main-repository and nested-submodule changes during work;
  they include runtime, rendering, audio, and ROM-compatibility changes.
- Use source, files, logs, non-interactive commands, and the game's own capture
  facilities for diagnosis. Do not automate the user's desktop or send host
  keyboard/controller/mouse input. Any simulated gameplay input must remain
  inside the targeted game process.
