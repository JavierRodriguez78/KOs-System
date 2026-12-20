#include "web_url.h"
#include "web_assets.h"
#include "web_media_fixtures.h"
#include <lib/libc/string.h>

struct Entry { const char *path; const uint8_t *input; uint32_t bytes; };
static const struct Entry images[] = {
    {"/assets/band.png", web_fixture_png, sizeof(web_fixture_png)},
    {"/assets/band.jpg", web_fixture_jpeg, sizeof(web_fixture_jpeg)},
    {"/assets/invalid.png", web_fixture_invalid, sizeof(web_fixture_invalid)},
    {"/assets/huge.png", web_fixture_huge, sizeof(web_fixture_huge)}
};
static struct web_image decoded[2];
static signed char state[sizeof(images) / sizeof(*images)];

const struct web_image *web_asset_local(void *page_url, const char *source) {
    const char *page = page_url;
    struct web_url from, target;
    if (!page || !source || web_url_parse(page, strlen(page), 0, &from) != WEB_URL_OK ||
        from.scheme != WEB_URL_KOS || strcmp(from.path, "/media") ||
        web_url_parse(source, strlen(source), &from, &target) != WEB_URL_OK ||
        web_url_check(WEB_URL_LINK, &from, 0, &target, 0) != WEB_URL_OK ||
        target.scheme != WEB_URL_KOS || target.has_fragment || target.has_query)
        return 0;

    /* WEB_URL_RESOURCE denies generic internal fetches. This is only an
     * exact lookup of trusted compiled bytes in this specific document. */
    for (unsigned i = 0; i < sizeof(images) / sizeof(*images); ++i) {
        if (strcmp(target.path, images[i].path)) continue;
        if (!state[i]) {
            if (i < sizeof(decoded) / sizeof(*decoded))
                state[i] = web_image_decode(images[i].input, images[i].bytes, &decoded[i]) ? 1 : -1;
            else {
                /* Failure fixtures are deliberately excluded from the cache. */
                static struct web_image scratch;
                (void)web_image_decode(images[i].input, images[i].bytes, &scratch);
                state[i] = -1;
            }
        }
        return state[i] > 0 && i < sizeof(decoded) / sizeof(*decoded) ? &decoded[i] : 0;
    }
    return 0;
}
