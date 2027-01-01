#pragma once
// The x86-64 file service for Ring 3 (#389): FILE_OPEN, FILE_READ,
// FILE_WRITE, FILE_CLOSE, FILE_LIST, FILE_MKDIR, FILE_RENAME, FILE_REMOVE
// and CHDIR, over the FAT32 data partition, with the i386 numbers, records
// and errors (kos/user_syscall.h; kernel/src/lib/user_file_io.cpp is the
// i386 service it follows).
//
// - Paths: relative to the process's working directory or absolute;
//   "." and ".." resolved here, every component checked as a FAT long name
//   (vfat::ValidateComponent); only the normalized path reaches FAT32.
// - Policy, one volume: everything may be read; writes (FILE_OPEN for
//   append, MKDIR, RENAME, REMOVE) only below /home and /tmp, never those
//   two directories themselves. /bin, the programs, is read-only to Ring 3.
// - Handles: per process, KOS_SC_HANDLE_LIMIT of them, numbers above STDIN
//   never handed out twice; another process's number is just E_HANDLE.
// - FILE_WRITE appends (KOS_SC_IO_BYTES a call, files up to 64 KiB);
//   REMOVE refuses directories (E_IS_DIR); RENAME never replaces (E_EXISTS);
//   FILE_LIST leaves "." and ".." out.
//
// Pure: the kernel (kernel/arch/x86_64/session64.cpp) and the host test
// (kernel/tests/process/test_x64_files.cpp, with the real FAT32 driver over
// an image in memory) run the same code. User memory comes through
// UserMemory, the volume through fs::Filesystem.
#include <common/types.hpp>
#include <fs/filesystem.hpp>
#include <fs/vfat_name.hpp>
// Only the i386 header's numbers: its C typedefs clash with the kernel's
// and the host's (the records are mirrored below, checked by size)
#ifndef KOS_USER_SYSCALL_H
#define __ASSEMBLER__
#include <kos/user_syscall.h>
#undef __ASSEMBLER__
#endif

namespace kos::x64files {
using kos::common::int32_t;
using kos::common::int64_t;
using kos::common::int8_t;
using kos::common::uint8_t;
using kos::common::uint32_t;
using kos::common::uint64_t;
namespace vfat = kos::fs::vfat;

constexpr uint32_t kMaxAppendFile = 64 * 1024;
constexpr uint32_t kPath = KOS_SC_PATH_CAPACITY;
constexpr uint32_t kCwd = KOS_SC_CWD_CAPACITY;

// The caller's memory: every copy checked by the kernel's user access
struct UserMemory {
    virtual bool In(void* dst, uint64_t user, uint32_t bytes) = 0;
    virtual bool Out(uint64_t user, const void* src, uint32_t bytes) = 0;
    // A NUL-terminated string of at most cap - 1 bytes into dst: its
    // length, -1 for a bad address, -2 when no NUL comes within cap
    virtual int32_t String(char* dst, uint32_t cap, uint64_t user) = 0;
    virtual ~UserMemory() = default;
};

// kos_user_dirent_t
struct Dirent {
    uint32_t size, flags;
    char name[768];
};
static_assert(sizeof(Dirent) == KOS_SC_DIRENT_SIZE, "the dirent record of kos/user_syscall.h");

struct Handle {
    uint32_t id = 0, mode = 0, position = 0;
    char path[kPath] = {};
};

// One process's state for the service
struct Process {
    uint32_t pid = 0;
    char cwd[kCwd] = {'/', 0};
    Handle h[KOS_SC_HANDLE_LIMIT];
};

inline bool Normalize(const char* raw, const char* cwd, char (&out)[kPath]) {
    uint32_t n = 1;
    out[0] = '/';
    auto consume = [&](const char* path) {
        while (*path) {
            if (*path == '/') { ++path; continue; }
            const char* part = path;
            while (*path && *path != '/') ++path;
            const uint32_t len = uint32_t(path - part);
            if (len == 1 && part[0] == '.') continue;
            if (len == 2 && part[0] == '.' && part[1] == '.') {
                while (n > 1 && out[n - 1] != '/') --n;
                if (n > 1) --n;
                continue;
            }
            if (!vfat::ValidateComponent(part, len) || n + (n > 1) + len >= sizeof(out)) return false;
            if (n > 1) out[n++] = '/';
            for (uint32_t i = 0; i < len; ++i) out[n++] = part[i];
        }
        return true;
    };
    if ((raw[0] != '/' && !consume(cwd)) || !consume(raw)) return false;
    out[n] = 0;
    return true;
}

// path is root, or below it (case folded as FAT does)
inline bool Within(const char* path, const char* root) {
    for (; *root; ++root, ++path)
        if (!*path || vfat::Fold(uint8_t(*path)) != vfat::Fold(uint8_t(*root))) return false;
    return *path == 0 || *path == '/';
}
inline bool StrictlyBelow(const char* path, const char* root) {
    uint32_t n = 0;
    while (root[n]) ++n;
    return Within(path, root) && path[n] == '/' && path[n + 1];
}
// Where Ring 3 may change the volume
inline bool Writable(const char* path) { return StrictlyBelow(path, "/home") || StrictlyBelow(path, "/tmp"); }

class Service {
public:
    void Attach(fs::Filesystem* fs) { fs_ = fs; }
    bool Mounted() const { return fs_ != nullptr; }
    fs::Filesystem* Volume() const { return fs_; }

