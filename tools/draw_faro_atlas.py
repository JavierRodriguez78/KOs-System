#!/usr/bin/env python3
"""Paint Faro de Bruma's original 8-bit BMP atlas (no dependencies)."""
import math
import random
import struct
from pathlib import Path

W, H = 256, 192
p = [
    0xff00ff, 0x101833, 0x192846, 0x233d58, 0x345470, 0x48677f,
    0x658692, 0x86a1a1, 0xbab9a4, 0xffe5b3, 0xf2bc76, 0xda8b65,
    0x725878, 0x463d65, 0x273953, 0x20344b, 0x29465a, 0x335e70,
    0x487b88, 0x77a5a4, 0x122934, 0x1d4147, 0x36545a, 0x946e67,
    0xbc9374, 0x54a288, 0x7cc6a0, 0xa2e1ad, 0x1a232e, 0x32304e,
    0x674777, 0xab6890, 0xe48aa1, 0xffefa8, 0xf7a64e, 0xd56e49,
    0x18505b, 0x277f84, 0x5dc4b1, 0x8be4c8, 0xfff0d7, 0x3e2942,
]
pix = bytearray(W * H)
rng = random.Random(251187)


def dot(x, y, c):
    if 0 <= x < W and 0 <= y < H:
        pix[y * W + x] = c


def line(x, y, w, c):
    for i in range(w):
        dot(x + i, y, c)


def box(x, y, w, h, c):
    for j in range(h):
        line(x, y+j, w, c)


def polygon(points, color):
    for y in range(min(y for x, y in points), max(y for x, y in points)):
        cuts = []
        for (x0, y0), (x1, y1) in zip(points, points[1:] + points[:1]):
            if min(y0, y1) <= y + .5 < max(y0, y1):
                cuts.append(x0 + (y + .5 - y0) * (x1 - x0) / (y1 - y0))
        cuts.sort()
        for a, b in zip(cuts[::2], cuts[1::2]):
            line(math.ceil(a), y, math.ceil(b) - math.ceil(a), color)


# Backdrop: dithered dusk gradient, moon with craters, wisps and stars.
dither = ((0, 8, 2, 10), (12, 4, 14, 6), (3, 11, 1, 9), (15, 7, 13, 5))
sky = [1, 2, 3, 4, 5, 6, 12, 11]
for y in range(100):
    t = y * 1.0 / 100 * (len(sky) - 1)
    for x in range(160):
        c = sky[int(t) + int(t % 1 * 16 > dither[y % 4][x % 4])]
        dx, dy = x-120, y-32
        d = dx*dx+dy*dy
        if d < 256 and (d < 132 or (x+y)%3 == 0):
            c = 7
        if d <= 11*11:
            c = 9 if dy < 4 else 10
        dot(x, y, c)
for cx, cy, r in [(117, 28, 2), (124, 34, 3), (114, 35, 2), (123, 26, 1)]:
    for y in range(cy-r, cy+r+1):
        for x in range(cx-r, cx+r+1):
            if (x-cx)**2+(y-cy)**2 <= r*r:
                dot(x,y,10 if y < 36 else 11)
for _ in range(43):
    x, y = rng.randrange(3,157),rng.randrange(3,51)
    if (x-120)**2+(y-32)**2>289:
        dot(x,y,rng.choice([5,6,7,9]))
for x,y in [(27,19),(58,35),(91,13)]:
    line(x-1,y,3,7)
    dot(x,y-1,7)
    dot(x,y+1,7)
    dot(x,y,9)
for i in range(8):
    x, y = rng.randrange(8,110),rng.randrange(49,86)
    for j in range(rng.randrange(2,5)):
        line(x+j*3,y+j,rng.randrange(7,24),5 if y<67 else 6)

