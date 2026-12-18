#include <fs/filesystem.hpp>
#include <console/shell.hpp>
#include <lib/string.hpp>
#include <process/scheduler.hpp>


using namespace kos::fs;
using namespace kos::console;
using namespace kos::lib;

namespace kos{
    namespace fs{
        bool Filesystem::Exists(const int8_t* path) {
            // Simple implementation: only check for root directory
            if (String::strcmp(path, "/bin/", 5) == 0) {
                const int8_t* cmd = path + 5;
                return CommandRegistry::Find(cmd) != nullptr;
            }
            return false;
        };

        void* Filesystem::GetCommandEntry(const int8_t* path) {
            if (String::strcmp(path, "/bin/", 5) == 0) {
                const int8_t* cmd = path + 5;
                return (void*)CommandRegistry::Find(cmd);
            }
            return nullptr;
        };
    }

    // Stub for WriteFile in base Filesystem (does nothing)
    int32_t Filesystem::WriteFile(const int8_t* path, const uint8_t* data, uint32_t len) {
        (void)path;
        (void)data;
        (void)len;
        return -1;
    }
}

namespace kos { namespace fs { Filesystem* g_fs_ptr = nullptr; } }

// ---- LockedFilesystem
namespace {
    volatile uint32_t s_fs_owner = 0;   // thread id holding the lock, 0 = free
    uint32_t s_fs_depth = 0;

    inline bool cas(volatile uint32_t* p, uint32_t expect, uint32_t want) {
        uint32_t prev;
        asm volatile("lock cmpxchgl %2, %1" : "=a"(prev), "+m"(*p) : "r"(want), "0"(expect) : "memory", "cc");
        return prev == expect;
    }

    uint32_t fs_me() {
        auto* sch = kos::process::g_scheduler;
        auto* t = sch ? sch->GetCurrentTask() : nullptr;
        return t ? t->task_id : 0xFFFFFFFFu;    // before threads: the boot code
    }

    void fs_lock() {
        const uint32_t me = fs_me();
        if (s_fs_owner == me) { ++s_fs_depth; return; }
        for (uint32_t spins = 0;; ++spins) {
            if (cas(&s_fs_owner, 0u, me)) { s_fs_depth = 1; return; }
            // A thread ended while it held the lock (process monitor) gives it up
            const uint32_t holder = s_fs_owner;
            auto* sch = kos::process::g_scheduler;
            if (holder && holder != 0xFFFFFFFFu && sch && (spins & 15) == 15 && !sch->IsAlive(holder))
                cas(&s_fs_owner, holder, 0u);
            if (sch && sch->IsSchedulingEnabled()) {
                if (spins < 8) kos::process::SchedulerAPI::YieldThread();
                else kos::process::SchedulerAPI::SleepThread(1);
            } else {
                asm volatile("pause");
            }
        }
    }

    void fs_unlock() {
        if (s_fs_owner != fs_me()) return;
        if (--s_fs_depth == 0) __sync_lock_release(&s_fs_owner);
    }

    struct FsGuard {
        FsGuard() { fs_lock(); }
        ~FsGuard() { fs_unlock(); }
    };

    kos::fs::LockedFilesystem s_locked_fs;
    kos::fs::Filesystem* s_inner_fs = nullptr;
}

namespace kos { namespace fs {
    void SetMountedFilesystem(Filesystem* fs) {
        FsGuard g;
        s_inner_fs = fs;
        s_locked_fs.SetInner(fs);
        g_fs_ptr = fs ? &s_locked_fs : nullptr;
    }

    int32_t WithMountedFilesystem(int32_t (*work)(Filesystem&, void*), void* context) {
        FsGuard g;
        return s_inner_fs && work ? work(*s_inner_fs, context) : -1;
    }

    bool TryWithMountedFilesystem(int32_t (*work)(Filesystem&, void*), void* context,
                                  int32_t& result) {
        const auto me = fs_me();
        if (!cas(&s_fs_owner, 0u, me)) return false;
        s_fs_depth = 1;
        result = s_inner_fs && work ? work(*s_inner_fs, context) : -5;
        fs_unlock();
        return true;
    }

    bool LockedFilesystem::Mount() { FsGuard g; return inner_ && inner_->Mount(); }
    void LockedFilesystem::ListRoot() { FsGuard g; if (inner_) inner_->ListRoot(); }
    void LockedFilesystem::DebugInfo() { FsGuard g; if (inner_) inner_->DebugInfo(); }
    void LockedFilesystem::ListDir(const int8_t* path) { FsGuard g; if (inner_) inner_->ListDir(path); }
    bool LockedFilesystem::DirExists(const int8_t* path) { FsGuard g; return inner_ && inner_->DirExists(path); }
    int32_t LockedFilesystem::ReadFile(const int8_t* path, uint8_t* outBuf, uint32_t maxLen) {
        FsGuard g; return inner_ ? inner_->ReadFile(path, outBuf, maxLen) : -1;
    }
    int32_t LockedFilesystem::ReadAt(const int8_t* path, uint32_t offset, uint8_t* outBuf, uint32_t len, uint32_t* size) {
        FsGuard g; return inner_ ? inner_->ReadAt(path, offset, outBuf, len, size) : -1;
    }
    int32_t LockedFilesystem::WriteFile(const int8_t* path, const uint8_t* data, uint32_t len) {
        FsGuard g; return inner_ ? inner_->WriteFile(path, data, len) : -1;
    }
    int32_t LockedFilesystem::WriteFileMode(const int8_t* path, const uint8_t* data, uint32_t len, bool append) {
        FsGuard g; return inner_ ? inner_->WriteFileMode(path,data,len,append) : -1;
    }
    int32_t LockedFilesystem::Mkdir(const int8_t* path, int32_t parents) {
        FsGuard g; return inner_ ? inner_->Mkdir(path, parents) : -1;
    }
    int32_t LockedFilesystem::Rename(const int8_t* src, const int8_t* dst) {
        FsGuard g; return inner_ ? inner_->Rename(src, dst) : -1;
    }
    int32_t LockedFilesystem::Remove(const int8_t* path) {
        FsGuard g; return inner_ ? inner_->Remove(path) : -1;
    }
    int32_t LockedFilesystem::EnumDirV2(const int8_t* path, DirEnumCallbackV2 callback, void* userdata) {
        FsGuard g; return inner_ ? inner_->EnumDirV2(path, callback, userdata) : -1;
    }

    int32_t LockedFilesystem::EnumDir(const int8_t* path, DirEnumCallback callback, void* userdata) {
        FsGuard g; return inner_ ? inner_->EnumDir(path, callback, userdata) : -1;
    }
}}