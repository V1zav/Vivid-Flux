#!/usr/bin/env python3
"""Seamless ground textures for terrain.gdshader (basalt, ice, crystal, dust).

  python tools/make_terrain_textures.py            # needs numpy + pillow
Writes game/resources/textures/<name>.png. Deterministic: same script, same pixels.
"""
import os
import numpy as np
from PIL import Image

N = 512
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "game", "resources", "textures")
rng = np.random.default_rng(3716)


def fbm(slope, lo=1.0, hi=N / 2, aniso=(1.0, 1.0)):
    """Spectral noise, periodic by construction, 0..1."""
    f = np.hypot(np.fft.fftfreq(N)[:, None] * N * aniso[0], np.fft.fftfreq(N)[None, :] * N * aniso[1])
    amp = np.where((f >= lo) & (f <= hi), np.maximum(f, 1e-6) ** -slope, 0.0)
    v = np.fft.ifft2(np.fft.fft2(rng.standard_normal((N, N))) * amp).real
    lo_q, hi_q = np.quantile(v, [0.01, 0.99])
    return np.clip((v - lo_q) / (hi_q - lo_q), 0, 1)


def voronoi(count, warp=0.0):
    """Periodic cells: distance to the border between the two nearest seeds, and the cell id."""
    p = rng.random((count, 2)) * N
    y, x = np.mgrid[0:N, 0:N].astype(float)
    if warp:
        x, y = x + (fbm(1.8, 2, 40) - 0.5) * warp, y + (fbm(1.8, 2, 40) - 0.5) * warp
    d1 = np.full((N, N), 1e9); d2 = d1.copy(); cell = np.zeros((N, N), int)
    for i, (px, pz) in enumerate(p):
        dx = np.abs(x - px) % N; dy = np.abs(y - pz) % N
        d = np.hypot(np.minimum(dx, N - dx), np.minimum(dy, N - dy))
        near = d < d1
        d2 = np.where(near, d1, np.minimum(d2, d)); cell = np.where(near, i, cell); d1 = np.where(near, d, d1)
    return d2 - d1, cell


def ramp(t, dark, light):
    t = np.clip(t, 0, 1)[..., None]
    return np.array(dark) * (1 - t) + np.array(light) * t


def save(name, rgb):
    Image.fromarray((np.clip(rgb, 0, 1) * 255).astype(np.uint8)).save(os.path.join(OUT, name + ".png"))


def crack(edge, width):
    return np.clip(edge / width, 0, 1) ** 0.6


# Basalt: near-black, pitted, a few hairline cracks and an ashy bloom.
edge, _ = voronoi(26, 60)
t = 0.55 * fbm(1.3) + 0.45 * fbm(0.6, 20)
save("basalt", ramp(t, (.13, .13, .15), (.36, .35, .36)) * (0.55 + 0.45 * crack(edge, 4))[..., None])

# Ice: milky blue, deep streaks, white fracture lines.
edge, _ = voronoi(18, 90)
t = 0.6 * fbm(1.7) + 0.4 * fbm(1.4, 2, 90, (0.35, 1.4))
ice = ramp(t, (.36, .52, .63), (.80, .89, .93))
line = (1 - crack(edge, 5))[..., None]
save("ice", ice * (1 - 0.6 * line) + np.array((.93, .97, 1.0)) * 0.6 * line)

# Crystal: flat planes of one mineral, each at its own shade, with lit edges.
edge, cell = voronoi(46)
shade = rng.random(46)[cell]
t = 0.75 * shade + 0.25 * fbm(1.5)
line = (1 - crack(edge, 4))[..., None]
save("crystal", ramp(t, (.27, .27, .40), (.60, .60, .74)) * (1 - 0.5 * line) + np.array((.82, .84, .95)) * 0.5 * line)

# Dust: dry packed earth, dull ochre, crazed.
edge, cell = voronoi(90, 30)
t = 0.5 * fbm(1.4) + 0.3 * fbm(0.5, 30) + 0.2 * rng.random(90)[cell]
save("dust", ramp(t, (.33, .29, .24), (.58, .51, .43)) * (0.72 + 0.28 * crack(edge, 3.5))[..., None])
