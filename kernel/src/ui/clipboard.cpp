#include <ui/clipboard.hpp>
#include <services/user_service.hpp>
#include <services/service_manager.hpp>
#include <arch/x86/hardware/cpu/smp.hpp>

namespace kos::ui::clipboard {
namespace {
// Copied from the window manager, pasted from the keyboard interrupt.
Store s_store;
kos::arch::x86::smp::SpinLock s_lock;

uint32_t CurrentUid() {
    const auto* users = kos::services::GetUserService();
    const auto* user = users ? users->CurrentUser() : nullptr;
    return user ? user->uid : kNoOwner;
}
}  // namespace

bool Copy(const char* text, uint32_t length, bool sensitive) {
    const uint32_t uid = CurrentUid();
    const uint32_t now = kos::services::ServiceManager::UptimeMs();
    const uint32_t flags = kos::arch::x86::smp::SpinLockIrqSave(s_lock);
    const uint32_t kept = s_store.Set(text, length, uid, sensitive, now);
    kos::arch::x86::smp::SpinUnlockIrqRestore(s_lock, flags);
    return kept != 0 || (uid != kNoOwner && !length);
}

uint32_t Paste(char* out, uint32_t cap) {
    const uint32_t uid = CurrentUid();
    const uint32_t now = kos::services::ServiceManager::UptimeMs();
    const uint32_t flags = kos::arch::x86::smp::SpinLockIrqSave(s_lock);
    const uint32_t n = s_store.Get(out, cap, uid, now);
    kos::arch::x86::smp::SpinUnlockIrqRestore(s_lock, flags);
    return n;
}

void Clear() {
    const uint32_t flags = kos::arch::x86::smp::SpinLockIrqSave(s_lock);
    s_store.Wipe();
    kos::arch::x86::smp::SpinUnlockIrqRestore(s_lock, flags);
}

}  // namespace kos::ui::clipboard
