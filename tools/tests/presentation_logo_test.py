#!/usr/bin/env python3
"""Check bounded deterministic assets and fail closed on invalid input."""
from pathlib import Path
import re
import sys
import tempfile
import unittest
sys.dont_write_bytecode=True
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
from presentation_logo import generate

class PresentationLogo(unittest.TestCase):
    def make_source(self,root,rows):
        # GIMP header uses four six-bit printable values per RGB pixel.
        w=len(rows[0]);h=len(rows)
        data=[]
        for row in rows:
            for v in row:
                r=g=b=v
                data.extend(chr(x+33) for x in (r>>2,((r&3)<<4)|(g>>4),
                    ((g&15)<<2)|(b>>6),b&63))
        source=root/"logo.h"
        payload="".join(data).replace("\\","\\\\").replace('"','\\"')
        source.write_text(f'static const unsigned int KOS_LOGO_WIDTH = {w};\n'
            f'static const unsigned int KOS_LOGO_HEIGHT = {h};\n'
            f'static const char KOS_LOGO_DATA[] = "{payload}";\n')
        return source

    def test_real_asset_bounds_and_content(self):
        source=Path(__file__).resolve().parents[2]/"kernel/include/common/logo.h"
        out=generate(source)
        w,h=(int(re.search(fr"#define KOS_PRESENT_LOGO_{v} (\d+)u",out)[1]) for v in ("W","H"))
        self.assertTrue(0<w<=296 and 0<h<=216)
        values=re.findall(r"0x[0-9a-f]{6}u",out.split("pixels[] = {",1)[1].split("};",1)[0])
        self.assertEqual(len(values),w*h)
        self.assertGreater(len(set(values)),8)
        text=out.split("kos_present_logo_text[] =",1)[1]
        self.assertIn("KOs SYSTEM",text)
        self.assertIn("######",text)
        for line in text.splitlines()[1:]:
            self.assertLessEqual(len(line),60)

    def test_invalid_and_empty_asset(self):
        with tempfile.TemporaryDirectory() as raw:
            root=Path(raw)
            for rows in ([[0,0],[0,0]], [[0,0],[0,0],[0,0]]):
                with self.assertRaisesRegex(ValueError,"empty logo"):
                    generate(self.make_source(root,rows))
            source=self.make_source(root,[[0,0,0,0],[0,255,255,0],[0,255,255,0],[0,0,0,0]])
            t=source.read_text().replace("KOS_LOGO_WIDTH = 4","KOS_LOGO_WIDTH = 5")
            source.write_text(t)
            with self.assertRaisesRegex(ValueError,"invalid logo encoding"):
                generate(source)
if __name__=="__main__":unittest.main()
