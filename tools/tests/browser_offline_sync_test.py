#!/usr/bin/env python3
"""Check that the browser driver waits for actual focus and exact entered URL."""
from pathlib import Path
import sys
import unittest
from unittest.mock import patch

sys.dont_write_bytecode = True
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
import browser_offline_test as browser
from shell_scrollback_test import GLYPHS


def frame(value="", active=True, focused=True, cursor=None, pointer=False):
    width,height=400,100
    rgb=bytearray(width*height*3)
    x,y=20,5
    def rect(xx,yy,w,h,color):
        for row in range(yy,yy+h):
            i=(row*width+xx)*3
            rgb[i:i+w*3]=color*w
    rect(x,y,320,80,browser.CHROME)
    rect(x,y,320,2,browser.ACTIVE_STRIPE if active else bytes.fromhex("435169"))
    rect(x+10,y+9,300,24,browser.ADDRESS_FOCUS if focused else bytes.fromhex("243650"))
    for j,ch in enumerate("Start page"):
        for r in range(8):
            for b in range(8):
                if GLYPHS[ord(ch)-32][r] & (1<<b):
                    rect(x+12+j*8+b,y+68+r,1,1,browser.ACCENT)
    if pointer:
        rect(x+70,y,8,2,bytes.fromhex("ffffff"))
    for j,ch in enumerate(value):
        glyph=GLYPHS[ord(ch)-32]
        for r in range(8):
            for b in range(8):
                if glyph[r] & (1<<b):
                    rect(x+18+j*8+b,y+17+r,1,1,browser.INK)
    if active and focused:
        rect(x+18+(len(value) if cursor is None else cursor)*8,y+26,7,1,browser.ACCENT)
    return width,height,bytes(rgb)


class BrowserSync(unittest.TestCase):
    def test_exact_focus_and_address(self):
        value="kos:/guide"
        self.assertEqual(browser.active_browser_origin(frame(value)),(20,5))
        self.assertEqual(browser.active_browser_origin(frame(value,pointer=True)),(20,5))
        self.assertFalse(browser.focused_address_is(frame(value,active=False,pointer=True),value))
        self.assertTrue(browser.focused_address_is(frame(value),value))
        for bad in (frame(value,active=False),frame(value,focused=False),
                    frame("kos:/guid"),frame("kos:/guidee"),frame("kos:/gude"),
                    frame(value,cursor=1)):
            self.assertFalse(browser.focused_address_is(bad,value))

    def test_clear_requires_active_focus_and_no_previous_text(self):
        self.assertTrue(browser.focused_address_is(frame(),""))
        self.assertFalse(browser.focused_address_is(frame("kos:/home",cursor=0),""))
        self.assertFalse(browser.focused_address_is(frame(active=False),""))
        self.assertFalse(browser.focused_address_is(frame(focused=False),""))

    def test_wait_for_guest_confirmation_before_each_input(self):
        value="kos:/guide"
        frames=iter([frame("kos:/home",active=False),frame("kos:/home",focused=False),
                     frame("kos:/home",focused=False),frame(""),frame("kos:/guid"),frame(value)])
        actions=[]
        def wait(predicate,description):
            for _ in range(3):
                if predicate():
                    actions.append(description);return True
            raise RuntimeError(description)
        with patch.object(browser,"wait",side_effect=wait):
            browser.enter_address(lambda:next(frames),lambda part:actions.append(("type",part)),
                                  lambda *keys:actions.append(keys),value)
        self.assertEqual(actions[0],"active browser keyboard focus")
        self.assertEqual(actions[1],("ctrl","l"))
        self.assertEqual(actions[2],"Ctrl+L cleared and focused the address field")
        self.assertEqual(actions[-2],"exact typed address before Enter: "+value)
        self.assertEqual(actions[-1],("ret",))

    def test_never_submit_partial_or_unfocused_address(self):
        sent=[]
        frames=iter([frame("kos:/home",focused=False),frame(""),frame("kos:/guid")])
        def wait(predicate,description):
            if not predicate():
                raise RuntimeError(description)
        with patch.object(browser,"wait",side_effect=wait), self.assertRaisesRegex(RuntimeError,"exact typed address"):
            browser.enter_address(lambda:next(frames),lambda _:None,lambda *keys:sent.append(keys),"kos:/guide")
        self.assertNotIn(("ret",),sent)


if __name__=="__main__":
    unittest.main()
