#pragma once

#include <kos/user_syscall.h>

namespace kos::kernel::entropy {
using WordSource = bool (*)(void* state, uint32_t& word);

/* Already conditioned hardware seed words, not a software generator.
   Use bounded, all-or-nothing collection. */
int32_t Collect(uint8_t* out, uint32_t count, WordSource source, void* state);
void Wipe(void* data, uint32_t bytes);

/* Explicit boot policy. Never trust a VM's feature claim by default. */
enum class Policy : uint8_t { Off, PhysicalRdseed, HostedRdseed };
Policy ParsePolicy(const char* args);
bool CanSample(Policy policy, bool rdseed, bool hypervisor);
void Initialize(Policy policy);
int32_t ReadSeed(uint8_t* out, uint32_t count);
#ifdef KOS_ENTROPY_TEST
int32_t ReadTestFixture(uint8_t* out, uint32_t count, uint32_t scenario);
#endif
}
