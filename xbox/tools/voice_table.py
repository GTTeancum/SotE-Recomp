"""Generate Xbox cue hashes from the PC tables without loading any assets."""
import re
from pathlib import Path

droid = re.findall(r'\{\s*(0x[0-9A-F]+)U, "(ILB\d+\.WAV)"', Path('src/hd_audio.cpp').read_text(encoding='utf8'))
radio = re.findall(r'\{"([^"]+)", "(\w+\.WAV)"([^}]*)\}', Path('src/pc_voices.cpp').read_text(encoding='utf8'))
if not droid or len(radio) != 15:
    raise ValueError('Review changed PC voice tables')
for key, name in droid:
    print(f'{{{key}u,"{name}",0,30,0}},')
for text, name, options in radio:
    key = 2166136261
    for byte in text.encode('ascii'):
        key = ((key ^ byte) * 16777619) & 0xffffffff
    events = '2,3' if '2, 3' in options else '28,30'
    print(f'{{{key:#x}u,"{name}",{events},{int("true" in options)}}},')
