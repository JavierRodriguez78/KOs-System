#include <kernel/seed_entropy.hpp>

namespace kos::kernel::entropy {
namespace {
constexpr unsigned kAttemptsPerWord = 16;
bool Space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }
bool Equal(const char* first, const char* end, const char* value) {
    for (; first != end && *value; ++first, ++value)
        if (*first != *value) return false;
    return first == end && !*value;
}
}
void Wipe(void* data, uint32_t bytes) {
    auto* p = static_cast<volatile uint8_t*>(data);
    while (bytes--) *p++ = 0;
}
Policy ParsePolicy(const char* args) {
    if (!args) return Policy::Off;
    Policy result = Policy::Off;
    bool seen = false;
    constexpr char key[] = "entropy=";
    while (*args) {
        while (Space(*args)) ++args;
        const char* first = args;
        while (*args && !Space(*args)) ++args;
        unsigned i = 0;
        while (first != args && key[i] && *first == key[i]) { ++i; ++first; }
        if (key[i]) continue;
        if (seen) return Policy::Off;
        seen = true;
        if (Equal(first, args, "rdseed")) result = Policy::PhysicalRdseed;
        else if (Equal(first, args, "rdseed-vm")) result = Policy::HostedRdseed;
        else return Policy::Off;
    }
    return result;
}
bool CanSample(Policy policy, bool rdseed, bool hypervisor) {
    return rdseed && (hypervisor ? policy == Policy::HostedRdseed : policy == Policy::PhysicalRdseed);
}

int32_t Collect(uint8_t* out, uint32_t count, WordSource source, void* state) {
    if (!out || count == 0 || count > KOS_SC_ENTROPY_MAX) return KOS_SC_E_ARGUMENT;
    if (!source) return KOS_SC_E_UNAVAILABLE;
    uint8_t staged[KOS_SC_ENTROPY_MAX]{};
    uint32_t word = 0;
    for (uint32_t i = 0; i < count;) {
        bool ready = false;
        for (unsigned attempt = 0; attempt < kAttemptsPerWord; ++attempt) {
            if (source(state, word)) { ready = true; break; }
        }
        if (!ready) {
            Wipe(&word, sizeof(word));
            Wipe(staged, sizeof(staged));
            return KOS_SC_E_AGAIN;
        }
        const unsigned n = count - i >= 4 ? 4 : count - i;
        for (unsigned j = 0; j < n; ++j) staged[i++] = static_cast<uint8_t>(word >> (8u*j));
        Wipe(&word, sizeof(word));
    }
    for (uint32_t i = 0; i < count; ++i) out[i] = staged[i];
    Wipe(staged, sizeof(staged));
    return KOS_SC_OK;
}
}
