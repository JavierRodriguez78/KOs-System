# CSS cascade for local KOs browser documents

Issue #163 supplies computed styles for a local [DOM](browser-dom.md).
It does not lay out or paint boxes, load fonts or images, fetch stylesheets,
or apply styles to the browser window yet. The caller passes the browser
stylesheet and a trusted local author stylesheet explicitly; the DOM
retains **id**, **class** and **style** attributes. In-document style blocks
are still inert at this stage. No CSS rule can trigger I/O.

This is a subset of [CSS Cascade](https://www.w3.org/TR/css-cascade-5/)
and [Selectors](https://www.w3.org/TR/selectors-4/), not a full CSS engine.

| Selector | Example | Notes |
| --- | --- | --- |
| Type and universal | **h1**, **\*** | Applies to elements, not document or text nodes. Type names are ASCII case-insensitive. |
| Class and ID | **.note**, **#intro** | Case-sensitive ASCII identifiers, up to 48 characters; HTML class attributes split on ASCII whitespace. |
| Compound | **p#intro.note.wide** | One type/universal, one ID and up to three classes in each compound. |
| Descendant | **section .lead a** | Up to four compounds; search ancestors, not just the parent. |
| List | **h1, h2, .note** | Each selector of the list applies with its own specificity (#174). |

Unsupported selectors include pseudo-classes, attribute selectors, escaped
identifiers and explicit child/sibling combinators. An unsupported selector
is skipped. In a list only that selector is skipped, and the others still
apply. CSS would drop the whole rule there. KOs keeps what it can draw. HTML kinds
outside the local DOM's element vocabulary cannot be selected.

| Properties | Values | Initial |
| --- | --- | --- |
| **color** | Named palette, three/six-digit hex and **currentColor** | Black |
| **background-color** | Same palette and hex, **transparent**, **currentColor** | Transparent |
| **font-size** | Integer 1–512 px | 16 px |
| **font-weight** | **normal**, **bold**, or 100–900 in steps of 100 | 400 |
| **font-family** | **sans-serif**, **serif**, **monospace** | sans-serif |
| **margin**, **padding** | One nonnegative integer 0–512 px for all sides | 0 |
| **border-width** | One nonnegative integer 0–512 px for all sides | 0 |
| **border-color** | Named palette, hex, **transparent**, **currentColor** | Computed text color |
| **display** | **none** hides the element and what it holds; **block**, **inline**, **inline-block**, **flex**, **grid** and the like change nothing (#167) | shown |

The palette is black, white, red, green, blue, yellow, gray/grey, and navy.
Unitless zero is accepted for spacing and border width. This version
does not support shorthand lists, negative or fractional sizes, percentages,
relative units, CSS variables, gradients, other **display** layouts, **position**,
flex/grid, border styles, font files, at-rules, or animation.

Normal precedence is browser sheet → author sheet → inline style;
important declarations outrank normal ones. Within important declarations
the browser origin wins over author, and author inline wins over the
author sheet. Within a tier, specificity is compared by ID count,
class count, and type count; later declarations win ties. Text color
and font properties inherit. Other properties start from initial values
unless explicitly inherited; **inherit**, **initial**, and **unset** are
supported. Text nodes inherit the same text styles as their parent.

Unknown or invalid declarations are skipped without overwriting an earlier
valid value. Comments outside quotes act as whitespace. An unfinished
trailing rule is ignored. Caps: 8 KiB per sheet, 128 rule blocks, 1024
declarations per document, and fixed per-node storage. Crossing a budget
returns an error and invalidates the style result. The HTML DOM node layout
now also stores three attribute offsets, so its original size measurement
in the DOM note is historical.

From the repository root:

    cc -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -no-pie -I kernel/include kernel/user/web_css.c kernel/user/web_dom.c kernel/user/web_utf8.c tools/tests/web_css_test.c -o /tmp/kos-web-css
    /tmp/kos-web-css
    python3 tools/browser_css_test.py /path/to/mykernel.iso /path/to/kos-seed.img

The host corpus covers selector specificity and order, origin precedence,
inheritance, invalid and unknown input, and budget boundaries. The same
corpus runs as a freestanding ELF32 in protected KOs with QEMU and no NIC.