    // Every handle of a process that ended
    static void Release(Process& p) {
        for (Handle& h : p.h) h = Handle{};
    }
    static uint32_t OpenHandles(const Process& p) {
        uint32_t n = 0;
        for (const Handle& h : p.h) n += h.id != 0;
        return n;
    }

    // One of the file operations (KOS_SC_FILE_*, KOS_SC_CHDIR): its result
    int64_t Call(Process& p, UserMemory& u, uint32_t op, uint64_t a, uint64_t b, uint64_t c) {
        if (!fs_) return KOS_SC_E_UNAVAILABLE;
        switch (op) {
        case KOS_SC_FILE_OPEN: return Open(p, u, a, b, c);
        case KOS_SC_FILE_CLOSE: {
            if (b || c) return KOS_SC_E_ARGUMENT;
            Handle* h = Find(p, a);
            if (!h) return KOS_SC_E_HANDLE;
            *h = Handle{};
            return KOS_SC_OK;
        }
        case KOS_SC_FILE_READ:
        case KOS_SC_FILE_WRITE: return ReadWrite(p, u, op == KOS_SC_FILE_WRITE, a, b, c);
        case KOS_SC_FILE_LIST: return List(p, u, a, b, c);
        case KOS_SC_FILE_MKDIR: return MakeDirectory(p, u, a, b, c);
        case KOS_SC_FILE_RENAME:
        case KOS_SC_FILE_REMOVE: return Mutate(p, u, op == KOS_SC_FILE_RENAME, a, b, c);
        case KOS_SC_CHDIR: return ChangeDirectory(p, u, a, b, c);
        }
        return KOS_SC_E_OPERATION;
    }

    // EXEC: the program at `raw` (relative to cwd), read whole into buf:
    // its size, or an error. Its normalized path into `path`.
    int64_t Load(const Process& p, const char* raw, uint8_t* buf, uint32_t cap, char (&path)[kPath]) {
        if (!fs_) return KOS_SC_E_UNAVAILABLE;
        if (!raw[0] || !Normalize(raw, p.cwd, path)) return KOS_SC_E_ARGUMENT;
        Search s{};
        const int32_t st = StatLeaf(path, s);
        if (st < 0) return st;
        if (!s.found) return KOS_SC_E_NOT_FOUND;
        if (s.attr & 0x10u) return KOS_SC_E_IS_DIR;
        if (s.size > cap) return KOS_SC_E_CAPACITY;
        uint32_t done = 0;
        while (done < s.size) {
            const uint32_t want = s.size - done > 32768 ? 32768 : s.size - done;
            const int32_t r = fs_->ReadAt(path, done, buf + done, want, nullptr);
            if (r <= 0 || uint32_t(r) > want) return KOS_SC_E_IO;
            done += uint32_t(r);
        }
        return int64_t(done);
    }

