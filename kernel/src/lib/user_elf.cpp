#include <lib/user_elf.hpp>
#include <memory/paging.hpp>
#include <process/scheduler.hpp>

namespace kos::lib {
namespace {
    using kos::memory::AddressSpace;
    constexpr uint32_t kPageSize = PAGE_SIZE;
    constexpr uint32_t kPageMask = ~(kPageSize - 1);
    constexpr uint32_t kStackEnd = AddressSpace::kProgramEnd;
    constexpr uint32_t kStackBottom = kStackEnd - UserElf::kStackBytes;
    constexpr uint32_t kStackGuard = kStackBottom - kPageSize;
    // the whole window below the stack guard may be loaded
    constexpr uint32_t kMaxLoadPages = KOS_USER_MEMORY_MAX / PAGE_SIZE;
    constexpr uint32_t kMaxHeaders = 32;
    constexpr uint32_t kHeaderSize = 52;
    constexpr uint32_t kProgramHeaderSize = 32;

    // Read little endian from bytes; do not make typed ELF pointers into
    // a supplied buffer or trust its alignment.
    uint32_t U16(const uint8_t* p) { return uint32_t(p[0]) | (uint32_t(p[1]) << 8); }
    uint32_t U32(const uint8_t* p) { return U16(p) | (U16(p + 2) << 16); }
    void Put32(uint8_t* p, uint32_t v) {
        for (unsigned i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
    }

    struct Segment {
        uint32_t offset, va, filesz, first, end, flags;
    };

    UserElfResult ReadPlan(const uint8_t* data, uint32_t size, Segment* out,
                           uint32_t& count, uint32_t& entry) {
        if (!data || size < kHeaderSize || size > UserElf::kMaxImageBytes)
            return UserElfResult::InvalidImage;
        if (data[0] != 0x7F || data[1] != 'E' || data[2] != 'L' || data[3] != 'F')
            return UserElfResult::InvalidImage;
        // ELF32, little endian, v1, generic or Linux OSABI (static
        // freestanding image only; no Linux syscall compatibility).
        if (data[4] != 1 || data[5] != 1 || data[6] != 1 ||
            (data[7] != 0 && data[7] != 3) || data[8] != 0 ||
            U16(data + 16) != 2 || U16(data + 18) != 3 ||
            U32(data + 20) != 1 || (U32(data + 36) != 0 && U32(data + 36) != KOS_KCC_USER_ELF_FLAGS))
            return UserElfResult::UnsupportedImage;
        const auto phoff = U32(data + 28);
        const auto phnum = U16(data + 44);
        if (U16(data + 40) != kHeaderSize || U16(data + 42) != kProgramHeaderSize ||
            !phnum || phnum > kMaxHeaders || phoff < kHeaderSize || phoff > size ||
            phnum > (size - phoff) / kProgramHeaderSize)
            return UserElfResult::InvalidImage;

        entry = U32(data + 24);
        bool has_entry = false, has_stack = false;
        uint32_t load_pages = 0;
        count = 0;
        for (uint32_t i = 0; i < phnum; ++i) {
            const auto* ph = data + phoff + i * kProgramHeaderSize;
            const auto type = U32(ph);
            const auto flags = U32(ph + 24);
            if (type == 0) continue; // PT_NULL
            if (type == 0x6474E551u) { // PT_GNU_STACK, metadata only
                if (has_stack || (flags & ~6u)) return UserElfResult::UnsupportedImage;
                has_stack = true;
                continue;
            }
            if (type != 1) return UserElfResult::UnsupportedImage; // includes INTERP/DYNAMIC/TLS
            if ((flags & ~7u) || !(flags & 4u) || (flags & 3u) == 3u)
                return UserElfResult::UnsupportedImage; // unreadable, unknown, or W+X

            const auto off = U32(ph + 4), va = U32(ph + 8);
            const auto filesz = U32(ph + 16), memsz = U32(ph + 20), align = U32(ph + 28);
            if (!memsz || filesz > memsz || off > size || filesz > size - off ||
                va < AddressSpace::kProgramBase || va >= kStackGuard || memsz > kStackGuard - va ||
                ((off ^ va) & (kPageSize - 1)) ||
                (align > 1 && ((align & (align - 1)) || ((off ^ va) & (align - 1)))))
                return UserElfResult::InvalidImage;

            const auto first = va & kPageMask;
            const auto end = (va + memsz + kPageSize - 1) & kPageMask;
            const auto pages = (end - first) / kPageSize;
            if (pages > kMaxLoadPages - load_pages) return UserElfResult::UnsupportedImage;
            for (uint32_t j = 0; j < count; ++j)
                if (first < out[j].end && out[j].first < end) return UserElfResult::InvalidImage;
            load_pages += pages;
            out[count++] = {off, va, filesz, first, end, flags};
            if ((flags & 1) && entry >= va && entry - va < filesz) has_entry = true;
        }
        return count && has_entry ? UserElfResult::Ok : UserElfResult::InvalidImage;
    }

    bool BuildStack(uint8_t* page, uint32_t argc, const char* const* argv, uint32_t& sp) {
        if (argc > UserElf::kMaxArgs || (argc && !argv)) return false;
        uint32_t cursor = kPageSize;
        uint32_t pointers[UserElf::kMaxArgs];
        for (uint32_t i = argc; i > 0; --i) {
            const char* arg = argv[i - 1];
            if (!arg) return false;
            uint32_t len = 0;
            while (len < UserElf::kMaxArgBytes && arg[len]) ++len;
            if (len == UserElf::kMaxArgBytes || len + 1 > cursor) return false;
            cursor -= len + 1;
            for (uint32_t j = 0; j <= len; ++j) page[cursor + j] = static_cast<uint8_t>(arg[j]);
            pointers[i - 1] = kStackEnd - kPageSize + cursor;
        }
        // argc, argv[], NULL, empty envp, AT_NULL and value. No kernel
        // return address and no pointers to kernel argument storage.
        const uint32_t words = (argc + 5) * 4;
        if (cursor < words) return false;
        cursor = (cursor - words) & ~15u;
        Put32(page + cursor, argc);
        for (uint32_t i = 0; i < argc; ++i) Put32(page + cursor + (i + 1) * 4, pointers[i]);
        sp = kStackEnd - kPageSize + cursor;
        return true;
    }

    bool Populate(uint32_t pd, const uint8_t* image, const Segment* segments, uint32_t count,
                  const uint8_t* stack_page) {
        for (uint32_t i = 0; i < count; ++i) {
            const auto& s = segments[i];
            if (!AddressSpace::MapUserPages(pd, s.first, (s.end - s.first) / kPageSize, s.flags & 2u))
                return false;
            // Allocate zeroed pages with final permissions; initialize via
            // their supervisor aliases without opening writable user text.
            for (uint32_t done = 0; done < s.filesz;) {
                const auto va = s.va + done;
                const auto offset = va & (kPageSize - 1);
                const auto space = kPageSize - offset;
                const auto remaining = s.filesz - done;
                const auto n = remaining < space ? remaining : space;
                if (!AddressSpace::InitializeUserPage(pd, va & kPageMask, image + s.offset + done, n, offset))
                    return false;
                done += n;
            }
        }
        return AddressSpace::MapUserPages(pd, kStackBottom, UserElf::kStackBytes / kPageSize, true)
            && AddressSpace::InitializeUserPage(pd, kStackEnd - kPageSize, stack_page, kPageSize);
    }
}

bool UserElf::HasKccMarker(const uint8_t* image, uint32_t size) {
    return image && size >= kHeaderSize && U32(image + 36) == KOS_KCC_USER_ELF_FLAGS;
}

UserElfResult UserElf::Validate(const uint8_t* image, uint32_t size) {
    Segment plan[kMaxHeaders];
    uint32_t count = 0, entry = 0;
    return ReadPlan(image, size, plan, count, entry);
}

UserElf::~UserElf() {
    if (pd_) AddressSpace::Release(pd_);
}

UserElfResult UserElf::Prepare(const uint8_t* image, uint32_t size,
                               uint32_t argc, const char* const* argv) {
    if (pd_) return UserElfResult::Busy;
    Segment plan[kMaxHeaders];
    uint32_t count = 0, entry = 0, sp = 0;
    const auto status = ReadPlan(image, size, plan, count, entry);
    if (status != UserElfResult::Ok) return status;
    uint8_t stack_page[kPageSize]{};
    if (!BuildStack(stack_page, argc, argv, sp)) return UserElfResult::InvalidArguments;
    const auto pd = AddressSpace::CreateUser();
    if (!pd) return UserElfResult::NoMemory;
    if (!Populate(pd, image, plan, count, stack_page)) {
        AddressSpace::Release(pd);
        return UserElfResult::NoMemory;
    }
    pd_ = pd;
    entry_ = entry;
    sp_ = sp;
    return UserElfResult::Ok;
}

uint32_t UserElf::Start(const char* name, bool grant_console, uint32_t cpu,
                        const process::UserProcessContext* context) {
    auto* scheduler = process::g_scheduler;
    if (!pd_ || !scheduler) return 0;
    const auto id = scheduler->CreateUserTask(pd_, entry_, sp_, name, grant_console, cpu, context);
    if (id) pd_ = entry_ = sp_ = 0;
    return id;
}
}
