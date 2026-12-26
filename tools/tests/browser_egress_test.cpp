// KOs Browser's egress policy (#171, #172): ports 80 and 443 of public
// addresses through the gateway, never the local network. Built twice: as
// the normal image, and with -DKOS_WEB_FETCH_LAB, where the two QEMU fixture
// origins of tools/browser_fetch_test.py (10.0.2.100 and .101, port 80)
// are let through, and nothing else.
#include <cstdio>
#include <net/web_egress.hpp>

using namespace kos::net;

static int failures;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

constexpr uint32_t ip(unsigned a, unsigned b, unsigned c, unsigned d) { return a << 24 | b << 16 | c << 8 | d; }

int main() {
    const uint32_t local = ip(10, 0, 2, 15), mask = 0xffffff00u, gateway = ip(10, 0, 2, 2);
    CHECK(BrowserEndpoint(ip(93, 184, 215, 14), 443, local, mask, gateway));
    CHECK(BrowserEndpoint(ip(93, 184, 215, 14), 80, local, mask, gateway));
    CHECK(!BrowserEndpoint(ip(93, 184, 215, 14), 8443, local, mask, gateway));
    CHECK(!BrowserEndpoint(gateway, 80, local, mask, gateway));
    CHECK(!BrowserEndpoint(ip(192, 168, 1, 1), 80, local, mask, gateway));
    CHECK(!BrowserEndpoint(ip(127, 0, 0, 1), 80, local, mask, gateway));
    CHECK(!BrowserEndpoint(ip(93, 184, 215, 14), 443, local, mask, 0));
    // The fixture origins: only in the lab build, only port 80, only on link
    const bool lab =
#ifdef KOS_WEB_FETCH_LAB
        true;
#else
        false;
#endif
    CHECK(BrowserEndpoint(ip(10, 0, 2, 100), 80, local, mask, gateway) == lab);
    CHECK(BrowserEndpoint(ip(10, 0, 2, 101), 80, local, mask, gateway) == lab);
    CHECK(!BrowserEndpoint(ip(10, 0, 2, 100), 443, local, mask, gateway));
    CHECK(!BrowserEndpoint(ip(10, 0, 2, 102), 80, local, mask, gateway));
    CHECK(!BrowserEndpoint(ip(10, 0, 2, 100), 80, ip(192, 168, 7, 15), mask, ip(192, 168, 7, 1)));
    CHECK(!BrowserEndpoint(ip(10, 0, 2, 100), 80, ip(10, 0, 2, 100), mask, gateway));
    if (!failures) std::printf("browser egress (%s): PASS\n", lab ? "fetch lab" : "normal image");
    return failures != 0;
}
