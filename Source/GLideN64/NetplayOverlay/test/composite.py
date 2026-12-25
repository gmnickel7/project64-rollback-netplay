#!/usr/bin/env python3
# Paints the rectangle lists written by overlay_dump over captures of the game, the way the plugin does:
# linear texture filtering, the text shader's pow(texel, 1/1.8) * colour, and blending ONE /
# ONE_MINUS_SRC_ALPHA with a colour that is already multiplied by its alpha. Needs Pillow and numpy.
#
#   python3 composite.py <folder with overlay_dump output> <folder with captures> <output folder>
#
# <folder with captures> is the design folder that holds captures/ and captures-gliden64/. A sample
# without a matching capture is painted over a plain checkerboard.

import math
import os
import sys

import numpy as np
from PIL import Image

# Which capture goes under which sample (first match on the start of the name wins)
BACKGROUNDS = [
    ("line-points", "captures/delibirds-delivery-result.png"),
    ("line-16", "captures/delibirds-delivery-result.png"),
    ("size-1440x1080-line", "captures/delibirds-delivery-result.png"),
    ("line-", "captures-gliden64/sushi-go-round-result.png"),
    ("block-points", "captures/eager-eevee-result.png"),
    ("block-16-char-names-points", "captures/eager-eevee-result.png"),
    ("size-2880", "captures/eager-eevee-result.png"),
    ("block-short", "captures/gutsy-golbat-result.png"),
    ("block-16-char-names", "captures/barrier-ball-result.png"),
    ("", "captures-gliden64/furrets-frolic-result.png"),
]


def background(name, captures, size):
    for prefix, path in BACKGROUNDS:
        if name.startswith(prefix):
            full = os.path.join(captures, path)
            if os.path.exists(full):
                return Image.open(full).convert("RGB").resize(size, Image.BICUBIC)
            break
    tile = np.indices((size[1], size[0])).sum(axis=0) // 16 % 2
    grey = (90 + 60 * tile).astype(np.uint8)
    return Image.fromarray(np.stack([grey] * 3, axis=-1), "RGB")


def read_list(path):
    batches = []
    picture = None
    with open(path) as f:
        for line in f:
            part = line.split()
            if part[0] == "picture":
                picture = (int(part[1]), int(part[2]))
            elif part[0] == "level":
                level = int(part[1])
            elif part[0] == "bounds":
                bounds = [float(v) for v in part[1:5]]
            elif part[0] == "batch":
                batches.append(([float(v) for v in part[1:5]], []))
            else:
                batches[-1][1].append([float(v) for v in part])
    return picture, level, bounds, batches


def sample(texture, u, v):
    """GL_LINEAR with CLAMP_TO_EDGE; u and v in texels."""
    h, w = texture.shape
    x = np.clip(u - 0.5, 0, w - 1)
    y = np.clip(v - 0.5, 0, h - 1)
    x0 = np.floor(x).astype(int)
    y0 = np.floor(y).astype(int)
    x1 = np.minimum(x0 + 1, w - 1)
    y1 = np.minimum(y0 + 1, h - 1)
    fx = (x - x0)[None, :]
    fy = (y - y0)[:, None]
    top = texture[np.ix_(y0, x0)] * (1 - fx) + texture[np.ix_(y0, x1)] * fx
    bottom = texture[np.ix_(y1, x0)] * (1 - fx) + texture[np.ix_(y1, x1)] * fx
    return top * (1 - fy) + bottom * fy


def paint(canvas, texture, batches):
    height, width, _ = canvas.shape
    for (red, green, blue, alpha), quads in batches:
        colour = np.array([red, green, blue]) * alpha * 255.0
        for x0, y0, x1, y1, u0, v0, u1, v1 in quads:
            # pixels whose centre is inside the rectangle
            px0 = max(int(math.ceil(x0 - 0.5)), 0)
            px1 = min(int(math.ceil(x1 - 0.5)), width)
            py0 = max(int(math.ceil(y0 - 0.5)), 0)
            py1 = min(int(math.ceil(y1 - 0.5)), height)
            if px1 <= px0 or py1 <= py0:
                continue
            u = u0 + (np.arange(px0, px1) + 0.5 - x0) / (x1 - x0) * (u1 - u0)
            v = v0 + (np.arange(py0, py1) + 0.5 - y0) / (y1 - y0) * (v1 - v0)
            cover = np.power(sample(texture, u, v) / 255.0, 1.0 / 1.8)[:, :, None]
            area = canvas[py0:py1, px0:px1]
            area[:] = cover * colour + area * (1.0 - cover * alpha)


def main():
    if len(sys.argv) != 4:
        print(__doc__ or "usage: composite.py <dump folder> <captures folder> <output folder>")
        return 2
    dump, captures, out = sys.argv[1:4]
    os.makedirs(out, exist_ok=True)
    textures = {}
    names = sorted(n[:-4] for n in os.listdir(dump) if n.endswith(".txt"))
    small = []
    for name in names:
        picture, level, bounds, batches = read_list(os.path.join(dump, name + ".txt"))
        if level not in textures:
            textures[level] = np.asarray(Image.open(os.path.join(dump, "sheet_%d.pgm" % level)), dtype=np.float64)
        canvas = np.asarray(background(name, captures, picture), dtype=np.float64).copy()
        paint(canvas, textures[level], batches)
        image = Image.fromarray(np.clip(canvas + 0.5, 0, 255).astype(np.uint8), "RGB")
        if picture[0] > 1500:
            # too big to keep whole: keep the part with the text
            sx, sy = picture[0] / 640.0, picture[1] / 480.0
            box = (int(max(bounds[0] - 30, 0) * sx), int(max(bounds[1] - 20, 0) * sy),
                   int(min(bounds[2] + 30, 640) * sx), int(min(bounds[3] + 20, 480) * sy))
            image = image.crop(box)
            name += "-crop"
        image.save(os.path.join(out, name + ".png"))
        print("wrote", name + ".png", image.size)
        if picture == (640, 480):
            small.append((name, image))
    # all 640x480 samples side by side for a quick look
    if small:
        columns = 4
        rows = (len(small) + columns - 1) // columns
        sheet = Image.new("RGB", (columns * 640, rows * 480), (0, 0, 0))
        for i, (name, image) in enumerate(small):
            sheet.paste(image, (i % columns * 640, i // columns * 480))
        sheet.save(os.path.join(out, "all-640x480.png"))
        print("wrote all-640x480.png", sheet.size)
    return 0


if __name__ == "__main__":
    sys.exit(main())
