#ifndef KOS_WEB_ASSETS_H
#define KOS_WEB_ASSETS_H
#include "web_image.h"

/* Closed registry scoped to kos:/media. Never interprets a URL as a file
 * path. Preflight and decode happen lazily once per entry in the UI process. */
const struct web_image *web_asset_local(void *page_url, const char *source);

#endif
