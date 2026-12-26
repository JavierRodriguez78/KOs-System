# Paint local HTML and CSS in KOs Browser

Issue #165 connects the existing offline window, fixture DOM and CSS
cascade. In protected graphical mode open **A → KOs Browser** or type
**browser** or **/bin/browser.uelf** in the terminal. The three bundled pages now use HTML and
CSS instead of hard-coded text rows. Network and filesystem navigation
are still disabled; no scripting or resource fetches are enabled.

The flow algorithm separates normal-flow blocks and inline glyph
runs. Paragraphs, headings, lists and containers form vertical block
boxes with basic margins, padding, backgrounds and borders. Inline
text wraps to the available width; white space collapses and **br**
forces a break. Long words can break at glyph boundaries. Layout
builds a bounded list of paint commands; rasterization clips every
command to its enclosing horizontal bounds and the visible viewport.
Mouse hit-testing uses the same clipped glyph boxes (and the current
scroll offset), so a hidden link is not clickable. Tab brings a link
into view before Enter opens it.

Every paint command also names the innermost element it draws, so a click
lands on that element for the page's scripts (#167, `web_layout_hit_node`).
Form controls (`input`, `button`) are inline boxes: a field 20 characters
wide showing the end of its value (its placeholder muted when empty), a
button as wide as its text. A focused control gets a 2-pixel blue ring, and
a field its caret. `display:none` (and the `hidden` attribute, through the
page's DOM) leaves the element out.

**F6** toggles the content viewport between 274 and 184 pixels and
forces reflow. The Ring 3 window ABI does not report client-size
changes, so dragging the OS window border is not a reflow trigger.
The existing scroll controls and keyboard shortcuts remain available.

This is not a full implementation of the
[CSS visual formatting model](https://www.w3.org/TR/CSS2/visuren.html):
there is no flex/grid, margin collapsing, inline decoration model,
bidirectional text, font shaping or image loading. The existing
bitmap font and local image registry are described in [browser media](browser-media.md).
Unknown images still show alt text or a placeholder. The display list is capped at 3,072 commands
and document height at 32,760 pixels; a limit failure produces an error
instead of showing a partial document.

## Reproduce

    cc -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -no-pie -I kernel/include -I kernel/user kernel/user/web_dom.c kernel/user/web_utf8.c kernel/user/web_css.c kernel/user/web_layout.c kernel/user/web_font.c tools/tests/web_layout_test.c -o /tmp/kos-web-layout
    /tmp/kos-web-layout
    cmake -S . -B /tmp/kos-layout
    cmake --build /tmp/kos-layout --target ring3-browser-offline-test

The host test compares reference pixels exactly, including the border,
background, glyph, clipping and focused link. The QEMU test captures
the actual desktop framebuffer in protected mode, verifies reference
colors and border widths for both viewports, then scrolls and selects
a link near the bottom of the long guide. It also checks the existing
reload, cancellation, address policy, close, and browser relaunch.
