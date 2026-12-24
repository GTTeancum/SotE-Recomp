# Branch policy

- Work directly on `main`.
- Do not create or use another project branch unless the user explicitly approves it.
- Preserve local dependency patches and user-owned assets when switching or updating Git state.

# Disk usage

- Play original SAN files directly. Do not generate decoded video or audio disk caches.
- Keep temporary work inside this repository and retain only evidence needed for current work.
- Make cleanup part of every build, playtest, and release. Record the starting
  checkout size and free disk space. Keep each run's output in an identifiable
  ignored folder. After verification and process exit, remove that run's
  disposable runtimes, captures, dumps, caches, test images and staging copies.
  Retain scripts, concise results and evidence needed for unresolved issues.
- Before removing a local release archive, confirm its name, byte count and
  SHA-256 match the published GitHub asset. Keep the checksums. Use fresh
  staging directories when protected files remain from a previous release.
- Limit cleanup to known generated files inside this repository. Skip links
  and junctions when walking directories. Preserve tracked changes, submodules,
  tools, user assets, saves, settings, backups and the frozen Dash files below.
  Verify duplicate game files against the retained originals before removal.
- Check Git status and disk usage again after cleanup. Report significant
  remaining space users and distinguish logical file sizes from space freed
  on disk, especially for hard-linked media.


# Release textures

- Use `SotE_Recompiled/textures` as the current desktop release source.
  Check the V1 pack with `tools/verify_texture_fixes.py`. The reviewed
  manifest in `config/hd_texture_fixes.json` preserves the illuminated
  6DA426BC panel. Keep it when applying later pack updates.
- For Xbox releases run `xbox/tools/build.ps1 -WithTexturePack` and package
  the resulting `build/xbox/disc/hdtextures` alongside the XBE. Do not reuse
  bundles from prior release or test directories.

# Approved Dash textures are frozen

- User instruction, 2026-11-14: preserve all approved Dash textures against future patches.
- All files under `textures/SotE_V1_HD/dash/`, including jetpack textures, are read-only in the working and release stages. Linux packages use mode 0444 for these files.
- Do not clear their read-only attributes, replace/delete them, or redirect their texture bindings as part of a future patch. Explicit user authorization to revise Dash is required.
- Preserve the corrected overlay in `.local/dash-face-rebuild/` as well. Historical release archives are not refreshed by setting staged file attributes.
