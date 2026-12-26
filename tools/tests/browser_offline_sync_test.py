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
from terminal_input_sync_test import frame as terminal_frame, FIRST


def frame(value="", active=True, focused=True, cursor=None, pointer=False, address_pointer=False, client_width=320):
    width,height=max(400, client_width+40),100
    rgb=bytearray(width*height*3)
    x,y=20,5
    def rect(xx,yy,w,h,color):
        for row in range(yy,yy+h):
            i=(row*width+xx)*3
            rgb[i:i+w*3]=color*w
    rect(x,y,client_width,80,browser.CHROME)
    rect(x,y,client_width,2,browser.ACTIVE_STRIPE if active else browser.INACTIVE_STRIPE)
    rect(x+10,y+9,client_width-20,24,browser.ADDRESS_FOCUS if focused else bytes.fromhex("243650"))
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
    if address_pointer:
        rect(x+19,y+17,6,9,bytes.fromhex("ffffff"))
    return width,height,bytes(rgb)


class BrowserSync(unittest.TestCase):
    def test_exact_focus_and_address(self):
        value="kos:/guide"
        self.assertEqual(browser.active_browser_origin(frame(value)),(20,5))
        self.assertEqual(browser.browser_origin(frame(value,active=False)),(20,5))
        self.assertEqual(browser.active_browser_origin(frame(value,pointer=True)),(20,5))
        self.assertFalse(browser.focused_address_is(frame(value,active=False,pointer=True),value))
        self.assertTrue(browser.focused_address_is(frame(value),value))
        for bad in (frame(value,active=False),frame(value,focused=False),
                    frame("kos:/guid"),frame("kos:/guidee"),frame("kos:/gude"),
                    frame(value,cursor=1)):
            self.assertFalse(browser.focused_address_is(bad,value))

    def test_maximized_client_uses_full_width_and_preserves_focus(self):
        for active in (True, False):
            with self.subTest(active=active):
                full = frame("kos:/guide", active=active, pointer=True, client_width=1278)
                self.assertEqual(browser.client_width(full, 20, 5), 1278)
                self.assertEqual(browser.browser_origin(full), (20, 5))
                self.assertEqual(browser.active_browser_origin(full), (20, 5) if active else None)
                self.assertEqual(browser.focused_address_is(full, "kos:/guide"), active)

    def test_partial_chrome_or_stripe_does_not_confirm_browser(self):
        self.assertIsNone(browser.browser_origin(frame(client_width=300)))
        width, height, rgb = frame(client_width=1278)
        altered = bytearray(rgb)
        for row in (5, 6):
            start = (row * width + 20 + 320) * 3
            altered[start:start + (1278-320)*3] = bytes((1278-320)*3)
        self.assertIsNone(browser.browser_origin((width, height, bytes(altered))))

    def test_clear_requires_active_focus_and_no_previous_text(self):
        self.assertTrue(browser.focused_address_is(frame(),""))
        self.assertFalse(browser.focused_address_is(frame("kos:/home",cursor=0),""))
        self.assertFalse(browser.focused_address_is(frame(active=False),""))
        self.assertFalse(browser.focused_address_is(frame(focused=False),""))

    def test_pointer_can_mask_a_successfully_cleared_address(self):
        # The real QEMU reproduction shows the empty focused address and
        # active stripe, but the composited mouse sprite covers glyph pixels.
        obscured=frame(address_pointer=True)
        self.assertEqual(browser.active_browser_origin(obscured),(20,5))
        self.assertFalse(browser.focused_address_is(obscured,""))
        self.assertTrue(browser.focused_address_is(frame(),""))

    def test_park_pointer_moves_only_absolute_axes_no_click(self):
        events=[]
        browser.park_browser_pointer(lambda method,**kw:events.append((method,kw)))
        self.assertEqual(events,[("input-send-event",{"events":[
            {"type":"abs","data":{"axis":"x","value":0}},
            {"type":"abs","data":{"axis":"y","value":0}}]})])

    def test_shell_requires_live_focused_prompt(self):
        self.assertEqual(browser.focused_shell_origin(terminal_frame(tab=0)),FIRST)
        self.assertIsNone(browser.focused_shell_origin(terminal_frame(tab=0,focused=False)))
        self.assertIsNone(browser.focused_shell_origin(terminal_frame("browser",tab=0)))
        self.assertIsNone(browser.focused_shell_origin(terminal_frame(tab=0,prompt=False)))

    def test_wait_for_guest_confirmation_before_each_input(self):
        value="kos:/guide"
        frames=iter([frame("kos:/home",active=False),frame("kos:/home",focused=False),
                     frame("kos:/home",focused=False),frame(""),
                     *[frame(value[:i]) for i in range(1,len(value)+1)]])
        actions=[]
        def wait(predicate,description):
            for _ in range(3):
                result=predicate()
                if result:
                    actions.append(description);return result
            raise RuntimeError(description)
        with patch.object(browser,"wait",side_effect=wait):
            browser.enter_address(lambda:next(frames),lambda part:actions.append(("type",part)),
                                  lambda *keys:actions.append(keys),value,
                                  lambda:actions.append("park"))
        self.assertEqual(actions[:5],["park","active browser keyboard focus",
            "stable active browser focus",("ctrl","l"),"Ctrl+L cleared and focused the address field"])
        self.assertEqual(actions[-2],"exact typed address before Enter: "+value)
        self.assertEqual(actions[-1],("ret",))

    def test_never_submit_partial_or_unfocused_address(self):
        sent=[]
        frames=iter([frame("kos:/home",focused=False),frame("kos:/home",focused=False),
                     frame(""),frame("kos:/guid")])
        def wait(predicate,description):
            result=predicate()
            if not result:
                raise RuntimeError(description)
            return result
        with patch.object(browser,"wait",side_effect=wait), self.assertRaisesRegex(RuntimeError,"exact typed address"):
            browser.enter_address(lambda:next(frames),lambda _:None,lambda *keys:sent.append(keys),
                                  "kos:/guide",lambda:None)
        self.assertNotIn(("ret",),sent)

    def test_refocus_after_stale_active_frame_and_type_exact_prefixes(self):
        value="kos:/guide"
        frames=iter([frame("kos:/home"),frame("kos:/home",active=False),
                     frame("kos:/home"),frame("kos:/home"),frame(""),
                     *[frame(value[:i]) for i in range(1,len(value)+1)]])
        actions=[]
        def wait(predicate,description):
            for _ in range(3):
                result=predicate()
                if result:
                    actions.append(description);return result
            raise RuntimeError(description)
        with patch.object(browser,"wait",side_effect=wait):
            browser.enter_address(lambda:next(frames),lambda part:actions.append(("type",part)),
                lambda *keys:actions.append(keys),value,lambda:actions.append("park"),
                focus_browser=lambda origin:actions.append(("focus",origin)),
                clear_address=lambda:actions.append("Ctrl+L"))
        self.assertEqual(actions[:7],["park","visible browser client",("focus",(20,5)),
            "park","active browser keyboard focus","stable active browser focus","Ctrl+L"])
        self.assertEqual(actions.count("Ctrl+L"),1)
        self.assertEqual(actions[-1],("ret",))

    def test_reload_and_escape_single_ordered_transaction(self):
        actions=[]
        browser.cancel_reload(lambda method,**kw:actions.append((method,kw)))
        self.assertEqual(len(actions),1)
        method,kwargs=actions[0]
        self.assertEqual(method,"input-send-event")
        events=kwargs["events"]
        self.assertTrue(all(e["type"]=="key" and e["data"]["key"]["type"]=="qcode"
                            for e in events))
        self.assertEqual([(e["data"]["key"]["data"],e["data"]["down"]) for e in events],
                         [("f5",True),("f5",False),("esc",True),("esc",False)])

    def test_ctrl_l_order_and_releases(self):
        actions=[]
        def q(method,**kw):
            actions.append((method,kw["events"][0]["data"]["key"]["data"],
                            kw["events"][0]["data"]["down"]))
        with patch.object(browser.time,"sleep"):
            browser.clear_address_chord(q)
        self.assertEqual(actions,[("input-send-event","ctrl",True),
            ("input-send-event","l",True),("input-send-event","l",False),
            ("input-send-event","ctrl",False)])

    def test_ctrl_released_on_letter_press_failure(self):
        actions=[]
        def q(method,**kw):
            event=kw["events"][0]["data"]
            pair=(event["key"]["data"],event["down"]);actions.append(pair)
            if pair==("l",True):raise RuntimeError("qmp error")
        with patch.object(browser.time,"sleep"), self.assertRaisesRegex(RuntimeError,"qmp error"):
            browser.clear_address_chord(q)
        self.assertEqual(actions,[("ctrl",True),("l",True),("ctrl",False)])

    def test_never_send_ctrl_l_to_lost_focus(self):
        sent=[]
        frames=iter([frame("kos:/home"),frame("kos:/home",active=False)])
        def wait(predicate,description):
            result=predicate()
            if not result:raise RuntimeError(description)
            return result
        with patch.object(browser,"wait",side_effect=wait), self.assertRaisesRegex(RuntimeError,"stable active"):
            browser.enter_address(lambda:next(frames),lambda _:None,lambda *keys:sent.append(keys),
                                  "kos:/guide",lambda:None)
        self.assertEqual(sent,[])


if __name__=="__main__":
    unittest.main()
