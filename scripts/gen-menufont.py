#!/usr/bin/env python3
"""core/menufont.c: the letters of the menu as grey values, three sizes of Inter
(SIL Open Font License, github.com/rsms/inter), Latin-1, and the symbols of the
buttons drawn here. The result is in the repository, a build does not need this."""
import os
from PIL import Image, ImageDraw, ImageFont
root = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')
D = '/usr/share/fonts/opentype/inter/'
SIZES = [(D + 'Inter-Medium.otf', 19), (D + 'Inter-SemiBold.otf', 25), (D + 'Inter-Bold.otf', 40)]
CODES = [c for c in range(32, 256) if not 127 <= c < 160]
SYMBOLS = ['cross', 'circle', 'square', 'triangle', 'left', 'right', 'up', 'down', 'check']      # codes 1 to 9

def symbol(name, h):
    k = 8; n = h * k; im = Image.new('L', (n, n)); d = ImageDraw.Draw(im); w = round(n * .115); a, b = n * .17, n * .83; m = n / 2
    r = w / 2
    def line(*p):
        d.line(p, fill=255, width=w, joint='curve')
        for x, y in (p[0], p[-1]): d.ellipse((x - r, y - r, x + r, y + r), fill=255)
    if name == 'cross': line((a, a), (b, b)); line((a, b), (b, a))
    elif name == 'circle': d.ellipse((a - r, a - r, b + r, b + r), outline=255, width=w)
    elif name == 'square': d.rounded_rectangle((a - r, a - r, b + r, b + r), radius=r, outline=255, width=w)
    elif name == 'triangle':
        t = [(m, a - r * .4), (b + r, b), (a - r, b)]
        line(*t, t[0]); [d.ellipse((x - r, y - r, x + r, y + r), fill=255) for x, y in t]
    elif name == 'check': line((a, m), (n * .42, b * .95), (b, a * 1.4))
    else:
        t = {'left': [(b * .8, a), (a * 1.6, m), (b * .8, b)], 'right': [(a * 1.8, a), (b * .9, m), (a * 1.8, b)],
             'up': [(a, b * .8), (m, a * 1.6), (b, b * .8)], 'down': [(a, a * 1.8), (m, b * .9), (b, a * 1.8)]}[name]
        d.polygon(t, fill=255)
    return im.resize((h, h), Image.LANCZOS)

out = ['/* made by scripts/gen-menufont.py; letters: Inter, SIL Open Font License 1.1 */', '#include "menufont.h"']
fonts = []
for i, (path, size) in enumerate(SIZES):
    f = ImageFont.truetype(path, size); asc, desc = f.getmetrics(); h = asc + desc
    data, glyphs = [], []
    def add(im, adv, code):
        box = im.getbbox() or (0, 0, 1, 1); im = im.crop(box)
        glyphs.append((code, len(data), box[0] - 4, box[1], im.width, im.height, adv)); data.extend(im.tobytes())
    for n, s in enumerate(SYMBOLS):
        z = round(size * .86); im = Image.new('L', (z + 8, h)); im.paste(symbol(s, z), (4, asc - round(size * .8))); add(im, z + round(size * .12), n + 1)
    for c in CODES:
        adv = f.getlength(chr(c)); im = Image.new('L', (int(adv) + 24, h + 4)); ImageDraw.Draw(im).text((4, 0), chr(c), 255, font=f); add(im, round(adv), c)
    out.append(f'static const unsigned char d{i}[] = {{' + ','.join(map(str, data)) + '};')
    g = {x[0]: x for x in glyphs}
    out.append(f'static const px_glyph g{i}[256] = {{' + ','.join('{%d,%d,%d,%d,%d,%d}' % g[c][1:] if c in g else '{0,0,0,0,0,0}' for c in range(256)) + '};')
    fonts.append(f'{{ {h}, {asc}, d{i}, g{i} }}')
out.append('const px_face px_faces[3] = { ' + ', '.join(fonts) + ' };')
open(os.path.join(root, 'core/menufont.c'), 'w').write('\n'.join(out) + '\n')
