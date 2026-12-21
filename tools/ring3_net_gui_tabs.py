"""Shared tab synchronization for the isolated Ring 3 progress checks."""
import time

from context_menu_test import wait
from shell_scrollback_test import glyph_text_origin

ACCENT = bytes.fromhex("5eead4")
TAB_WIDTH = 116
PROMPT = "@kos:"
FREE_OUTPUT = "memory (KiB):"


class ProgressTabs:
    def __init__(self, shot, qmp, type_text, key):
        self.shot = shot
        self.qmp = qmp
        self.type_text = type_text
        self.key = key
        self.x, self.y = wait(lambda: self._active_tab(self.shot()), "first terminal tab")
        self.wait_active(0, prompt=True)

    @staticmethod
    def _active_tab(frame):
        width, _, rgb = frame
        offset = rgb.find(ACCENT * (TAB_WIDTH - 1))
        return (offset // 3 % width, offset // 3 // width) if offset >= 0 else None

    def wait_active(self, index, prompt=False):
        expected = (self.x + index * TAB_WIDTH, self.y)

        def ready():
            frame = self.shot()
            return self._active_tab(frame) == expected and (
                not prompt or glyph_text_origin(frame, PROMPT) is not None
            )

        wait(ready, f"tab {index + 1} {'ready at its prompt' if prompt else 'selected'}", 3)

    def select(self, index, prompt=False):
        width, height, _ = self.shot()
        x = self.x + (15 if index == 0 else TAB_WIDTH + 10)
        y = self.y - 10
        self.qmp("input-send-event", events=[
            {"type": "abs", "data": {"axis": "x", "value": round(x * 32767 / (width - 1))}},
            {"type": "abs", "data": {"axis": "y", "value": round(y * 32767 / (height - 1))}},
        ])
        time.sleep(0.15)
        for down in (True, False):
            self.qmp("input-send-event", events=[
                {"type": "btn", "data": {"button": "left", "down": down}}])
            time.sleep(0.18)
        self.qmp("input-send-event", events=[
            {"type": "abs", "data": {"axis": "x", "value": 0}},
            {"type": "abs", "data": {"axis": "y", "value": 0}},
        ])
        self.wait_active(index, prompt=prompt)

    def prepare_second(self):
        # Creating and scheduling a terminal is asynchronous. Do not mix
        # that startup with the deadline of an already pending network call.
        self.select(1, prompt=True)
        self.select(0, prompt=True)

    def command(self, text):
        self.type_text(text)
        self.key("ret")

    def fresh_second_result(self):
        self.select(1, prompt=True)
        if glyph_text_origin(self.shot(), FREE_OUTPUT):
            raise RuntimeError("Unexpected output before issuing the second-tab command")
        self.command("free")

        def drawn():
            frame = self.shot()
            return self._active_tab(frame) == (self.x + TAB_WIDTH, self.y) and (
                glyph_text_origin(frame, FREE_OUTPUT) is not None
            )

        wait(drawn, "new Ring 3 output drawn in second tab", 4)

    def wait_first_result(self, description):
        self.select(0)

        def result():
            frame = self.shot()
            return self._active_tab(frame) == (self.x, self.y) and all(
                glyph_text_origin(frame, text) is not None for text in ("GUI wait PASS", "exit 0")
            )

        wait(result, description, 8)
