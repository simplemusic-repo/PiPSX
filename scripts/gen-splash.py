#!/usr/bin/env python3
"""The start picture: art/splash.svg and kernel/splash.bin (256 colours RGBx, then
960 x 720 bytes). Needs cairosvg and pillow; the results are in the repository."""
import io, os
import cairosvg
from PIL import Image
root = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')
W, H = 960, 720
# a gem of triangles, as the console draws everything: each with one flat colour
P = {'t': (480, 176), 'a': (404, 226), 'b': (480, 246), 'c': (556, 226), 'l': (386, 312), 'm': (452, 330), 'n': (512, 326), 'r': (574, 312), 'u': (480, 408)}
F = [('t', 'a', 'b', '#8fd6b8'), ('t', 'b', 'c', '#5fbf98'), ('a', 'l', 'm', '#7fa0e6'), ('a', 'm', 'b', '#a3bbef'), ('b', 'm', 'n', '#c9cbd6'),
     ('b', 'n', 'c', '#e79ed0'), ('c', 'n', 'r', '#c67bb0'), ('l', 'u', 'm', '#4f6cb0'), ('m', 'u', 'n', '#e2606a'), ('n', 'u', 'r', '#a8434d')]
poly = ''.join(f'<path d="M{P[a][0]} {P[a][1]}L{P[b][0]} {P[b][1]}L{P[c][0]} {P[c][1]}z" fill="{f}" stroke="{f}" stroke-width=".7"/>' for a, b, c, f in F)
svg = f'''<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {W} {H}">
<defs><radialGradient id="g" cx=".5" cy=".42" r=".6"><stop offset="0" stop-color="#262a40"/><stop offset="1" stop-color="#000"/></radialGradient></defs>
<rect width="{W}" height="{H}" fill="url(#g)"/>{poly}
<text x="480" y="456" text-anchor="middle" font-family="Inter" font-weight="700" font-size="42" letter-spacing="3" fill="#d6d8e2" dy="-4">PiPSX</text>
</svg>'''
open(os.path.join(root, 'art/splash.svg'), 'w').write(svg)
im = Image.open(io.BytesIO(cairosvg.svg2png(svg.encode(), output_width=W, output_height=H))).convert('RGB')
q = im.quantize(256, dither=Image.Dither.FLOYDSTEINBERG)
pal = (q.getpalette() + [0] * 768)[:768]
with open(os.path.join(root, 'kernel/splash.bin'), 'wb') as f:
    for i in range(256): f.write(bytes((pal[i * 3 + 2], pal[i * 3 + 1], pal[i * 3], 0)))
    f.write(q.tobytes())
im.save('/tmp/splash.png')