    // The directory a new process starts in: its parent's
    static void Inherit(Process& child, const Process& parent) {
        for (uint32_t i = 0; i < kCwd; ++i) child.cwd[i] = parent.cwd[i];
    }

    uint32_t last_id = KOS_SC_STDIN;

private:
    struct Search {
        const char* name;
        uint32_t length;
        bool found;
        uint8_t attr;
        uint32_t size;
    };

    Handle* Find(Process& p, uint64_t id) {
        if (id <= KOS_SC_STDIN || id > 0x7FFFFFFFu) return nullptr;
        for (Handle& h : p.h)
            if (h.id == id) return &h;
        return nullptr;
    }

    // The leaf of a normalized path in its parent directory
    int32_t StatLeaf(const char* path, Search& found) {
        uint32_t slash = 0, end = 0;
        for (; path[end]; ++end)
            if (path[end] == '/') slash = end;
        if (end == 1) {                      // "/": the root itself
            found = {path, 0, true, 0x10u, 0};
            return KOS_SC_OK;
        }
        if (end == slash + 1) return KOS_SC_E_ARGUMENT;
        char parent[kPath];
        for (uint32_t i = 0; i <= slash; ++i) parent[i] = path[i];
        parent[slash ? slash : 1] = 0;
        found = {path + slash + 1, end - slash - 1, false, 0, 0};
        const int32_t status = fs_->EnumDirV2(parent, [](const fs::DirEntryV2* e, void* raw) {
            auto& m = *static_cast<Search*>(raw);
            if (!vfat::Equal(e->name, m.name, m.length) && !vfat::Equal(e->shortName, m.name, m.length)) return true;
            m.found = true;
            m.attr = e->attr;
            m.size = e->size;
            return false;
        }, &found);
        return status < 0 ? KOS_SC_E_NOT_FOUND : KOS_SC_OK;
    }

    // A path argument, normalized: 0, or an error
    int32_t PathArg(const Process& p, UserMemory& u, uint64_t ptr, char (&path)[kPath], char* raw_out = nullptr,
                    uint32_t* raw_len = nullptr) {
        char raw[kPath];
        const int32_t n = u.String(raw, sizeof raw, ptr);
        if (n == -2) return KOS_SC_E_TOO_LONG;
        if (n < 0) return KOS_SC_E_ADDRESS;
        if (!n || !Normalize(raw, p.cwd, path)) return KOS_SC_E_ARGUMENT;
        if (raw_out) for (int32_t i = 0; i <= n; ++i) raw_out[i] = raw[i];
        if (raw_len) *raw_len = uint32_t(n);
        return 0;
    }

    int64_t Open(Process& p, UserMemory& u, uint64_t a, uint64_t mode, uint64_t c) {
        if (mode > KOS_SC_OPEN_DIRECTORY || c) return KOS_SC_E_ARGUMENT;
        Handle cand{};
        char raw[kPath];
        uint32_t len = 0;
        const int32_t st = PathArg(p, u, a, cand.path, raw, &len);
        if (st < 0) return st;
        if (mode == KOS_SC_OPEN_APPEND && raw[len - 1] == '/') return KOS_SC_E_ARGUMENT;
        if (mode == KOS_SC_OPEN_APPEND && !Writable(cand.path)) return KOS_SC_E_ACCESS;
        cand.mode = uint32_t(mode);
        Handle* slot = nullptr;
        for (Handle& h : p.h)
            if (!h.id && !slot) slot = &h;
        if (!slot) return KOS_SC_E_CAPACITY;
        if (mode == KOS_SC_OPEN_DIRECTORY) {
            if (!fs_->DirExists(cand.path)) return KOS_SC_E_NOT_FOUND;
        } else {
            Search s{};
            const int32_t r = StatLeaf(cand.path, s);
            if (r < 0) return r;
            if (s.found && (s.attr & 0x10u)) return KOS_SC_E_ACCESS;
            if (mode == KOS_SC_OPEN_READ && !s.found) return KOS_SC_E_NOT_FOUND;
            if (mode == KOS_SC_OPEN_APPEND && s.found && (s.attr & 1u)) return KOS_SC_E_ACCESS;
            if (mode == KOS_SC_OPEN_APPEND && s.size > kMaxAppendFile) return KOS_SC_E_CAPACITY;
        }
        if (last_id >= 0x7FFFFFFFu) return KOS_SC_E_CAPACITY;
        cand.id = ++last_id;
        *slot = cand;
        return int64_t(slot->id);
    }

