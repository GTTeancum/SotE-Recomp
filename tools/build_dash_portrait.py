"""Re-upscale Dash's HUD lives portrait (both tiles) from the stock images (issue #40).

The game draws the portrait as two 64x32 tiles: the face (rt64 bb7c793248acb471)
and a strip below it (rt64 6da7d4ba9b4324ba) of which only rows 0-5 are shown.
Both are stacked into one image so the upscale is continuous across the seam,
upscaled with the same RealisticRescaler settings as the AI fill-in pack, and
split back into two 256x128 replacements.
"""
from pathlib import Path

import numpy as np
from PIL import Image
import torch
from spandrel import ModelLoader

ROOT = Path(__file__).resolve().parents[1]
MODEL = ROOT/'.tools/upscale-models/RealisticRescaler.pth'
STOCK = ROOT/'build/diagnostics/issue40'
HUD = ROOT/'SotE_Recompiled/textures/SotE_V1_HD/hud'
VISIBLE_BOTTOM_ROWS = 6
SCALE = 4

top = np.asarray(Image.open(STOCK/'stock_bb7c793248acb471.png').convert('RGBA'))
bottom = np.asarray(Image.open(STOCK/'stock_6da7d4ba9b4324ba.png').convert('RGBA')).copy()
# Rows past the visible strip are never shown; repeat the last shown row so
# they cannot bleed into it during filtering.
bottom[VISIBLE_BOTTOM_ROWS:] = bottom[VISIBLE_BOTTOM_ROWS-1]
src = Image.fromarray(np.concatenate([top, bottom], axis=0), 'RGBA')
size = (src.width*SCALE, src.height*SCALE)

model = ModelLoader().load_from_file(str(MODEL)).model.eval()
base = src.convert('RGB').resize(size, Image.Resampling.BICUBIC)
pad = 8
padded = np.pad(np.asarray(src.convert('RGB')), ((pad, pad), (pad, pad), (0, 0)), mode='reflect')
tensor = torch.from_numpy(padded.copy()).permute(2, 0, 1).unsqueeze(0).float().div_(255)
with torch.inference_mode():
    ai = model(tensor).squeeze(0).clamp(0, 1)[:, pad*SCALE:-pad*SCALE, pad*SCALE:-pad*SCALE]
ai = ai.permute(1, 2, 0).mul(255).numpy()
yy, xx = np.indices((size[1], size[0]))
edge = np.minimum.reduce([xx, yy, size[0]-1-xx, size[1]-1-yy])
weight = (0.7*np.minimum(edge/8.0, 1.0))[..., None]
final = Image.fromarray(np.rint(np.asarray(base)*(1-weight)+ai*weight).clip(0, 255).astype('uint8')).convert('RGBA')
final.putalpha(src.getchannel('A').resize(size, Image.Resampling.BILINEAR))

half = 32*SCALE
final.crop((0, 0, size[0], half)).save(HUD/'sote_hud_Dash_portrait_top.png')
final.crop((0, half, size[0], size[1])).save(HUD/'sote_hud_Dash_portrait_bottom.png')
final.save(STOCK/'portrait_combined_upscaled.png')
print('done', size)
