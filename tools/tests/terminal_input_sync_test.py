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

    def test_home_prompt_and_highlighted_path(self):
        home="root@kos:~# "
        f=frame("pwd",prompt_text=home,path_cols=(9,))
        self.assertTrue(terminal.focused_terminal_input(f,FIRST,1,"pwd",home,(9,)))
        self.assertFalse(terminal.focused_terminal_input(f,FIRST,1,"pwd"))
        self.assertFalse(terminal.focused_terminal_input(f,FIRST,1,"pwd",home,()))
        self.assertFalse(terminal.focused_terminal_input(frame("pwd",prompt_text=home,
            path_cols=(9,),focused=False),FIRST,1,"pwd",home,(9,)))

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
    @staticmethod
    def screen(login="KOS login:", password=None, welcome=False, tail="", legacy=False):
        rows = ["boot residue", "   KOs System - text console",
                "   " + ("LEGACY mode: only run trusted software (Ring 0)" if legacy
                          else "Sign in to continue"), "", login]
        if password is not None:
            rows.append(password)
        if welcome:
            rows.extend(("Welcome to KOS Shell",
                         "LEGACY: only run trusted software (Ring 0)" if legacy
                         else "PROTECTED: external programs run in Ring 3", "root@kos:/#"))
        return "\n".join(rows + ["", "", "", tail])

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

    def sequence(self, legacy=False, tail=""):
        frame = lambda login="KOS login:", password=None, welcome=False: self.screen(
            login, password, welcome, tail, legacy)
        return [frame(), *[frame("KOS login: " + "root"[:i]) for i in range(1,5)],
                frame("KOS login: root", "Password:"),
                *[frame("KOS login: root", "Password: " + "*"*i) for i in range(1,5)],
                frame("KOS login: root", "Password: ****", True)]

    def test_wait_for_real_login_and_each_echo(self):
        actions = self.drive(["KOS login:\nBooting"] + self.sequence())
        self.assertEqual(actions, ["visible text login prompt",
            ("type","r"), "text login username echo", ("type","o"), "text login username echo",
            ("type","o"), "text login username echo", ("type","t"), "text login username echo",
            ("ret",), "visible text password prompt", ("type","r"), "text login masked password echo",
            ("type","o"), "text login masked password echo", ("type","o"), "text login masked password echo",
            ("type","t"), "text login masked password echo", ("ret",), "authenticated root prompt"])

    def test_residual_boot_log_below_prompt(self):
        # Actual failure from PR #495: trailing fragment is not the active row.
        for legacy in (False, True):
            actions = self.drive(self.sequence(legacy, "                            del weights"))
            self.assertEqual(actions.count(("ret",)), 2)
            self.assertEqual(actions[-1], "authenticated root prompt")

    def test_never_type_on_stale_prompt_or_submit_partial_username(self):
        self.assertEqual(self.drive(["KOS login:\nBooting"]*3, "visible text login"), [])
        self.assertEqual(self.drive([self.screen("Booting", tail="KOS login:")]*3,
                                    "visible text login"), [])
        actions = self.drive([self.screen()]*4, "username echo")
        self.assertEqual(actions, ["visible text login prompt", ("type","r")])

    def test_no_retry_or_password_submission_on_wrong_echo(self):
        actions = self.drive(self.sequence()[:6] +
            [self.screen("KOS login: root", "Password: **")]*3, "masked password echo")
        self.assertEqual(actions.count(("ret",)), 1)
        self.assertEqual(actions[-1], ("type","r"))

    def test_authentication_failure_never_accepted_or_retried(self):
        actions = self.drive(self.sequence()[:-1]+
            [self.screen("KOS login: root", "Password: ****", tail="root@kos:/#")]*3,
            "authenticated root prompt")
        self.assertEqual(actions.count(("ret",)), 2)
        self.assertEqual(actions[-1], ("ret",))


