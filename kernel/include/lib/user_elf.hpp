#pragma once
#include <common/types.hpp>
#include <process/user_process.hpp>

namespace kos::lib {
    using kos::common::uint8_t;
    using kos::common::uint32_t;

    enum class UserElfResult {
        Ok,
        InvalidArguments,
        InvalidImage,
        UnsupportedImage,
        NoMemory,
        Busy,
    };

    // An inactive, uniquely owned directory. Neither Prepare nor Start
    // calls the legacy loader. The caller passes a stable kernel buffer
    // (its ELF contents are untrusted) and a kernel-owned argv snapshot.
    class UserElf {
    public:
        static constexpr uint32_t kMaxImageBytes = KOS_KCC_USER_IMAGE_MAX;
        static constexpr uint32_t kStackBytes = 64 * 1024;
        static constexpr uint32_t kMaxArgs = 16;
        static constexpr uint32_t kMaxArgBytes = 128; // includes each NUL

        static bool HasKccMarker(const uint8_t* image, uint32_t size);
        static UserElfResult Validate(const uint8_t* image, uint32_t size);
        UserElf() = default;
        ~UserElf();
        UserElf(const UserElf&) = delete;
        UserElf& operator=(const UserElf&) = delete;

        UserElfResult Prepare(const uint8_t* image, uint32_t size,
                              uint32_t argc, const char* const* argv);
        // On success transfers the directory to the scheduler and returns
        // a task ID. On failure it remains owned and can be retried/freed.
        // cpu: the one CPU the program is pinned to (#107), always stated (#321)
        uint32_t Start(const char* name, bool grant_console, uint32_t cpu,
                       const process::UserProcessContext* context = nullptr);
        uint32_t Directory() const { return pd_; }
        uint32_t Entry() const { return entry_; }
        uint32_t StackPointer() const { return sp_; }

    private:
        uint32_t pd_ = 0;
        uint32_t entry_ = 0;
        uint32_t sp_ = 0;
    };
}
