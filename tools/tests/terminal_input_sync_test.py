#!/usr/bin/env python3
"""The kcurses driver submits only to the selected, focused shell prompt."""
from pathlib import Path
import sys
import unittest
from unittest.mock import patch

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import shell_scrollback_test as terminal


FIRST = (21, 20)


def frame(value="", tab=1, focused=True, cursor=None, prompt=True):
    width, height = 720, 430
    rgb = bytearray(width * height * 3)
    x, y = FIRST
    def rect(xx, yy, w, h, color):
        for row in range(yy, yy+h):
            pos = (row * width + xx) * 3
            rgb[pos:pos+w*3] = color * w

    rect(x + tab * terminal.TAB_WIDTH, y, terminal.TAB_WIDTH - 1, 2,
         terminal.TAB_ACCENT)

    def line(gy, text, col_cursor=None):
        for col, ch in enumerate(text):
            ink = (terminal.PROMPT_USER if col < 4 else
                   terminal.PROMPT_MARKER if col == 10 else terminal.FG)
            glyph = terminal.GLYPHS[ord(ch) - 32]
            for r in range(16):
                for b in range(8):
                    if glyph[r // 2] & (1 << b) and (b or col):
                        rect(x - 1 + col * 8 + b, gy + r, 1, 1, ink)
        if col_cursor is not None:
            rect(x - 1 + col_cursor * 8, gy, 8, 16, terminal.FG)

    # A previous root prompt is visible as history but has no cursor.
    line(y + 2, terminal.ROOT_PROMPT)
    if prompt:
        text = terminal.ROOT_PROMPT + value
        col = len(text) if cursor is None else cursor
        line(y + 2 + 16 * 3, text, col if focused else None)
    return width, height, bytes(rgb)


class TerminalInputSync(unittest.TestCase):
    def test_exact_input_and_selected_tab(self):
        value = "/bin/kcurses.uelf"
        self.assertTrue(terminal.focused_terminal_input(frame(value), FIRST, 1, value))
        self.assertTrue(terminal.focused_terminal_input(frame(value, tab=0), FIRST, 0, value))
        self.assertFalse(terminal.focused_terminal_input(frame(value, tab=0), FIRST, 1, value))
        for bad in (frame(value[:-1]), frame(value+"f"), frame("bin/kcurses.uelf"),
                    frame(value, cursor=12), frame(value, focused=False),
                    frame(value, prompt=False)):
            self.assertFalse(terminal.focused_terminal_input(bad, FIRST, 1, value))

    def test_panel_or_historical_prompt_is_not_ready(self):
        self.assertFalse(terminal.focused_terminal_input(frame(prompt=False), FIRST, 1, ""))
        self.assertFalse(terminal.focused_terminal_input(frame(focused=False), FIRST, 1, ""))
        self.assertFalse(terminal.focused_terminal_input(frame("x"), FIRST, 1, ""))
        self.assertTrue(terminal.focused_terminal_input(frame(), FIRST, 1, ""))

    def test_wait_for_each_echo_before_next_key(self):
        actions = []
        frames = iter([frame(tab=0), frame(focused=False), frame(),
                       frame(), frame("/"), frame("/"), frame("/b")])
        def wait(predicate, description, seconds=25):
            for _ in range(3):
                if predicate():
                    actions.append(description)
                    return True
            raise RuntimeError(description)
        with patch.object(terminal, "wait", side_effect=wait):
            terminal.submit_terminal_command(lambda: next(frames),
                lambda ch: actions.append(("type", ch)), lambda *keys: actions.append(keys),
                FIRST, 1, "/b")
        self.assertEqual(actions, ["tab 2 focused shell prompt", ("type", "/"),
                          "tab 2 command input '/'", ("type", "b"),
                          "tab 2 command input '/b'", ("ret",)])

    def test_no_enter_or_repeated_key_on_partial_input(self):
        actions = []
        frames = iter([frame(), frame(), frame()])
        def wait(predicate, description, seconds=25):
            for _ in range(2):
                if predicate():
                    return True
            raise RuntimeError(description)
        with patch.object(terminal, "wait", side_effect=wait), self.assertRaisesRegex(
                RuntimeError, "command input"):
            terminal.submit_terminal_command(lambda: next(frames),
                lambda ch: actions.append(("type", ch)), lambda *keys: actions.append(keys),
                FIRST, 1, "/bin")
        self.assertEqual(actions, [("type", "/")])


if __name__ == "__main__":
    unittest.main()
