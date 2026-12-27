#!/usr/bin/env python3
"""Generate the synthetic test images (deterministic)."""
import sys
from pathlib import Path

import numpy as np
from PIL import Image

here = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).parent
here.mkdir(parents=True, exist_ok=True)
rng = np.random.default_rng(0)


def save(name, arr):
    Image.fromarray(np.asarray(arr).astype(np.uint8)).save(here / name)


H, W = 256, 320
y, x = np.mgrid[0:H, 0:W]
img = np.stack([128+100*np.sin(x/40.0)*np.cos(y/55.0),
                128+100*np.cos(x/70.0+y/90.0),
                128+100*np.sin((x+y)/60.0)], -1)
for cx, cy, r, col in [(160,120,50,(240,60,60)), (80,180,30,(40,220,90))]:
    img[(x-cx)**2+(y-cy)**2 < r*r] = col
img += rng.normal(0, 4, img.shape)
save('photo_like.png', np.clip(img, 0, 255))
save('noise.png', rng.integers(0, 256, (128,160,3)))
save('flat.png', np.full((100,100,3), 77))
save('gradient.png', np.stack([x*255//(W-1), y*255//(H-1), (x+y)*255//(W+H-2)], -1))
save('tiny_1x1.png', np.array([[[10,200,30]]]))
save('odd_37x53.png', rng.integers(0, 256, (53,37,3)))
save('extremes.png', np.where(rng.random((64,64,3)) < 0.5, 0, 255))
save("gray.png", rng.integers(0, 256, (60, 80)))
save("rgba.png", rng.integers(0, 256, (60, 80, 4)))
big = np.clip(np.stack([128+100*np.sin(x/40.0)]*3, -1), 0, 255)
save('big_768x960.png', np.kron(big, np.ones((3,3,1))))
print("generated synthetic test images")
