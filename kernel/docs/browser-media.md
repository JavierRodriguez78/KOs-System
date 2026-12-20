# Unicode and image fixtures in KOs Browser

In the protected graphical desktop open **A → KOs Browser**, then click
**Texto e imagenes** or enter **kos:/media**. The page shows Spanish
accents, two text sizes, a PNG with alpha, and a JPEG. A corrupt image,
an oversize image and an absent image render their own alt text; the
rest of the document and its links remain usable.

Text keeps Unicode scalar values through layout. The rendering font
covers ASCII, Latin-1 (including **ñ**, **ü** and Spanish accents), and
the euro glyph. Other scalars use a visible replacement box. Combining
marks are not normalized, and bidirectional shaping, additional
typefaces, and complex writing systems are not implemented. See
[font and decoder provenance](../user/web_vendor/README.md).

The Ring 3 browser decodes only files compiled into the **kos:/media**
registry. It resolves every image URL through the existing [URL
policy](browser-url-policy.md) and checks the exact registered path;
it rejects remote schemes, filesystem paths, queries, fragments and
requests from other documents. The decoder uses a 256 KiB reusable
scratch arena, accepts at most 24 KiB of input per image, and rejects
dimensions above 128×96 before decoding. It checks PNG chunks including
CRC and requires the JPEG end marker. The successful cache holds at
most two images. The painter clips images, preserves their aspect ratio
when narrowing, and blends straight alpha against the page. These are
bounds for the offline prototype, not a review for use with untrusted
network images. GIF, SVG, WebP and video are not included.

Host checks:

    cc -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -no-pie -I kernel/include -I kernel/user kernel/user/web_dom.c kernel/user/web_utf8.c kernel/user/web_css.c kernel/user/web_layout.c kernel/user/web_font.c kernel/user/web_url.c kernel/user/web_assets.c kernel/user/web_image.c tools/tests/web_media_test.c -o /tmp/kos-web-media
    /tmp/kos-web-media

QEMU and the real desktop framebuffer:

    cmake -S . -B /tmp/kos-browser
    cmake --build /tmp/kos-browser --target ring3-browser-offline-test

The test looks for a precomposed accented glyph, both media colors
on the same visible page, and the three error alternatives before
continuing the existing navigation and clean-close checks.
