#include <kernel/seed_entropy.hpp>
#include <cpuid.h>

namespace kos::kernel::entropy {
namespace {
Policy policy = Policy::Off;
uint32_t active = 0;

bool HardwareAllowed() {
    unsigned eax, ebx, ecx, edx;
    if (policy == Policy::Off || !__get_cpuid(1, &eax, &ebx, &ecx, &edx)) return false;
    const bool vm = (ecx & (1u << 31)) != 0;
    if (__get_cpuid_max(0, nullptr) < 7) return false;
    __cpuid_count(7, 0, eax, ebx, ecx, edx);
    return CanSample(policy, (ebx & (1u << 18)) != 0, vm);
}

bool HardwareWord(void*, uint32_t& word) {
    uint32_t candidate;
    bool ready;
    // CF reports availability. The register is not used if CF=0.
    asm volatile("rdseed %0" : "=r"(candidate), "=@ccc"(ready) : : "cc");
    if (ready) word = candidate;
    else asm volatile("pause");
    return ready;
}
}

void Initialize(Policy selected) { policy = selected; }

int32_t ReadSeed(uint8_t* out, uint32_t count) {
    if (!out || !count || count > KOS_SC_ENTROPY_MAX) return KOS_SC_E_ARGUMENT;
    if (!HardwareAllowed()) return KOS_SC_E_UNAVAILABLE;
    if (__atomic_exchange_n(&active, 1u, __ATOMIC_ACQUIRE)) return KOS_SC_E_AGAIN;
    const int32_t result = Collect(out, count, HardwareWord, nullptr);
    __atomic_store_n(&active, 0u, __ATOMIC_RELEASE);
    return result;
}

#ifdef KOS_ENTROPY_TEST
namespace {
struct Pattern { unsigned words; bool exhaust; };
bool FixtureWord(void* state, uint32_t& out) {
    auto& p = *static_cast<Pattern*>(state);
    if (p.exhaust && p.words) return false;
    out = 0x44332211u + p.words++;
    return true;
}
}
int32_t ReadTestFixture(uint8_t* out, uint32_t count, uint32_t scenario) {
    if (scenario != 1 && scenario != 2) return KOS_SC_E_ARGUMENT;
    Pattern pattern{0, scenario == 2};
    return Collect(out, count, FixtureWord, &pattern);
}
#endif
}