class TextProcessSync(unittest.TestCase):
    def setUp(self):
        self.rows = [""] * 25
        self.rows[12:20] = [
            "   KOs System - text console", "  Sign in to continue", "",
            "KOS login: root", "Password: ****", "Welcome to KOS Shell",
            "PROTECTED: external programs run in Ring 3", "root@kos:/#"]
        self.row, self.prompt, self.input = 19, terminal.ROOT_PROMPT, ""
        self.actions = []
        self.reject_login = False
        self.hidden = False
        self.drop_key = None
        self.bad_output = False
        self.residue = True

    def screen(self):
        return "\n".join(self.rows)

    def type_text(self, ch):
        self.actions.append(("type", ch))
        if ch == self.drop_key:
            return
        self.input += ch
        if not self.hidden:
            self.rows[self.row] = (self.prompt + self.input).rstrip()

    def key(self, name):
        self.actions.append((name,))
        assert name == "ret"
        value, self.input = self.input, ""
        if value == "su user":
            self.hidden=True
            self.rows[20]="Password:"
            self.row=20
        elif self.hidden:
            self.hidden=False
            assert value=="user"
            if self.reject_login:
                self.rows[21:24] = ["Authentication failed", "root@kos:/#", "user@kos:/$"]
                self.row = 22
            else:
                self.rows[21:23] = ["Login successful", "user@kos:/$"]
                self.row, self.prompt = 22, "user@kos:/$ "
            if self.residue:
                self.rows[24] = "                            del weights"
        elif value == "clear":
            self.rows = [self.prompt.rstrip()] + [""] * 24
            self.row = 0
        else:
            # The output must appear after the echoed command, not in it.
            self.rows[1:4] = ["WRONG" if self.bad_output else "permission denied",
                              "[Ring 3 program finished with code 4]", self.prompt.rstrip()]
            self.row = 3
            if self.residue:
                self.rows[24] = "                            del weights"

    @staticmethod
    def wait(predicate, description, seconds=25):
        for _ in range(3):
            if predicate():
                return True
        raise RuntimeError(description)

    def session(self):
        return terminal.TextProcessSession(self.screen, self.type_text, self.key)

    def test_su_and_command_ignore_trailing_boot_residue(self):
        with patch.object(terminal, "wait", side_effect=self.wait):
            session = self.session()
            session.switch_to_user()
            self.assertFalse(self.screen().rstrip().splitlines()[-1].startswith("user@kos:"))
            self.assertEqual(session.row, 22)
            session.command("kill 1", "permission denied")
            self.assertEqual(session.row, 3)
            session.command("resume 1", "permission denied")
            self.assertEqual(session.row, 3)
        self.assertEqual(self.actions.count(("ret",)), 6)

    def test_root_authentication_must_be_anchored(self):
        self.rows[12] = "stale history"
        with patch.object(terminal, "wait", side_effect=self.wait), self.assertRaisesRegex(
                RuntimeError, "authenticated process-test"):
            self.session()
        self.assertEqual(self.actions, [])

    def test_partial_su_input_is_never_submitted(self):
        self.drop_key = "u"
        with patch.object(terminal, "wait", side_effect=self.wait):
            session = self.session()
            with self.assertRaisesRegex(RuntimeError, "text command input"):
                session.switch_to_user()
        self.assertEqual(self.actions, [("type", "s"), ("type", "u")])

    def test_failed_authentication_and_stale_user_prompt_are_not_success(self):
        self.reject_login = True
        with patch.object(terminal, "wait", side_effect=self.wait):
            session = self.session()
            with self.assertRaisesRegex(RuntimeError, "user session"):
                session.switch_to_user()
        self.assertEqual(self.actions.count(("ret",)), 2)

    def test_output_must_be_new_and_not_echoed_command(self):
        self.bad_output = True
        with patch.object(terminal, "wait", side_effect=self.wait):
            session = self.session()
            with self.assertRaisesRegex(RuntimeError, "permission denied"):
                session.command("echo permission denied", "permission denied")
        self.assertEqual(self.actions.count(("ret",)), 2)


if __name__ == "__main__":
    unittest.main()
