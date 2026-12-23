"""Keys to press over QMP to type text in KOs (kernel/docs/keyboard.md).

QEMU's qcodes name the keys of a US keyboard by position. KOs reads them with
its own layout, Spanish (ES) unless /ETC/KEYBOARD.CFG says otherwise, so a
character is not always the qcode of the same name: on ES `minus` types an
apostrophe and `slash` types '-'.

    keys("-")  -> ["slash"]          keys("/") -> ["kp_divide"]
    keys("A")  -> ["shift", "a"]     keys("@") -> ["alt_r", "2"]

send-key presses the list together (modifiers first).
"""

LAYOUT = "es"     # KOs's default

_COMMON = {" ": ["spc"], "\n": ["ret"], "\t": ["tab"], ".": ["dot"], ",": ["comma"], "/": ["kp_divide"],
           "*": ["kp_multiply"]}

_ES = {
    "-": ["slash"], "_": ["shift", "slash"], ":": ["shift", "dot"], ";": ["shift", "comma"],
    "'": ["minus"], "?": ["shift", "minus"], "=": ["shift", "0"], "+": ["bracket_right"],
    "!": ["shift", "1"], '"': ["shift", "2"], "$": ["shift", "4"], "%": ["shift", "5"], "&": ["shift", "6"],
    "(": ["shift", "8"], ")": ["shift", "9"], "<": ["less"], ">": ["shift", "less"],
    "|": ["alt_r", "1"], "@": ["alt_r", "2"], "#": ["alt_r", "3"], "~": ["alt_r", "4"],
    "\\": ["alt_r", "grave_accent"], "[": ["alt_r", "bracket_left"], "]": ["alt_r", "bracket_right"],
    "{": ["alt_r", "apostrophe"], "}": ["alt_r", "backslash"], "`": ["bracket_left"], "^": ["shift", "bracket_left"],
}

_US = {
    "-": ["minus"], "_": ["shift", "minus"], ":": ["shift", "semicolon"], ";": ["semicolon"],
    "'": ["apostrophe"], '"': ["shift", "apostrophe"], "?": ["shift", "slash"], "=": ["equal"], "+": ["shift", "equal"],
    "!": ["shift", "1"], "@": ["shift", "2"], "#": ["shift", "3"], "$": ["shift", "4"], "%": ["shift", "5"],
    "^": ["shift", "6"], "&": ["shift", "7"], "(": ["shift", "9"], ")": ["shift", "0"],
    "<": ["shift", "comma"], ">": ["shift", "dot"], "|": ["shift", "backslash"], "~": ["shift", "grave_accent"],
    "\\": ["backslash"], "[": ["bracket_left"], "]": ["bracket_right"], "{": ["shift", "bracket_left"],
    "}": ["shift", "bracket_right"], "`": ["grave_accent"],
}


def keys(ch, layout=LAYOUT):
    """The qcodes to press together to type one character."""
    if len(ch) != 1:
        return [ch]                                    # already a qcode: "ret", "f5", "tab"...
    if ch.isascii() and ch.isalpha():
        return ["shift", ch.lower()] if ch.isupper() else [ch]
    if ch.isascii() and ch.isdigit():
        return [ch]
    if ch in _COMMON:
        return _COMMON[ch]
    table = _ES if layout == "es" else _US
    if ch not in table:
        raise ValueError(f"cannot type {ch!r} on layout {layout}")
    return table[ch]


def events(ch, layout=LAYOUT):
    """The `keys` argument of QMP send-key for one character."""
    return [{"type": "qcode", "data": k} for k in keys(ch, layout)]
