# Initial HTML tree for local KOs fixtures

Issue #161. This is a bounded semantic document tree for the offline
browser work, not a complete HTML engine or a content sanitizer. It is
currently exercised by a protected i386 ELF probe, not the browser UI.

## Parser choice

[Lexbor's maintained HTML module](https://lexbor.com/modules/html/) is
the candidate for general HTML: it provides a WHATWG tokenizer and tree
builder, including recovery rules this pilot deliberately omits.
[Its DOM module](https://lexbor.com/modules/dom/) uses separate pools
for nodes and strings. The current KOs document arena cannot reclaim or
resize individual allocations, so it is not a drop-in allocator for
those pools. A port must prove bounded allocation **during** parsing,
including reallocation/failure behavior, before consuming arbitrary
pages. Capping the copied result is too late. Keep the structure below
as the browser's narrow interface and replace the fixture parser with
a maintained implementation before enabling remote documents.

For now the small C tokenizer handles local fixtures without regexes,
libc allocation, or host imports. There is no new external dependency.

## Contract

- The caller supplies counted UTF-8 bytes and a separate document
  buffer. Malformed UTF-8 and embedded NUL are rejected; one leading BOM
  is skipped. Text and retained attributes preserve UTF-8. Numeric
  entities and **amp**, **lt**, **gt**, **quot**, **apos** and **nbsp**
  require semicolons. Unknown references remain text. This is not the
  full [HTML parsing algorithm](https://html.spec.whatwg.org/multipage/parsing.html).
- Nodes use 16-bit indices; zero is absent and node 1 is the root.
  Types include headings, paragraphs, containers, lists, links, images
  and inline text. **href**, **src**, **alt** and **title** are only
  strings; opening them is not a parser operation. The first duplicate
  attribute wins. Scripts, styles and other opaque blocks are not emitted.
  Inline handlers are never retained. The parser cannot fetch, execute,
  open a file, or update the display.
- Tag and attribute names are ASCII case-insensitive, comments are
  ignored, paragraph/list-item boundaries recover common omissions,
  and an unknown closing tag does not disturb the open stack. Unclosed
  comment, quoted tag, or opaque block discards its unfinished tail.
  **form**, **input** (void) and **button** (#167) are kept with **value**,
  **type**, **name** and, on inputs, **placeholder**; **label** is kept as
  inline text. They are drawn and edited, never sent. Markup for tables,
  templates and foreign namespaces has no browser-compatible semantics here. Do not feed this tree into a
  security-sensitive renderer or use its projected URLs as authorization.
- Caps: 12 KiB input, 192 nodes including the root, 24 open element
  levels, and 8 KiB for strings including terminators. Overflow returns
  a distinct error with an empty result, not a truncated document.

## Reproduce

From the repository root, the host corpus covers expected parent/sibling
relationships, valid and malformed markup, inert content and all bounds.
It also runs 12,000 deterministic tokenizer inputs and checks tree limits:

    cc -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -no-pie -I kernel/include kernel/user/web_dom.c kernel/user/web_utf8.c tools/tests/web_dom_test.c -o /tmp/kos-web-dom
    /tmp/kos-web-dom

With a built KOs ISO and seed disk:

    python3 tools/browser_dom_test.py /path/to/mykernel.iso /path/to/kos-seed.img

The test builds the same static i386 ELF twice, checks for unresolved
symbols, and runs on a disposable disk with no NIC in protected text
mode at 1 and 4 vCPU.

### Initial measurements

QEMU TCG, 256 MiB, straightforward 341-byte fixture, 22 nodes. One timed
batch of 1,000 parses per CPU configuration, measured inside KOs:

| vCPU | Guest time for 1,000 parses | Mean per parse |
| ---: | ---: | ---: |
| 1 | 69,129 µs | 69.1 µs |
| 4 | 90,098 µs | 90.1 µs |

The reusable document buffer takes **12,056 bytes**, and the static
probe ELF occupies **17,864 bytes** (including corpus and runtime).
These runs show the cost for this fixture only; they do not measure
HTML compatibility, rendering, tail latency, or SMP scaling.
