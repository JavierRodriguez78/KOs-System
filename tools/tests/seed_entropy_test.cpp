#include <cassert>
#include <cstdio>
#include <kernel/seed_entropy.hpp>

using namespace kos::kernel::entropy;

struct Source { unsigned calls = 0, failures = 0, words = 0, quota = 99; };
static bool word(void* state, uint32_t& result) {
    auto& s = *static_cast<Source*>(state);
    ++s.calls;
    if (s.failures) { --s.failures; result = 0xbad; return false; }
    if (s.words >= s.quota) { result = 0xbad; return false; }
    result = 0x44332211u + s.words++;
    return true;
}

int main() {
    assert(ParsePolicy(nullptr) == Policy::Off);
    assert(ParsePolicy("root xentropy=rdseed") == Policy::Off);
    assert(ParsePolicy("boot entropy=rdseed log=debug") == Policy::PhysicalRdseed);
    assert(ParsePolicy("entropy=rdseed-vm") == Policy::HostedRdseed);
    assert(ParsePolicy("entropy=rdseed entropy=rdseed") == Policy::Off);
    assert(ParsePolicy("entropy=rdseed-ext") == Policy::Off);
    assert(!CanSample(Policy::Off, true, false));
    assert(!CanSample(Policy::PhysicalRdseed, true, true));
    assert(!CanSample(Policy::HostedRdseed, true, false));
    assert(!CanSample(Policy::PhysicalRdseed, false, false));
    assert(CanSample(Policy::PhysicalRdseed, true, false));
    assert(CanSample(Policy::HostedRdseed, true, true));

    uint8_t seed[65];
    for (auto& b : seed) b = 0x5a;
    assert(Collect(seed, sizeof(seed), word, nullptr) == KOS_SC_E_ARGUMENT);
    assert(Collect(seed, 0, word, nullptr) == KOS_SC_E_ARGUMENT);
    assert(Collect(seed, 7, nullptr, nullptr) == KOS_SC_E_UNAVAILABLE);
    for (auto b : seed) assert(b == 0x5a);
    Source short_supply{0, 0, 0, 1};
    assert(Collect(seed, 7, word, &short_supply) == KOS_SC_E_AGAIN);
    assert(short_supply.calls == 17);
    for (auto b : seed) assert(b == 0x5a);
    Source transient{0, 15, 0, 99};
    assert(Collect(seed, 7, word, &transient) == KOS_SC_OK);
    assert(transient.calls == 17);
    assert(seed[0] == 0x11 && seed[4] == 0x12 && seed[6] == 0x33 && seed[7] == 0x5a);
    assert(Collect(seed, KOS_SC_ENTROPY_MAX, word, &transient) == KOS_SC_OK);
    assert(seed[64] == 0x5a);
    Wipe(seed, sizeof(seed));
    for (auto b : seed) assert(b == 0);
    std::puts("Entropy source policy, retries, atomic output and wiping: PASS");
}