# Tileable cliff silhouette with exposed strata.
for x in range(128):
    phase = x * math.tau / 128
    top = int(18 - 8*math.sin(phase*2+.5) - 5*math.sin(phase*3+1) - 3*math.sin(phase*7))
    for y in range(top,40):
        v=y-top
        dot(x,100+y,6 if v==0 else (4 if v<6 else 3 if v<16 else 14))
        if v>3 and (y+x//9)%13 in (0,1) and x%11<8:
            dot(x,100+y,5 if v<13 else 4)
# Tileable moving sea.
for y in range(40):
    line(0,140+y,128,18 if y<4 else 17 if y<12 else 16 if y<25 else 15)
for _ in range(160):
    y = rng.randrange(40)
    x = rng.randrange(128)
    c = rng.choice([17,18,19]) if y<26 else rng.choice([16,17,18])
    for j in range(rng.randrange(2,15)):
        dot((x+j)%128,140+y,c)

# Ground cap and repeatable layers of weathered blocks.
for tx in range(3):
    off=160+tx*16
    for y in range(16):
        for x in range(16):
            c=21 if (y%7==6 or (x+(y//7)*5)%11==0) else rng.choice([22,22,22,23,24])
            if tx==0 and y<5+(x*3+x//3)%3:
                c=[27,26,25,25,21,21,21][min(y,6)]
            if tx==2:
                c=20 if y>11 else c
            dot(off+x,y,c)
# 3 explorer frames, painted row by row. Left facing is mirrored in game.
hero=[
    "................", "......OOO.......", "....OYYYYO......", "...OYYHHYYO.....",
    "...OYYYYYYOO....", "..OYYYYYYYYO....", "..OOOOOOOOO.....", "....OTTOFEO.....",
    "....OTTFFFFO....", "....OOFFFEO.....", "...OSSSOOOO.....", "...OSSCCTO......",
    "..OSSOCCCTO.....", "..OTTOCCCTO.....", "...OOOTTTO......", "....OTTTTO......",
    "....OTOTTO......", "....OBOOBO......", "...OBBOBBO......", "...OOOOOOO......",
]
colors=dict(zip("OYHFESTCB",[28,10,9,24,28,34,36,38,40]))
# map T to jacket shadow; O is silhouette
colors["T"]=36
for f in range(3):
    for y,row in enumerate(hero):
        for x,c in enumerate(row):
            if c != ".":
                dot(160+16*f+x,20+y,colors[c])
    if f:
        box(160+16*f,37,16,3,0)
        if f==1:
            for x,y in [(3,37),(10,36)]:
                box(160+16*f+x,y,4,2,28)
                line(161+16*f+x,y,2,40)
        else:
            for x,y in [(2,36),(9,37)]:
                box(160+16*f+x,y,4,2,28)
                line(161+16*f+x,y,2,40)

crab=[
    "................", "................", "...PP......PP...", "..PMP......PMP..",
    "..PMP......PMP..", "...OPP....PPO...", "...OOOPPPPOOO...", "..OPMMMMMMMPOO..",
    ".OPMMMMMMMMMPO..", ".OPMMYYMYYMMPO..", "..OMMOOMOOMMO...", "...OMMMMMMMO....",
    "...OOOMMMOOO....", "..OO.OOOOO.OO...", "................", "................",
]
for f in range(2):
    for y,row in enumerate(crab):
        for x,c in enumerate(row):
            if c!=".":
                dot(160+f*16+x,43+y+(f and y<6),dict(O=41,P=32,M=31,Y=33)[c])

# Crystal faceting and a lighthouse with real lantern, masonry and entrance.
polygon([(165,64),(168,64),(171,68),(168,73),(165,73),(162,68)],34)
polygon([(165,64),(168,64),(168,68),(162,68)],33)
polygon([(168,68),(171,68),(168,73)],35)
dot(165,66,40)
polygon([(215,117),(220,72),(237,72),(243,117)],28)
polygon([(217,116),(222,73),(235,73),(241,116)],8)
polygon([(230,74),(236,74),(241,116),(230,116)],23)
for y in (81,94,105,114):
    line(219,y,19,24)
box(220,65,17,10,28)
box(222,66,13,7,10)
box(224,66,7,7,33)
line(221,69,15,34)
polygon([(215,65),(227,57),(230,57),(242,65)],41)
line(218,64,21,32)
box(225,82,6,8,2)
box(225,100,10,16,28)
box(227,103,6,13,36)
dot(231,110,33)
line(215,116,28,20)

palette = b"".join(struct.pack("<I", c) for c in p+[0]*(256-len(p)))
offset = 14+40+len(palette)
header = struct.pack("<2sIHHI",b"BM",offset+len(pix),0,0,offset)
# Top-down DIB so native KOs can blit without a row conversion.
info = struct.pack("<IiiHHIIiiII",40,W,-H,1,8,0,len(pix),2835,2835,256,256)
out = Path(__file__).resolve().parents[1]/"disk/home/examples/faro-art.bmp"
out.write_bytes(header+info+palette+pix)

