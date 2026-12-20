# Browser URL and navigation policy

Issue #155, following the [i386 browser architecture](browser-architecture.md).
This is a freestanding Ring 3 component, not a network request or filesystem API.
It uses a documented subset of [RFC 3986](https://www.rfc-editor.org/rfc/rfc3986)
and the scheme/host/effective-port origin tuple of
[RFC 6454](https://www.rfc-editor.org/rfc/rfc6454); it is not a WHATWG-compatible parser.

- Supported inputs: absolute HTTP(S) URLs, relative and network-path
  references resolved against a parsed base, and authority-free internal
  pages such as **kos:/guide**. Internal paths identify bundled pages, never
  paths in FAT or in a user's home. The UI must resolve them by a fixed
  page registry, not by opening files. Internal pages have no shared origin.
- ASCII DNS names are lowercased and a trailing DNS dot removed. IPv4 must be
  four decimal octets without leading zeros. Explicit ports are 1–65535;
  defaults are 80 and 443. Unicode and punycode IDNs are unsupported. Also
  excluded: IPv6, credentials, file/data/javascript and unknown schemes,
  raw whitespace, backslashes, and empty path segments other than the root
  or a single trailing slash. Invalid escapes and escapes representing
  path structure are rejected. No downstream component may decode and
  reinterpret the authority or path; resolution occurs on parsed fields.
- Parse results separate fragment and query, including empty vs absent.
  Use only path and optional query as a request target, never the fragment.
  Use the normalized scheme, host and effective port for origin checks and
  connection configuration. No heap is required. The maximum input length
  is 1200 bytes; component limits are defined by **web_url.h**.
- A user action at the address bar may choose an internal or remote page.
  Document links never cross the internal/remote boundary. HTTPS documents
  cannot link to or fetch HTTP. Remote top-level navigation may move to
  another origin, but obtains only that destination's origin. Subresources
  stay on the initiating document's origin; internal assets are bundled.
- Allow at most five HTTP redirects. Reparse and authorize each hop before
  connecting. No HTTPS-to-HTTP fallback or redirect to an internal resource.
  For subresource redirects keep the first document as the initiator and
  the current hop as the previous URL. For direct address-bar requests,
  carry the first requested URL as the initiator through any redirects.
  Network policy and TLS certificate verification remain separate and
  network navigation is not yet enabled. This is not a private-address filter.

Run the host matrix from the repository root:

    cc -std=c99 -Wall -Wextra -Werror -pedantic -I kernel/user kernel/user/web_url.c tools/tests/web_url_test.c -o /tmp/kos-web-url-test
    /tmp/kos-web-url-test
