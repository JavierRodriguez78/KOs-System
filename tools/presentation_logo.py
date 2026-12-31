#!/usr/bin/env python3
"""Build a bounded Ring 3 rendition of KOs' existing GIMP header image."""
import ast
import re
import sys
from pathlib import Path

def decode_source(source):
    text = source.read_text(encoding="ascii")
    w = int(re.search(r"KOS_LOGO_WIDTH = (\d+);", text)[1])
    h = int(re.search(r"KOS_LOGO_HEIGHT = (\d+);", text)[1])
    if not (1 <= w <= 2048 and 1 <= h <= 2048):
        raise ValueError("invalid logo dimensions")
    src = text.split('static const char KOS_LOGO_DATA[] =', 1)[1]
    chunks = re.findall(r'"(?:[^"\\]|\\["\\])*"', src)
    data = ''.join(ast.literal_eval(s) for s in chunks).encode("ascii")
    if len(data) != w*h*4 or min(data) < 33 or max(data) > 96:
        raise ValueError("invalid logo encoding")
    rgb = bytearray(w*h*3)
    for i in range(w*h):
        a,b,c,d = (x-33 for x in data[i*4:i*4+4])
        rgb[i*3:i*3+3] = bytes(((a<<2)|(b>>4), ((b&15)<<4)|(c>>2), ((c&3)<<6)|d))
    return w, h, rgb

def generate(source):
    w, h, rgb = decode_source(source)
    bg = sum(rgb[:3])
    x0,y0,x1,y1 = w,h,0,0
    for y in range(0,h,2):
        for x in range(0,w,2):
            k=(y*w+x)*3
            if sum(rgb[k:k+3])-bg > 96:
                x0,y0,x1,y1=min(x0,x),min(y0,y),max(x1,x+1),max(y1,y+1)
    if x0>=x1 or y0>=y1:
        raise ValueError("empty logo")
    bw,bh=x1-x0,y1-y0
    width=min(288, max(1, 200*bw//bh))
    height=max(1, min(200,width*bh//bw))
    def sample(x,y,nx,ny):
        total=[0,0,0]
        for j in range(4):
            for i in range(4):
                sx=x0+((8*x+2*i+1)*bw)//(8*nx)
                sy=y0+((8*y+2*j+1)*bh)//(8*ny)
                k=(sy*w+sx)*3
                for c in range(3): total[c]+=rgb[k+c]
        return tuple(v//16 for v in total)
    values=[(r<<16)|(g<<8)|b for y in range(height) for x in range(width)
            for r,g,b in (sample(x,y,width,height),)]
    cols=48
    rows=max(1,min(20,(cols*bh+bw)//(2*bw)))
    # ASCII works on the VGA and graphical terminals, without color or raw
    # terminal control bytes. It is sampled from the actual asset.
    art=[]
    for y in range(rows):
        line=''.join('#' if sum(sample(x,y,cols,rows))-bg > 75 else ' '
                     for x in range(cols)).rstrip()
        art.append(line)
    out=["/* Generated from common/logo.h; do not edit. */",
         f"#define KOS_PRESENT_LOGO_W {width}u",f"#define KOS_PRESENT_LOGO_H {height}u",
         f"#define KOS_PRESENT_LOGO_BG 0x{rgb[0]:02x}{rgb[1]:02x}{rgb[2]:02x}u",
         "static const uint32_t kos_present_logo_pixels[] = {"]
    for i in range(0,len(values),12):
        out.append(','.join(f'0x{x:06x}u' for x in values[i:i+12])+',')
    out.extend(["};","static const char kos_present_logo_text[] ="])
    out.extend('    "'+line+'\\n"' for line in art)
    out.extend(['    "KOs SYSTEM\\n";',''])
    return '\n'.join(out)

def generate_kernel(source):
    """Emit a lossless, O(1)-lookup RGB palette, without runtime allocations."""
    w, h, rgb = decode_source(source)
    palette = {}
    indices = []
    for i in range(0, len(rgb), 3):
        color = (rgb[i] << 16) | (rgb[i+1] << 8) | rgb[i+2]
        if color not in palette:
            if len(palette) == 65536:
                raise ValueError("kernel logo exceeds 16-bit lossless palette capacity")
            palette[color] = len(palette)
        indices.append(palette[color])
    out = ["/* Generated losslessly from common/logo.h; do not edit. */",
           f"static constexpr uint32_t KOS_LOGO_WIDTH = {w}u;",
           f"static constexpr uint32_t KOS_LOGO_HEIGHT = {h}u;",
           "static constexpr uint32_t kos_kernel_logo_palette[] = {"]
    colors = list(palette)
    for i in range(0, len(colors), 12):
        out.append(",".join(f"0x{v:06x}u" for v in colors[i:i+12]) + ",")
    out.extend(["};", "static constexpr uint16_t kos_kernel_logo_indices[] = {"])
    for i in range(0, len(indices), 24):
        out.append(",".join(str(v) for v in indices[i:i+24]) + ",")
    out.extend(["};", ""])
    return "\n".join(out)

if __name__ == "__main__":
    if len(sys.argv) not in (3, 4) or (len(sys.argv) == 4 and sys.argv[3] != "--kernel"):
        raise SystemExit("usage: presentation_logo.py <source> <output> [--kernel]")
    generator = generate_kernel if len(sys.argv) == 4 else generate
    Path(sys.argv[2]).write_text(generator(Path(sys.argv[1])), encoding="ascii")
