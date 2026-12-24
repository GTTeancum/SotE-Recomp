"""Check the reviewed V1 replacements before packaging the bundled artwork."""
import hashlib
import json
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[1]


def verify(pack):
    plan = json.loads((ROOT / 'config/hd_texture_fixes.json').read_bytes())
    bindings = json.loads((pack / 'rt64.json').read_bytes())['textures']
    paths = {row['path'] + '.png' for row in bindings}
    for entry in plan['entries']:
        target = entry['target']
        expected = entry['installed_sha256'] if entry['action'] == 'omit' else entry['sha256']
        if target not in paths:
            raise ValueError(f'Missing V1 binding for {target}')
        if hashlib.sha256((pack / target).read_bytes()).hexdigest() != expected:
            raise ValueError(f'Unexpected V1 artwork for {target}. Check config/hd_texture_fixes.json.')
    print(f"Verified {len(plan['entries'])} V1 control panel and pickup textures.")


if __name__ == '__main__':
    verify(Path(sys.argv[1]))