    int64_t ReadWrite(Process& p, UserMemory& u, bool write, uint64_t a, uint64_t b, uint64_t c) {
        Handle* h = Find(p, a);
        if (!h) return KOS_SC_E_HANDLE;
        if (h->mode != (write ? KOS_SC_OPEN_APPEND : KOS_SC_OPEN_READ)) return KOS_SC_E_HANDLE;
        if (c > KOS_SC_IO_BYTES) return KOS_SC_E_ARGUMENT;
        if (!c) return 0;
        uint8_t bytes[KOS_SC_IO_BYTES];
        if (write) {
            if (!u.In(bytes, b, uint32_t(c))) return KOS_SC_E_ADDRESS;
            Search s{};
            const int32_t st = StatLeaf(h->path, s);
            if (st < 0) return st;
            if (s.found && (s.attr & 0x10u)) return KOS_SC_E_ACCESS;
            if (s.size > kMaxAppendFile || c > kMaxAppendFile - s.size) return KOS_SC_E_CAPACITY;
            const int32_t r = fs_->WriteFileMode(h->path, bytes, uint32_t(c), true);
            return r == int32_t(c) ? r : KOS_SC_E_IO;
        }
        const int32_t r = fs_->ReadAt(h->path, h->position, bytes, uint32_t(c), nullptr);
        if (r < 0 || uint32_t(r) > c) return KOS_SC_E_IO;
        if (r && !u.Out(b, bytes, uint32_t(r))) return KOS_SC_E_ADDRESS;
        h->position += uint32_t(r);
        return r;
    }

    int64_t List(Process& p, UserMemory& u, uint64_t a, uint64_t b, uint64_t c) {
        Handle* h = Find(p, a);
        if (!h || h->mode != KOS_SC_OPEN_DIRECTORY) return KOS_SC_E_HANDLE;
        if (c != KOS_SC_DIRENT_SIZE) return KOS_SC_E_ARGUMENT;
        Dirent entry{};
        struct Cursor { uint32_t index; Dirent* out; bool found; } cur{h->position, &entry, false};
        const int32_t r = fs_->EnumDirV2(h->path, [](const fs::DirEntryV2* e, void* raw) {
            if (e->name[0] == '.' && (!e->name[1] || (e->name[1] == '.' && !e->name[2]))) return true;
            auto& k = *static_cast<Cursor*>(raw);
            if (k.index) { --k.index; return true; }
            k.out->size = e->size;
            k.out->flags = (e->isDir ? KOS_SC_DIRENT_DIR : 0) | ((e->attr & 0x02u) ? KOS_SC_DIRENT_HIDDEN : 0);
            for (uint32_t i = 0; i < sizeof(e->name) && i + 1 < sizeof(k.out->name) && e->name[i]; ++i)
                k.out->name[i] = e->name[i];
            k.found = true;
            return false;
        }, &cur);
        if (r < 0) return KOS_SC_E_IO;
        if (!cur.found) return 0;
        if (!u.Out(b, &entry, sizeof entry)) return KOS_SC_E_ADDRESS;
        ++h->position;
        return 1;
    }

