"""Bind V1 HD pack art by its Rice name so the game can find it at runtime.

The V1 pack names each image by the Rice checksum of the texels and palette the
game uploads (e.g. sote_D96BF176_2_0_514C9283_ciByRGBA.png). Some images were
bound to RT64 hashes predicted from ROM palettes, but the game relights
palettes in RDRAM, so those hashes never occur (issues #43, #47, #48, #49).
src/texture_rice.hpp computes the Rice name at upload time and looks it up in
<pack>/sote_rice.json; this script writes that manifest and binds each name's
alias hash to its image in <pack>/rt64.json.

* Every Rice-named image gets its exact name (texels and palette).
* A palette image also gets its texels-only name when no other image shares
  those texels with different art, so a relit palette still finds it.
* Approved Dash art (dash/) is left out: its bindings are frozen.
* Existing bindings are never changed. Re-running replaces only the entries a
  previous run added.

Usage: python tools/build_rice_bindings.py <pack directory>
"""
import hashlib
import json
import re
import sys
from collections import defaultdict
from pathlib import Path

NAME = re.compile(r'([0-9a-f]{8})[_#]([0-4])[_#]([0-3])(?:[_#]([0-9a-f]{8}|all))?(?=[_#.]|$)', re.I)
FROZEN = ('dash/',)


def alias(key: str) -> int:
    value = 14695981039346656037
    for c in b'SOTE-rice-v1' + key.encode():
        value = ((value ^ c) * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return value or 1


def rice_key(stem: str):
    match = NAME.search(stem)
    if not match:
        return None
    texels = f'{match[1].lower()}#{int(match[2])}#{int(match[3])}'
    palette = match[4].lower() if match[4] and match[4].lower() != 'all' else None
    return texels, palette


def main(pack: Path) -> int:
    database_path = pack / 'rt64.json'
    manifest_path = pack / 'sote_rice.json'
    database = json.loads(database_path.read_text(encoding='utf-8'))
    previous = set()
    if manifest_path.exists():
        previous = {item['hash'] for item in json.loads(manifest_path.read_text(encoding='utf-8'))['keys']}
    textures = [t for t in database['textures'] if t['hashes'].get('rt64') not in previous]
    bound_paths = {t['path'] for t in textures}
    hash_owner = {t['hashes']['rt64']: t['path'] for t in textures if 'rt64' in t['hashes']}

    exact = defaultdict(list)
    texel_art = defaultdict(set)
    for image in sorted(pack.rglob('*.png')):
        rel = image.relative_to(pack).with_suffix('').as_posix()
        if rel.lower().startswith(FROZEN):
            continue
        key = rice_key(image.stem)
        if not key:
            continue
        texels, palette = key
        digest = hashlib.sha256(image.read_bytes()).hexdigest()
        exact[texels + ('#' + palette if palette else '')].append((rel, digest))
        if palette:
            texel_art[texels].add(digest)
    # A texels-only name must not shadow a non-palette image's exact name.
    for texels in list(texel_art):
        if texels in exact:
            texel_art[texels].add('exact-name-exists')

    chosen = {}
    for key, files in exact.items():
        # Prefer an image the pack already binds, so a name and a hash agree.
        files.sort(key=lambda f: (f[0] not in bound_paths, f[0]))
        chosen[key] = files[0][0]
    for key, files in list(exact.items()):
        texels = key.rsplit('#', 1)[0] if key.count('#') == 3 else None
        if texels and len(texel_art[texels]) == 1:
            chosen.setdefault(texels, chosen[key])

    entries, skipped = [], 0
    for key, path in sorted(chosen.items()):
        value = f'{alias(key):016x}'
        owner = hash_owner.get(value)
        if owner is not None and owner != path:
            skipped += 1
            continue
        entries.append({'rice': key, 'hash': value, 'path': path})

    database['textures'] = textures + [{'hashes': {'rt64': e['hash']}, 'path': e['path']}
                                       for e in entries if e['hash'] not in hash_owner]
    database_path.write_text(json.dumps(database, indent=2) + '\n', encoding='utf-8', newline='\n')
    manifest = {'version': 1, 'keys': [{'rice': e['rice'], 'hash': e['hash']} for e in entries]}
    manifest_path.write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8', newline='\n')
    exact_count = sum(1 for e in entries if e['rice'].count('#') == 3 or e['rice'] in exact)
    print(f'Rice names: {len(entries)} ({exact_count} exact, {len(entries) - exact_count} texels-only); '
          f'{skipped} skipped for hash collisions. Existing bindings preserved.')
    return 0


if __name__ == '__main__':
    if len(sys.argv) != 2:
        print(__doc__)
        sys.exit(2)
    sys.exit(main(Path(sys.argv[1]).resolve()))
