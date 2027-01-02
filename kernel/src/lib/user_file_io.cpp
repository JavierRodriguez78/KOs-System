#include <lib/user_file_io.hpp>
#include <lib/user_elf.hpp>
#include <lib/web_root_policy.hpp>
#include <lib/cert_store_syscall.hpp>
#include <arch/x86/hardware/cpu/smp.hpp>
#include <kos/user_syscall.h>
#include <fs/filesystem.hpp>
#include <memory/heap.hpp>
#include <memory/uaccess.hpp>
#include <process/scheduler.hpp>

namespace kos::lib {
namespace {
using namespace kos::common;
namespace uaccess = kos::memory::uaccess;
namespace vfat = kos::fs::vfat;

constexpr uint32_t kMaxAppendFile = 64 * 1024;
struct Handle {
    uint32_t id, mode, position;
    char path[KOS_SC_PATH_CAPACITY];
    // OPEN_WEB_FILE: the entry checked at open; every read checks it again
    uint32_t web_first, web_size;
};
struct Table { Handle slots[KOS_SC_HANDLE_LIMIT]; };

// Never reuse identifiers even across tasks. Possessing another task's ID
// does not grant access: lookup is only in the current task's own table.
uint32_t last_id = KOS_SC_STDIN;
uint32_t AllocateId() {
    auto old = __atomic_load_n(&last_id, __ATOMIC_RELAXED);
    while (old < 0x7fffffffu) {
        const auto next = old + 1;
        uint32_t previous;
        asm volatile("lock cmpxchgl %2, %1"
                     : "=a"(previous), "+m"(last_id) : "r"(next), "0"(old) : "cc", "memory");
        if (previous == old) return next;
        old = previous;
    }
    return 0;
}

bool Normalize(const char* raw, const char* cwd, char (&out)[KOS_SC_PATH_CAPACITY]) {
    uint32_t n = 1;
    out[0] = '/';
    auto consume = [&](const char* path) {
        while (*path) {
            if (*path == '/') { ++path; continue; }
            const auto* part = path;
            while (*path && *path != '/') ++path;
            const auto len = uint32_t(path - part);
            if (len == 1 && part[0] == '.') continue;
            if (len == 2 && part[0] == '.' && part[1] == '.') {
                while (n > 1 && out[n-1] != '/') --n;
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

bool Within(const char* path, const char* root) {
    for (; *root; ++root, ++path) {
        if (!*path || vfat::Fold(uint8_t(*path)) != vfat::Fold(uint8_t(*root))) return false;
    }
    return *path == 0 || *path == '/';
}
void PrivateRoot(uint32_t uid, char (&own)[23]) {
    const char prefix[] = "/home/users/";
    for (uint32_t i = 0; i < sizeof(prefix) - 1; ++i) own[i] = prefix[i];
    char reverse[10];
    uint32_t digits = 0;
    do { reverse[digits++] = char('0' + uid % 10); uid /= 10; } while (uid);
    for (uint32_t i = 0; i < digits; ++i) own[12+i] = reverse[digits-1-i];
    own[12+digits] = 0;
}
bool Allowed(const char* path, uint32_t uid, uint32_t mode) {
    if (uid == 0xFFFFFFFFu) return false;
    if (mode != KOS_SC_OPEN_APPEND &&
        (Within(path, "/home/examples") || Within(path, "/usr/share/sounds"))) return true;
    char own[23];
    PrivateRoot(uid, own);
    return Within(path, own);
}

struct Io {
    uint32_t op;
    Handle& handle;
    uint8_t* bytes = nullptr;
    uint32_t count = 0;
    kos_user_dirent_t* entry = nullptr;
    kos_user_read_at_t* read_at = nullptr;
};
struct Search {
    const char* name;
    uint32_t length;
    bool found;
    uint8_t attr;
    uint32_t size;
};

int32_t StatLeaf(fs::Filesystem& disk, const char* path, Search& found) {
    uint32_t slash = 0, end = 0;
    for (; path[end]; ++end) if (path[end] == '/') slash = end;
    if (end == slash + 1) return KOS_SC_E_ARGUMENT;
    char parent[KOS_SC_PATH_CAPACITY];
    for (uint32_t i = 0; i <= slash; ++i) parent[i] = path[i];
    parent[slash ? slash : 1] = 0;
    found = {path + slash + 1, end - slash - 1, false, 0, 0};
    const auto status = disk.EnumDirV2(parent, [](const fs::DirEntryV2* e, void* raw) {
        auto& m = *static_cast<Search*>(raw);
        if (!vfat::Equal(e->name, m.name, m.length) &&
            !vfat::Equal(e->shortName, m.name, m.length)) return true;
        m.found = true;
        m.attr = e->attr;
        m.size = e->size;
        return false;
    }, &found);
    return status < 0 ? KOS_SC_E_NOT_FOUND : KOS_SC_OK;
}

// Web content (#617): walk an absolute path one component at a time with
// exact names (web_root_policy.hpp). Every component must be the single
// entry FAT's resolver would also take, and usable; the last one a
// directory or a regular file as wanted. So the file later read by path is
// the entry checked here, and an 8.3 alias, another letter case, a hidden
// or system entry, or an ambiguous name never is.
struct WebEntry {
    uint32_t first, size;
    bool directory;
};
int32_t WebWalk(fs::Filesystem& disk, const char* path, bool want_directory, WebEntry& out) {
    char parent[KOS_SC_PATH_CAPACITY];
    parent[0] = '/';
    parent[1] = 0;
    uint32_t plen = 1, components = 0;
    for (const char* p = path; *p;) {
        if (*p == '/') { ++p; continue; }
        const char* part = p;
        while (*p && *p != '/') ++p;
        const auto len = uint32_t(p - part);
        bool last = true;
        for (const char* q = p; *q; ++q) if (*q != '/') { last = false; break; }
        struct Match {
            const char* part;
            uint32_t len, loose;
            bool exact;
            uint8_t attr;
            WebEntry entry;
        } m{part, len, 0, false, 0, {}};
        const auto listed = disk.EnumDirV2(parent, [](const fs::DirEntryV2* e, void* raw) {
            auto& m = *static_cast<Match*>(raw);
            const web_root::Entry entry{reinterpret_cast<const char*>(e->name),
                                        reinterpret_cast<const char*>(e->shortName), e->hasLongName};
            if (!web_root::LooseMatch(entry, m.part, m.len)) return true;
            ++m.loose;
            if (web_root::ExactMatch(entry, m.part, m.len)) {
                m.exact = true;
                m.attr = e->attr;
                m.entry = {e->firstCluster, e->size, e->isDir};
            }
            return true;
        }, &m);
        if (listed < 0 || !m.loose) return KOS_SC_E_NOT_FOUND;
        // Another spelling of a different name (alias, case): not this file
        if (!m.exact) return KOS_SC_E_NOT_FOUND;
        if (m.loose != 1) return KOS_SC_E_ACCESS;           // ambiguous
        if (!web_root::EntryUsable(m.attr, last ? want_directory : true))
            return (m.attr & web_root::RefusedAttributes) ? KOS_SC_E_ACCESS
                 : (last && !want_directory) ? KOS_SC_E_IS_DIR : KOS_SC_E_NOT_FOUND;
        if (plen + (plen > 1) + len >= sizeof(parent)) return KOS_SC_E_TOO_LONG;
        if (plen > 1) parent[plen++] = '/';
        for (uint32_t i = 0; i < len; ++i) parent[plen++] = part[i];
        parent[plen] = 0;
        out = m.entry;
        ++components;
    }
    return components ? KOS_SC_OK : KOS_SC_E_ACCESS;
}

int32_t Operate(fs::Filesystem& disk, void* opaque) {
    if (!disk.SupportsUserFileIo()) return KOS_SC_E_UNSUPPORTED;
    auto& io = *static_cast<Io*>(opaque);
    const auto& h = io.handle;
    if (h.mode == KOS_SC_OPEN_WEB_ROOT || h.mode == KOS_SC_OPEN_WEB_FILE) {
        const bool root = h.mode == KOS_SC_OPEN_WEB_ROOT;
        WebEntry entry{};
        const auto walked = WebWalk(disk, h.path, root, entry);
        if (io.op == KOS_SC_FILE_OPEN) {
            if (walked < 0) return walked;
            io.handle.web_first = entry.first;
            io.handle.web_size = entry.size;
            return KOS_SC_OK;
        }
        if (!io.read_at || root) return KOS_SC_E_HANDLE;
        // Same entry, same size, or a predictable failure: never bytes of
        // another file or a file that is being rewritten
        if (walked < 0 || entry.first != h.web_first || entry.size != h.web_size) return KOS_SC_E_IO;
        auto& at = *io.read_at;
        uint32_t size = 0;
        const auto r = disk.ReadAt(h.path, at.offset, io.bytes, at.len, &size);
        if (r < 0 || uint32_t(r) > at.len || size != h.web_size) return KOS_SC_E_IO;
        at.file_size = size;
        return r;
    }
    if (h.mode == KOS_SC_OPEN_DIRECTORY) {
        if (io.op == KOS_SC_FILE_OPEN)
            return disk.DirExists(h.path) ? KOS_SC_OK : KOS_SC_E_NOT_FOUND;
        struct Cursor { uint32_t index; kos_user_dirent_t* out; bool found; } cur{h.position, io.entry, false};
        const auto result = disk.EnumDirV2(h.path, [](const fs::DirEntryV2* e, void* raw) {
            if (e->name[0] == '.' && (!e->name[1] || (e->name[1] == '.' && !e->name[2]))) return true;
            auto& c = *static_cast<Cursor*>(raw);
            if (c.index) { --c.index; return true; }
            static_assert(sizeof(c.out->name) >= sizeof(e->name));
            c.out->size = e->size;
            c.out->flags = (e->isDir ? KOS_SC_DIRENT_DIR : 0) |
                           ((e->attr & 0x02u) ? KOS_SC_DIRENT_HIDDEN : 0);
            for (uint32_t i = 0; i < sizeof(e->name) && e->name[i]; ++i) c.out->name[i] = e->name[i];
            c.found = true;
            return false;
        }, &cur);
        return result < 0 ? KOS_SC_E_IO : (cur.found ? 1 : 0);
    }
    if (io.read_at) {
        auto& at = *io.read_at;
        const auto r = disk.ReadAt(h.path, at.offset, io.bytes, at.len, &at.file_size);
        return r < 0 || uint32_t(r) > at.len ? KOS_SC_E_IO : r;
    }
    if (io.op == KOS_SC_FILE_READ) {
        const auto r = disk.ReadAt(h.path, h.position, io.bytes, io.count, nullptr);
        return r < 0 || uint32_t(r) > io.count ? KOS_SC_E_IO : r;
    }
    Search stat{};
    const auto status = StatLeaf(disk, h.path, stat);
    if (status < 0) return status;
    if (stat.found && (stat.attr & 0x10u)) return KOS_SC_E_ACCESS;
    if (h.mode == KOS_SC_OPEN_READ) return stat.found ? KOS_SC_OK : KOS_SC_E_NOT_FOUND;
    if (stat.found && (stat.attr & 1u)) return KOS_SC_E_ACCESS;
    if (stat.size > kMaxAppendFile || io.count > kMaxAppendFile - stat.size) return KOS_SC_E_CAPACITY;
    if (io.op == KOS_SC_FILE_OPEN || !io.count) return KOS_SC_OK;
    const auto r = disk.WriteFileMode(h.path, io.bytes, io.count, true);
    return r == int32_t(io.count) ? r : KOS_SC_E_IO;
}
int32_t Run(Io& io) {
    int32_t result;
    return fs::TryWithMountedFilesystem(Operate, &io, result) ? result : KOS_SC_E_AGAIN;
}
}

bool ResolveUserFilePath(const char* raw, const char* cwd, uint32_t uid,
                         bool write, char* out, uint32_t outSize) {
    char canonical[KOS_SC_PATH_CAPACITY];
    if (!raw || !*raw || !cwd || !out || !outSize || !Normalize(raw, cwd, canonical) ||
        !Allowed(canonical, uid, write ? KOS_SC_OPEN_APPEND : KOS_SC_OPEN_READ)) return false;
    uint32_t n = 0;
    while (canonical[n]) ++n;
    if (n >= outSize) return false;
    for (uint32_t i = 0; i <= n; ++i) out[i] = canonical[i];
    return true;
}

bool UserBuildPathAllowed(const char* path, uint32_t uid) {
    char canonical[KOS_SC_PATH_CAPACITY];
    if (!path || path[0] != '/' || !Normalize(path, "/", canonical) ||
        !Allowed(canonical, uid, KOS_SC_OPEN_APPEND)) return false;
    uint32_t n = 0;
    for (; path[n] && path[n] == canonical[n]; ++n) {}
    if (path[n] != canonical[n] || n < 6) return false;
    const auto* suffix = path + n - 5;
    return suffix[0] == '.' && vfat::Fold(suffix[1]) == 'U' && vfat::Fold(suffix[2]) == 'E' &&
           vfat::Fold(suffix[3]) == 'L' && vfat::Fold(suffix[4]) == 'F';
}

int32_t PublishUserBuild(uint32_t ptr, uint32_t size, uint32_t reserved) {
    if (reserved || !size || size > KOS_KCC_USER_IMAGE_MAX || ptr + size < ptr)
        return KOS_SC_E_ARGUMENT;
    if (kos::arch::x86::smp::CurrentCpu() != 0) return KOS_SC_E_UNSUPPORTED;
    struct Build { char target[KOS_SC_CWD_CAPACITY]; uint8_t* bytes; uint32_t size; } build{{}, nullptr, size};
    uint32_t uid;
    if (!process::g_scheduler->GetUserBuildTarget(build.target, uid) ||
        !UserBuildPathAllowed(build.target, uid)) return KOS_SC_E_ACCESS;
    build.bytes = static_cast<uint8_t*>(memory::Heap::Alloc(size));
    if (!build.bytes) return KOS_SC_E_CAPACITY;
    int32_t result = KOS_SC_OK;
    for (uint32_t off = 0; off < size;) {
        const auto n = size - off > uaccess::kMaxCopy ? uaccess::kMaxCopy : size - off;
        if (uaccess::CopyFromUser(build.bytes + off, size - off, ptr + off, n) != uaccess::Result::Ok) {
            result = KOS_SC_E_ADDRESS;
            break;
        }
        off += n;
    }
    if (result == KOS_SC_OK &&
        (!UserElf::HasKccMarker(build.bytes, size) ||
         UserElf::Validate(build.bytes, size) != UserElfResult::Ok)) result = KOS_SC_E_ARGUMENT;
    if (result == KOS_SC_OK && !fs::TryWithMountedFilesystem([](fs::Filesystem& disk, void* raw) -> int32_t {
            auto& b = *static_cast<Build*>(raw);
            if (!disk.SupportsUserFileIo()) return KOS_SC_E_UNSUPPORTED;
            Search stat{};
            const auto checked = StatLeaf(disk, b.target, stat);
            if (checked < 0) return checked;
            if (stat.found && (stat.attr & 0x11u)) return KOS_SC_E_ACCESS;
            // Do not overwrite an arbitrary existing artifact even when the
            // requested path ends in .uelf; only replace a prior KCC image.
            if (stat.found) {
                uint8_t header[52];
                if (disk.ReadAt(b.target, 0, header, sizeof(header), nullptr) != sizeof(header) ||
                    !UserElf::HasKccMarker(header, sizeof(header))) return KOS_SC_E_ACCESS;
            }
            return disk.WriteFileMode(b.target, b.bytes, b.size, false) == int32_t(b.size)
                 ? int32_t(b.size) : KOS_SC_E_IO;
        }, &build, result)) result = KOS_SC_E_AGAIN;
    memory::Heap::Free(build.bytes);
    return result;
}

// Only the caller's own directory can be created or traversed for
// mkdir. Privileged provisioning uses literal parents and the trusted UID.
static int32_t MakeUserDirectory(process::Scheduler& scheduler, uint32_t ptr,
                                 uint32_t flags, uint32_t reserved) {
    if (reserved || (flags & ~KOS_SC_MKDIR_PARENTS)) return KOS_SC_E_ARGUMENT;
    char raw[KOS_SC_PATH_CAPACITY];
    uint32_t bytes = 0;
    const auto copied = uaccess::CopyStringFromUser(raw, sizeof(raw), ptr, bytes);
    if (copied == uaccess::Result::Unterminated) return KOS_SC_E_TOO_LONG;
    if (copied != uaccess::Result::Ok) return KOS_SC_E_ADDRESS;
    kos_user_process_info_t info{};
    if (!scheduler.GetCurrentUserProcessInfo(info)) return KOS_SC_E_CONTEXT;
    struct Request {
        char path[KOS_SC_PATH_CAPACITY];
        char own[23];
        bool parents;
    } request{};
    request.parents = flags == KOS_SC_MKDIR_PARENTS;
    if (!bytes || !Normalize(raw, info.cwd, request.path)) return KOS_SC_E_ARGUMENT;
    if (!Allowed(request.path, info.uid, KOS_SC_OPEN_APPEND)) return KOS_SC_E_ACCESS;
    PrivateRoot(info.uid, request.own);
    uint32_t levels = 0;
    for (const char* segment = request.path + 1; *segment;) {
        const auto* start = segment;
        while (*segment && *segment != '/') ++segment;
        if (++levels > 11 || vfat::Reserved(start, segment - start)) return KOS_SC_E_ARGUMENT;
        if (*segment) ++segment;
    }
    int32_t result;
    return fs::TryWithMountedFilesystem([](fs::Filesystem& disk, void* opaque) -> int32_t {
        const auto& r = *static_cast<Request*>(opaque);
        if (!disk.SupportsUserFileIo()) return KOS_SC_E_UNSUPPORTED;
        if (!disk.DirExists(r.own)) {
            if (!r.parents) return KOS_SC_E_NOT_FOUND;
            if (!disk.DirExists("/home")) return KOS_SC_E_NOT_FOUND;
            if ((!disk.DirExists("/home/users") && disk.Mkdir("/home/users", 0) != 0) ||
                disk.Mkdir(r.own, 0) != 0)
                return KOS_SC_E_IO;
        }
        if (disk.DirExists(r.path)) return r.parents ? KOS_SC_OK : KOS_SC_E_EXISTS;
        Search stat{};
        const auto checked = StatLeaf(disk, r.path, stat);
        if (stat.found) return KOS_SC_E_EXISTS;
        if (checked < 0 && !r.parents) return checked;
        return disk.Mkdir(r.path, r.parents ? 1 : 0) == 0 ? KOS_SC_OK : KOS_SC_E_IO;
    }, &request, result) ? result : KOS_SC_E_AGAIN;
}

// Rename/unlink only a leaf below the caller's private root. Do not
// interpret a trailing slash or a dot component as a different operand.
static int32_t CopyMutableLeaf(uint32_t ptr, const kos_user_process_info_t& info,
                               const char* own, char (&path)[KOS_SC_PATH_CAPACITY]) {
    char raw[KOS_SC_PATH_CAPACITY];
    uint32_t bytes = 0;
    const auto copied = uaccess::CopyStringFromUser(raw, sizeof(raw), ptr, bytes);
    if (copied == uaccess::Result::Unterminated) return KOS_SC_E_TOO_LONG;
    if (copied != uaccess::Result::Ok) return KOS_SC_E_ADDRESS;
    if (!bytes || raw[bytes - 1] == '/') return KOS_SC_E_ARGUMENT;
    // Keep /home/users/<UID> itself protected, even if addressed using "."
    // or "..". The normalized path is the only one passed to FAT32.
    if (!Normalize(raw, info.cwd, path)) return KOS_SC_E_ARGUMENT;
    if (!Allowed(path, info.uid, KOS_SC_OPEN_APPEND)) return KOS_SC_E_ACCESS;
    uint32_t root_bytes = 0;
    while (own[root_bytes]) ++root_bytes;
    if (path[root_bytes] != '/') return KOS_SC_E_ACCESS;
    uint32_t end = bytes;
    while (end && raw[end - 1] != '/') --end;
    const auto len = bytes - end;
    const auto* leaf = raw + end;
    if ((len == 1 && leaf[0] == '.') || (len == 2 && leaf[0] == '.' && leaf[1] == '.') ||
        vfat::Reserved(leaf, len)) return KOS_SC_E_ARGUMENT;
    return KOS_SC_OK;
}

static int32_t MutateUserFile(process::Scheduler& scheduler, bool rename, uint32_t a,
                              uint32_t b, uint32_t c) {
    if (c || (!rename && b)) return KOS_SC_E_ARGUMENT;
    kos_user_process_info_t info{};
    if (!scheduler.GetCurrentUserProcessInfo(info)) return KOS_SC_E_CONTEXT;
    char own[23];
    PrivateRoot(info.uid, own);
    struct Request {
        char src[KOS_SC_PATH_CAPACITY];
        char dst[KOS_SC_PATH_CAPACITY];
        bool rename;
    } req{};
    req.rename = rename;
    const auto src = CopyMutableLeaf(a, info, own, req.src);
    if (src < 0) return src;
    if (rename) {
        const auto dst = CopyMutableLeaf(b, info, own, req.dst);
        if (dst < 0) return dst;
    }
    int32_t result;
    return fs::TryWithMountedFilesystem([](fs::Filesystem& disk, void* opaque) -> int32_t {
        const auto& r = *static_cast<Request*>(opaque);
        if (!disk.SupportsUserFileIo()) return KOS_SC_E_UNSUPPORTED;
        Search current{};
        const auto stat = StatLeaf(disk, r.src, current);
        if (stat < 0) return stat;
        if (!current.found) return KOS_SC_E_NOT_FOUND;
        if (current.attr & 0x01u) return KOS_SC_E_ACCESS;
        if (!r.rename) {
            // FAT32::Remove can also remove empty directories. rm never
            // gets that permission: verification and unlink share the lock.
            if (current.attr & 0x10u) return KOS_SC_E_IS_DIR;
            return disk.Remove(r.src) == 0 ? KOS_SC_OK : KOS_SC_E_IO;
        }
        Search target{};
        const auto checked = StatLeaf(disk, r.dst, target);
        if (checked < 0) return checked;
        // FAT32 checks destination identity atomically and never replaces
        // another entry. In-place case changes and the short alias can
        // resolve to the original entry, so stat alone cannot reject them.
        if (disk.Rename(r.src, r.dst) == 0) return KOS_SC_OK;
        if (target.found) return KOS_SC_E_EXISTS;
        return KOS_SC_E_IO;
    }, &req, result) ? result : KOS_SC_E_AGAIN;
}

// Stores a new handle in the task's table (allocated on first use).
static int32_t StoreHandle(process::Thread& task, Table*& table, Handle& candidate) {
    if (!table) {
        table = static_cast<Table*>(memory::Heap::Alloc(sizeof(Table)));
        if (!table) return KOS_SC_E_CAPACITY;
        for (auto& h : table->slots) h = {};
        task.user_file_table = table;
    }
    for (auto& slot : table->slots) if (!slot.id) {
        candidate.id = AllocateId();
        if (!candidate.id) return KOS_SC_E_CAPACITY;
        slot = candidate;
        return int32_t(slot.id);
    }
    return KOS_SC_E_CAPACITY;
}

// OPEN_WEB_ROOT: a = absolute path, c = 0. OPEN_WEB_FILE: a = path relative
// to the root, c = the root's handle. Only the web server role.
static int32_t OpenWebContent(process::Scheduler& scheduler, process::Thread& task, Table*& table,
                              uint32_t a, uint32_t mode, uint32_t c) {
#ifdef KOS_USER_TCP_SERVER
    if (scheduler.GetUserNetworkGrant(KOS_SC_TCP_LISTEN_IPV4).peer !=
        process::UserProcessContext::TcpWebServer) return KOS_SC_E_ACCESS;
#else
    (void)scheduler; (void)task; (void)table; (void)a; (void)mode; (void)c;
    return KOS_SC_E_ACCESS;
#endif
#ifdef KOS_USER_TCP_SERVER
    char raw[KOS_SC_PATH_CAPACITY];
    uint32_t len = 0;
    const auto copied = uaccess::CopyStringFromUser(raw, sizeof(raw), a, len);
    if (copied == uaccess::Result::Unterminated) return KOS_SC_E_TOO_LONG;
    if (copied != uaccess::Result::Ok) return KOS_SC_E_ADDRESS;
    kos_user_process_info_t info{};
    if (!scheduler.GetCurrentUserProcessInfo(info)) return KOS_SC_E_CONTEXT;
    Handle candidate{};
    candidate.mode = mode;
    if (mode == KOS_SC_OPEN_WEB_ROOT) {
        // Written canonically already: absolute, no ".", "..", "//" or a
        // trailing '/', inside the caller's home or /srv
        if (c || !len || len >= sizeof(candidate.path) || !web_root::RootAllowed(raw, info.uid))
            return c || !len ? KOS_SC_E_ARGUMENT : KOS_SC_E_ACCESS;
        for (uint32_t i = 0; i <= len; ++i) candidate.path[i] = raw[i];
    } else {
        const Handle* root = nullptr;
        if (table)
            for (const auto& slot : table->slots)
                if (slot.id && slot.id == c && slot.mode == KOS_SC_OPEN_WEB_ROOT) root = &slot;
        if (!root) return KOS_SC_E_HANDLE;
        if (!web_root::RelativeOk(raw, len)) return KOS_SC_E_ACCESS;
        uint32_t n = 0;
        while (root->path[n]) { candidate.path[n] = root->path[n]; ++n; }
        if (n + 1 + len >= sizeof(candidate.path)) return KOS_SC_E_TOO_LONG;
        candidate.path[n++] = '/';
        for (uint32_t i = 0; i <= len; ++i) candidate.path[n + i] = raw[i];
    }
    if (table) {
        bool free = false;
        for (const auto& h : table->slots) if (!h.id) free = true;
        if (!free) return KOS_SC_E_CAPACITY;
    }
    Io open{KOS_SC_FILE_OPEN, candidate};
    const auto status = Run(open);
    if (status < 0) return status;
    return StoreHandle(task, table, candidate);
#endif
}

int32_t DispatchUserFileIo(uint32_t op, uint32_t a, uint32_t b, uint32_t c) {
    // Current ATA/FAT services are CPU0-only. Do not migrate a CPL3 frame
    // mid-syscall; the launcher pins the file-enabled pilot to CPU0.
    if (kos::arch::x86::smp::CurrentCpu() != 0) return KOS_SC_E_UNSUPPORTED;
    auto& scheduler = *process::g_scheduler;
    auto* task = scheduler.GetCurrentTask();
    if (!task || !task->reclaim_storage) return KOS_SC_E_CONTEXT;
    if (op == KOS_SC_FILE_MKDIR) return MakeUserDirectory(scheduler, a, b, c);
    if (op == KOS_SC_FILE_RENAME || op == KOS_SC_FILE_REMOVE)
        return MutateUserFile(scheduler, op == KOS_SC_FILE_RENAME, a, b, c);
    auto* table = static_cast<Table*>(task->user_file_table);
    if (op == KOS_SC_FILE_OPEN && (b == KOS_SC_OPEN_WEB_ROOT || b == KOS_SC_OPEN_WEB_FILE))
        return OpenWebContent(scheduler, *task, table, a, b, c);
    if (op == KOS_SC_FILE_OPEN) {
        if (b > KOS_SC_OPEN_DIRECTORY || c) return KOS_SC_E_ARGUMENT;
        char raw[KOS_SC_PATH_CAPACITY];
        uint32_t len = 0;
        const auto copied = uaccess::CopyStringFromUser(raw, sizeof(raw), a, len);
        if (copied == uaccess::Result::Unterminated) return KOS_SC_E_TOO_LONG;
        if (copied != uaccess::Result::Ok) return KOS_SC_E_ADDRESS;
        if (!len || (b == KOS_SC_OPEN_APPEND && raw[len-1] == '/')) return KOS_SC_E_ARGUMENT;
        kos_user_process_info_t info{};
        if (!scheduler.GetCurrentUserProcessInfo(info)) return KOS_SC_E_CONTEXT;
        Handle candidate{};
        candidate.mode = b;
        if (!Normalize(raw, info.cwd, candidate.path)) return KOS_SC_E_ARGUMENT;
        if (Within(candidate.path, "/etc/users.cfg")) return KOS_SC_E_ACCESS;
        // The certificate store (#620): the kernel's own, root included
        if (IsCertStorePath(candidate.path)) return KOS_SC_E_ACCESS;
        if (!Allowed(candidate.path, info.uid, b)) {
            const bool read_only = b == KOS_SC_OPEN_READ || b == KOS_SC_OPEN_DIRECTORY;
            if (!read_only || info.uid != 0 || !scheduler.CanAdminReadFiles())
                return KOS_SC_E_ACCESS;
        }
        if (table) {
            bool free = false;
            for (const auto& h : table->slots) if (!h.id) free = true;
            if (!free) return KOS_SC_E_CAPACITY;
        }
        Io open{op, candidate};
        const auto status = Run(open);
        if (status < 0) return status;
        if (!table) {
            table = static_cast<Table*>(memory::Heap::Alloc(sizeof(Table)));
            if (!table) return KOS_SC_E_CAPACITY;
            for (auto& h : table->slots) h = {};
            task->user_file_table = table;
        }
        for (auto& slot : table->slots) if (!slot.id) {
            candidate.id = AllocateId();
            if (!candidate.id) return KOS_SC_E_CAPACITY;
            slot = candidate;
            return int32_t(slot.id);
        }
        return KOS_SC_E_CAPACITY;
    }
    Handle* h = nullptr;
    if (a > KOS_SC_STDIN && table)
        for (auto& slot : table->slots) if (slot.id == a) { h = &slot; break; }
    if (!h) return KOS_SC_E_HANDLE;
    if (op == KOS_SC_FILE_CLOSE) {
        if (b || c) return KOS_SC_E_ARGUMENT;
        *h = {};
        bool any = false;
        for (const auto& slot : table->slots) any |= slot.id != 0;
        if (!any) {
            task->user_file_table = nullptr;
            memory::Heap::Free(table);
        }
        return KOS_SC_OK;
    }
    if (op == KOS_SC_FILE_LIST) {
        if (h->mode != KOS_SC_OPEN_DIRECTORY) return KOS_SC_E_HANDLE;
        if (c != KOS_SC_DIRENT_SIZE) return KOS_SC_E_ARGUMENT;
        kos_user_dirent_t entry{};
        Io io{op, *h, nullptr, 0, &entry};
        const auto r = Run(io);
        if (r <= 0) return r;
        if (uaccess::CopyToUser(b, &entry, sizeof(entry), sizeof(entry)) != uaccess::Result::Ok)
            return KOS_SC_E_ADDRESS;
        ++h->position;
        return r;
    }
    if (op == KOS_SC_FILE_READ_AT) {
        static_assert(sizeof(kos_user_read_at_t) == KOS_SC_READ_AT_SIZE);
        static_assert(KOS_SC_READ_AT_BYTES <= uaccess::kMaxCopy);
        if (h->mode != KOS_SC_OPEN_READ && h->mode != KOS_SC_OPEN_WEB_FILE) return KOS_SC_E_HANDLE;
        kos_user_read_at_t req{};
        if (c != sizeof(req)) return KOS_SC_E_ARGUMENT;
        if (uaccess::CopyFromUser(&req, sizeof(req), b, sizeof(req)) != uaccess::Result::Ok ||
            uaccess::CheckWritable(b, sizeof(req)) != uaccess::Result::Ok)
            return KOS_SC_E_ADDRESS;
        if (req.file_size || req.len > KOS_SC_READ_AT_BYTES || req.offset + req.len < req.offset)
            return KOS_SC_E_ARGUMENT;
        // The metadata and sample ranges must be disjoint.
        if (req.len && (req.buffer + req.len < req.buffer ||
            (req.buffer < b + sizeof(req) && b < req.buffer + req.len)))
            return KOS_SC_E_ARGUMENT;
        if (req.len && uaccess::CheckWritable(req.buffer, req.len) != uaccess::Result::Ok)
            return KOS_SC_E_ADDRESS;
        uint8_t bytes[KOS_SC_READ_AT_BYTES];
        Io io{op, *h, bytes, req.len, nullptr, &req};
        const auto r = Run(io);
        if (r < 0) return r;
        if ((r && uaccess::CopyToUser(req.buffer, bytes, sizeof(bytes), uint32_t(r)) != uaccess::Result::Ok) ||
            uaccess::CopyToUser(b, &req, sizeof(req), sizeof(req)) != uaccess::Result::Ok)
            return KOS_SC_E_ADDRESS;
        return r;
    }
    const bool write = op == KOS_SC_FILE_WRITE;
    if (h->mode != (write ? KOS_SC_OPEN_APPEND : KOS_SC_OPEN_READ)) return KOS_SC_E_HANDLE;
    if (c > KOS_SC_IO_BYTES) return KOS_SC_E_ARGUMENT;
    if (!c) return 0;
    uint8_t bytes[KOS_SC_IO_BYTES];
    if (write && uaccess::CopyFromUser(bytes, sizeof(bytes), b, c) != uaccess::Result::Ok)
        return KOS_SC_E_ADDRESS;
    Io io{op, *h, bytes, c};
    const auto r = Run(io);
    if (r <= 0 || write) return r;
    if (uaccess::CopyToUser(b, bytes, sizeof(bytes), uint32_t(r)) != uaccess::Result::Ok)
        return KOS_SC_E_ADDRESS;
    h->position += uint32_t(r);
    return r;
}
}