    int64_t MakeDirectory(Process& p, UserMemory& u, uint64_t a, uint64_t flags, uint64_t c) {
        if (c || (flags & ~uint64_t(KOS_SC_MKDIR_PARENTS))) return KOS_SC_E_ARGUMENT;
        char path[kPath];
        const int32_t st = PathArg(p, u, a, path);
        if (st < 0) return st;
        if (!Writable(path)) return KOS_SC_E_ACCESS;
        const bool parents = flags == KOS_SC_MKDIR_PARENTS;
        uint32_t levels = 0;
        for (const char* seg = path + 1; *seg;) {
            const char* start = seg;
            while (*seg && *seg != '/') ++seg;
            if (++levels > 11 || vfat::Reserved(start, unsigned(seg - start))) return KOS_SC_E_ARGUMENT;
            if (*seg) ++seg;
        }
        if (fs_->DirExists(path)) return parents ? KOS_SC_OK : KOS_SC_E_EXISTS;
        Search s{};
        const int32_t checked = StatLeaf(path, s);
        if (s.found) return KOS_SC_E_EXISTS;
        if (checked < 0 && !parents) return checked;
        return fs_->Mkdir(path, parents ? 1 : 0) == 0 ? KOS_SC_OK : KOS_SC_E_IO;
    }

    // A leaf below the writable roots; no trailing slash, "." or ".."
    int32_t MutableLeaf(const Process& p, UserMemory& u, uint64_t ptr, char (&path)[kPath]) {
        char raw[kPath];
        uint32_t n = 0;
        const int32_t st = PathArg(p, u, ptr, path, raw, &n);
        if (st < 0) return st;
        if (raw[n - 1] == '/') return KOS_SC_E_ARGUMENT;
        if (!Writable(path)) return KOS_SC_E_ACCESS;
        uint32_t end = n;
        while (end && raw[end - 1] != '/') --end;
        const uint32_t len = n - end;
        const char* leaf = raw + end;
        if ((len == 1 && leaf[0] == '.') || (len == 2 && leaf[0] == '.' && leaf[1] == '.') ||
            vfat::Reserved(leaf, len))
            return KOS_SC_E_ARGUMENT;
        return KOS_SC_OK;
    }

    int64_t Mutate(Process& p, UserMemory& u, bool rename, uint64_t a, uint64_t b, uint64_t c) {
        if (c || (!rename && b)) return KOS_SC_E_ARGUMENT;
        char src[kPath], dst[kPath];
        int32_t st = MutableLeaf(p, u, a, src);
        if (st < 0) return st;
        if (rename && (st = MutableLeaf(p, u, b, dst)) < 0) return st;
        Search cur{};
        st = StatLeaf(src, cur);
        if (st < 0) return st;
        if (!cur.found) return KOS_SC_E_NOT_FOUND;
        if (cur.attr & 0x01u) return KOS_SC_E_ACCESS;
        if (!rename) {
            if (cur.attr & 0x10u) return KOS_SC_E_IS_DIR;
            return fs_->Remove(src) == 0 ? KOS_SC_OK : KOS_SC_E_IO;
        }
        Search target{};
        st = StatLeaf(dst, target);
        if (st < 0) return st;
        if (fs_->Rename(src, dst) == 0) return KOS_SC_OK;
        return target.found ? KOS_SC_E_EXISTS : KOS_SC_E_IO;
    }

    int64_t ChangeDirectory(Process& p, UserMemory& u, uint64_t a, uint64_t b, uint64_t c) {
        if (b || c) return KOS_SC_E_ARGUMENT;
        char path[kPath];
        const int32_t st = PathArg(p, u, a, path);
        if (st < 0) return st;
        uint32_t n = 0;
        while (path[n]) ++n;
        if (n >= kCwd) return KOS_SC_E_TOO_LONG;
        if (!fs_->DirExists(path)) {
            Search s{};
            return StatLeaf(path, s) == KOS_SC_OK && s.found ? KOS_SC_E_ARGUMENT : KOS_SC_E_NOT_FOUND;
        }
        for (uint32_t i = 0; i <= n; ++i) p.cwd[i] = path[i];
        return KOS_SC_OK;
    }

    fs::Filesystem* fs_ = nullptr;
};

}  // namespace kos::x64files
