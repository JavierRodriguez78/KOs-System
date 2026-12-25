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


def frame(value="", tab=1, focused=True, cursor=None, prompt=True,
          prompt_text=terminal.ROOT_PROMPT, path_cols=()):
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
                   terminal.PROMPT_MARKER if col == len(prompt_text)-2 else
                   bytes.fromhex("ffff55") if col in path_cols else terminal.FG)
            glyph = terminal.GLYPHS[ord(ch) - 32]
            for r in range(16):
                for b in range(8):
                    if glyph[r // 2] & (1 << b) and (b or col):
                        rect(x - 1 + col * 8 + b, gy + r, 1, 1, ink)
        if col_cursor is not None:
            rect(x - 1 + col_cursor * 8, gy, 8, 16, terminal.FG)

    # A previous root prompt is visible as history but has no cursor.
    line(y + 2, prompt_text)
    if prompt:
        text = prompt_text + value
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

    def test_colored_home_prompt_requires_exact_input_and_live_cursor(self):
        prompt = "root@kos:~# "
        value = 'run-kcc-user "./quoted program.uelf" "uno dos" ""'
        args = {"prompt": prompt, "path_cols": (9,)}
        shown = lambda text, **kw: frame(text, tab=0, prompt_text=prompt,
                                          path_cols=(9,), **kw)
        self.assertTrue(terminal.focused_terminal_input(shown(value), FIRST, 0,
                                                       value, **args))
        self.assertFalse(terminal.focused_terminal_input(shown(value[:-1]), FIRST, 0,
                                                        value, **args))
        self.assertFalse(terminal.focused_terminal_input(shown(value, focused=False),
                                                        FIRST, 0, value, **args))
        self.assertFalse(terminal.focused_terminal_input(shown(value), FIRST, 0, value))
        self.assertFalse(terminal.focused_terminal_input(
            frame(value, tab=0, prompt_text=prompt), FIRST, 0, value, **args))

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


class TextLoginSync(unittest.TestCase):
    def drive(self, screens, fail=None):
        actions = []
        frames = iter(screens)
        def wait(predicate, description, seconds=25):
            for _ in range(3):
                if predicate():
                    actions.append(description)
                    return True
            raise RuntimeError(description)
        with patch.object(terminal, "wait", side_effect=wait):
            call = lambda: terminal.text_login(lambda: next(frames),
                lambda ch: actions.append(("type", ch)), lambda *keys: actions.append(keys))
            if fail:
                with self.assertRaisesRegex(RuntimeError, fail):
                    call()
            else:
                call()
        return actions

    def test_exact_vga_cells(self):
        data = bytearray(b" \x07" * 2000)
        data[:12] = b"K\x07O\x07S\x07 \x07X\x07Y\x07"
        self.assertEqual(terminal.vga_text(data).splitlines()[0], "KOS XY")
        with self.assertRaisesRegex(RuntimeError, "Incomplete"):
            terminal.vga_text(data[:-1])

    def test_wait_for_real_login_and_each_echo(self):
        screens = ["KOS login:\nBooting", "KOS login:", "KOS login:",
                   "KOS login: r", "KOS login: ro", "KOS login: roo", "KOS login: root",
                   "KOS login: root\nPassword:", "Password:", "Password: *",
                   "Password: **", "Password: ***", "Password: ****",
                   "Welcome to KOS Shell\nroot@kos:/#"]
        actions = self.drive(screens)
        self.assertEqual(actions, ["visible text login prompt",
            ("type","r"), "text login username echo", ("type","o"), "text login username echo",
            ("type","o"), "text login username echo", ("type","t"), "text login username echo",
            ("ret",), "visible text password prompt",
            ("type","r"), "text login masked password echo", ("type","o"), "text login masked password echo",
            ("type","o"), "text login masked password echo", ("type","t"), "text login masked password echo",
            ("ret",), "authenticated root prompt"])

    def test_never_type_on_stale_prompt_or_submit_partial_username(self):
        self.assertEqual(self.drive(["KOS login:\nBooting"]*3, "visible text login"), [])
        actions = self.drive(["KOS login:"] + ["KOS login:"]*3, "username echo")
        self.assertEqual(actions, ["visible text login prompt", ("type","r")])

    def test_no_retry_or_password_submission_on_wrong_echo(self):
        actions = self.drive(["KOS login:", "KOS login: r", "KOS login: ro",
            "KOS login: roo", "KOS login: root", "Password:"]+["Password: **"]*3,
            "masked password echo")
        self.assertEqual(actions.count(("ret",)), 1)
        self.assertEqual(actions[-1], ("type","r"))

    def test_authentication_failure_never_accepted_or_retried(self):
        actions = self.drive(["KOS login:", "KOS login: r", "KOS login: ro",
            "KOS login: roo", "KOS login: root", "Password:", "Password: *",
            "Password: **", "Password: ***", "Password: ****"]+
            ["Login incorrect\nKOS login:"]*3, "authenticated root prompt")
        self.assertEqual(actions.count(("ret",)), 2)
        self.assertEqual(actions[-1], ("ret",))


if __name__ == "__main__":
    unittest.main()
