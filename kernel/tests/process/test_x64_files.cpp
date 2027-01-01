// Host tests of the x86-64 file service (#389, kernel/include/process/x64_files.hpp)
// over the real FAT32 driver (kernel/src/fs/fat32.cpp, built with the
// x86-64 compat headers) and a volume made by mkfs.fat and mtools, kept in
// memory: every operation, the policy (writes only below /home and /tmp),
// handles, paths, and the volume checked by fsck.fat afterwards. The same
// volume behind a partition offset is what the kernel mounts.
#include <process/x64_files.hpp>
#include <console/tty.hpp>
#include <console/logger.hpp>
#include <drivers/blockdevice.hpp>
#include <fs/fat32.hpp>
#include <lib/stdio.hpp>
#include <memory/heap.hpp>
#include <process/thread_manager.hpp>

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <random>
#include <string>
#include <vector>

namespace xf = kos::x64files;
using U8 = kos::common::uint8_t;
using U32 = kos::common::uint32_t;
using U64 = kos::common::uint64_t;
using I64 = kos::common::int64_t;

// ---- what the x86-64 kernel gives FAT32 (compat64.cpp), for the host
extern "C" { int kos64_fs_verbose = 0; }
namespace kos {
namespace memory {
void* Heap::Alloc(kos::common::uint64_t size, kos::common::uint32_t) { return std::malloc(size ? size : 1); }
void Heap::Free(void* p) { std::free(p); }
}
namespace console {
void TTY::Write(const kos::common::int8_t* s) { if (kos64_fs_verbose) std::fputs(s, stdout); }
void TTY::PutChar(kos::common::int8_t c) { if (kos64_fs_verbose) std::putchar(c); }
void TTY::WriteHex(kos::common::uint8_t v) { if (kos64_fs_verbose) std::printf("%02X", v); }
void Logger::Log(const char*) {}
void Logger::LogKV(const char*, const char*) {}
}
namespace process { ThreadManager* g_thread_manager = nullptr; }
namespace sys {
int printf(const char*, ...) { return 0; }
U32 CurrentListFlags() { return 0; }
}
namespace fs {
Filesystem* g_fs_ptr = nullptr;
kos::common::int32_t Filesystem::WriteFile(const kos::common::int8_t*, const kos::common::uint8_t*, kos::common::uint32_t) { return -1; }
}
}

// A disk in memory; `offset` sectors before the volume (a partition view)
struct RamDisk final : kos::drivers::BlockDevice {
    std::vector<U8>* bytes;
    U32 offset = 0;
    U64 reads = 0, writes = 0;
    bool ReadSectors(U32 lba, U8 n, U8* out) override {
        const U64 at = U64(lba + offset) * 512;
        if (at + n * 512ull > bytes->size()) return false;
        std::memcpy(out, bytes->data() + at, n * 512u);
        ++reads;
        return true;
    }
    bool WriteSectors(U32 lba, U8 n, const U8* in) override {
        const U64 at = U64(lba + offset) * 512;
        if (at + n * 512ull > bytes->size()) return false;
        std::memcpy(bytes->data() + at, in, n * 512u);
        ++writes;
        return true;
    }
};

// A process's memory: [kBase, kBase + size)
struct Mem final : xf::UserMemory {
    static constexpr U64 kBase = 0x400000;
    std::vector<U8> m = std::vector<U8>(1 << 20, 0);
    bool Ok(U64 user, U64 n) const { return user >= kBase && user + n >= user && user + n <= kBase + m.size(); }
    bool In(void* dst, U64 user, U32 n) override {
        if (!Ok(user, n)) return false;
        std::memcpy(dst, m.data() + (user - kBase), n);
        return true;
    }
    bool Out(U64 user, const void* src, U32 n) override {
        if (!Ok(user, n)) return false;
        std::memcpy(m.data() + (user - kBase), src, n);
        return true;
    }
    int32_t String(char* dst, U32 cap, U64 user) override {
        for (U32 i = 0; i < cap; ++i) {
            if (!Ok(user + i, 1)) return -1;
            dst[i] = char(m[user + i - kBase]);
            if (!dst[i]) return int32_t(i);
        }
        return -2;
    }
    // Strings and buffers at fixed places
    U64 Put(U64 at, const std::string& s) {
        std::memcpy(m.data() + at, s.c_str(), s.size() + 1);
        return kBase + at;
    }
    U64 Str(const std::string& s) { return Put(0, s); }
    U64 Str2(const std::string& s) { return Put(4096, s); }
    U64 Buf() const { return kBase + 65536; }
    std::string BufText(U32 n) const { return std::string(reinterpret_cast<const char*>(m.data() + 65536), n); }
};

int g_fail;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

std::string g_dir;
void Run(const std::string& cmd) {
    const int r = std::system(cmd.c_str());
    if (r != 0) {
        std::printf("command failed (%d): %s\n", r, cmd.c_str());
        std::exit(2);
    }
}
std::vector<U8> ReadFile(const std::string& p) {
    std::ifstream f(p, std::ios::binary);
    return std::vector<U8>(std::istreambuf_iterator<char>(f), {});
}
void WriteFileHost(const std::string& p, const std::vector<U8>& b) {
    std::ofstream f(p, std::ios::binary);
    f.write(reinterpret_cast<const char*>(b.data()), std::streamsize(b.size()));
}

// The data partition as tools/x64_efi_image.py makes it (FAT32, 512-byte
// clusters): /BIN with a program, /HOME, /TMP, a long name
std::vector<U8> MakeVolume(std::vector<U8>& program) {
    const std::string img = g_dir + "/data.img";
    Run("rm -f " + img + " && mkfs.fat -C --invariant -F 32 -S 512 -s 1 -n KOS64DATA -i 4b4f5337 " + img +
        " 40960 >/dev/null");
    std::mt19937 rng(389);
    program.resize(70000);
    for (U8& b : program) b = U8(rng());
    WriteFileHost(g_dir + "/ls.elf", program);
    WriteFileHost(g_dir + "/readme.txt", std::vector<U8>({'h', 'e', 'l', 'l', 'o', '\n'}));
    const std::string env = "MTOOLS_SKIP_CHECK=1 ";
    Run(env + "mmd -i " + img + " ::/BIN ::/HOME ::/TMP ::/HOME/DOCS");
    Run(env + "mcopy -i " + img + " " + g_dir + "/ls.elf ::/BIN/LS.ELF");
    Run(env + "mcopy -i " + img + " " + g_dir + "/readme.txt ::/README.TXT");
    Run(env + "mcopy -i " + img + " " + g_dir + "/readme.txt \"::/HOME/Notes about x64.txt\"");
    return ReadFile(img);
}

int main() {
    char tmpl[] = "/tmp/kos-x64files-XXXXXX";
    if (!mkdtemp(tmpl)) return 2;
    g_dir = tmpl;
    std::vector<U8> program;
    std::vector<U8> volume = MakeVolume(program);

    // The kernel's view: the volume 2048 sectors into the disk, behind a
    // GPT-like front (FAT32 must take the partition's sector 0 as its own)
    std::vector<U8> disk(2048 * 512 + volume.size(), 0);
    std::memcpy(disk.data() + 2048 * 512, volume.data(), volume.size());
    RamDisk dev;
    dev.bytes = &disk;
    dev.offset = 2048;
    static kos::fs::FAT32 fat(&dev);
    CHECK(fat.Mount());
    xf::Service svc;
    Mem u;
    xf::Process p;
    p.pid = 5;
    CHECK(svc.Call(p, u, KOS_SC_FILE_OPEN, u.Str("/"), KOS_SC_OPEN_DIRECTORY, 0) == KOS_SC_E_UNAVAILABLE);
    svc.Attach(&fat);

    // ---- reading
    const I64 h = svc.Call(p, u, KOS_SC_FILE_OPEN, u.Str("/readme.txt"), KOS_SC_OPEN_READ, 0);
    CHECK(h > KOS_SC_STDIN);
    CHECK(svc.Call(p, u, KOS_SC_FILE_READ, U64(h), u.Buf(), 256) == 6 && u.BufText(6) == "hello\n");
    CHECK(svc.Call(p, u, KOS_SC_FILE_READ, U64(h), u.Buf(), 256) == 0);
    CHECK(svc.Call(p, u, KOS_SC_FILE_READ, U64(h), u.Buf(), 257) == KOS_SC_E_ARGUMENT);
    CHECK(svc.Call(p, u, KOS_SC_FILE_WRITE, U64(h), u.Buf(), 1) == KOS_SC_E_HANDLE);
    CHECK(svc.Call(p, u, KOS_SC_FILE_READ, U64(h), 0x10, 4) == 0 && "at the end: nothing copied");
    CHECK(svc.Call(p, u, KOS_SC_FILE_CLOSE, U64(h), 0, 0) == KOS_SC_OK);
    CHECK(svc.Call(p, u, KOS_SC_FILE_CLOSE, U64(h), 0, 0) == KOS_SC_E_HANDLE);
    const I64 hb = svc.Call(p, u, KOS_SC_FILE_OPEN, u.Str("/bin/ls.elf"), KOS_SC_OPEN_READ, 0);
    CHECK(hb > h && "numbers never reused");
    std::vector<U8> got;
    for (;;) {
        const I64 n = svc.Call(p, u, KOS_SC_FILE_READ, U64(hb), u.Buf(), 256);
        CHECK(n >= 0);
        if (n <= 0) break;
        got.insert(got.end(), u.m.begin() + 65536, u.m.begin() + 65536 + n);
    }
    CHECK(got == program);
    CHECK(svc.Call(p, u, KOS_SC_FILE_READ, U64(hb), 0x10, 4) == 0 && "at the end: nothing to copy");
    const I64 hb2 = svc.Call(p, u, KOS_SC_FILE_OPEN, u.Str("/bin/ls.elf"), KOS_SC_OPEN_READ, 0);
    CHECK(svc.Call(p, u, KOS_SC_FILE_READ, U64(hb2), 0x10, 4) == KOS_SC_E_ADDRESS);
    CHECK(svc.Call(p, u, KOS_SC_FILE_READ, U64(hb2), u.Buf(), 4) == 4 && "the bad read moved nothing");
    CHECK(std::memcmp(u.m.data() + 65536, program.data(), 4) == 0);
    svc.Call(p, u, KOS_SC_FILE_CLOSE, U64(hb2), 0, 0);
    xf::Process other;
    other.pid = 6;
    CHECK(svc.Call(other, u, KOS_SC_FILE_READ, U64(hb), u.Buf(), 4) == KOS_SC_E_HANDLE && "another process's number");
    svc.Call(p, u, KOS_SC_FILE_CLOSE, U64(hb), 0, 0);
    CHECK(svc.Call(p, u, KOS_SC_FILE_OPEN, u.Str("/nothing.txt"), KOS_SC_OPEN_READ, 0) == KOS_SC_E_NOT_FOUND);
    CHECK(svc.Call(p, u, KOS_SC_FILE_OPEN, u.Str("/bin"), KOS_SC_OPEN_READ, 0) == KOS_SC_E_ACCESS);
    CHECK(svc.Call(p, u, KOS_SC_FILE_OPEN, u.Str("/readme.txt"), 3, 0) == KOS_SC_E_ARGUMENT);
    CHECK(svc.Call(p, u, KOS_SC_FILE_OPEN, 0x10, KOS_SC_OPEN_READ, 0) == KOS_SC_E_ADDRESS);
    CHECK(svc.Call(p, u, KOS_SC_FILE_OPEN, u.Str(""), KOS_SC_OPEN_READ, 0) == KOS_SC_E_ARGUMENT);
    CHECK(svc.Call(p, u, KOS_SC_FILE_OPEN, u.Str(std::string(600, 'a')), KOS_SC_OPEN_READ, 0) == KOS_SC_E_TOO_LONG);
    CHECK(svc.Call(p, u, KOS_SC_FILE_OPEN, u.Str("/a*b"), KOS_SC_OPEN_READ, 0) == KOS_SC_E_ARGUMENT);
    CHECK(svc.Call(p, u, KOS_SC_FILE_OPEN, u.Str("/../../README.TXT"), KOS_SC_OPEN_READ, 0) > 0 && "above / is /");
    xf::Service::Release(p);

    // ---- listing: no "." or "..", long names, directory flags
    auto list = [&](const std::string& dir) {
        std::vector<std::string> names;
        const I64 d = svc.Call(p, u, KOS_SC_FILE_OPEN, u.Str(dir), KOS_SC_OPEN_DIRECTORY, 0);
        if (d < 0) return std::vector<std::string>{"error " + std::to_string(d)};
        for (;;) {
            const I64 r = svc.Call(p, u, KOS_SC_FILE_LIST, U64(d), u.Buf(), KOS_SC_DIRENT_SIZE);
            if (r != 1) { CHECK(r == 0); break; }
            xf::Dirent e;
            std::memcpy(&e, u.m.data() + 65536, sizeof e);
            names.push_back(std::string(e.name) + ((e.flags & KOS_SC_DIRENT_DIR) ? "/" : ""));
        }
        CHECK(svc.Call(p, u, KOS_SC_FILE_LIST, U64(d), u.Buf(), 100) == KOS_SC_E_ARGUMENT);
        svc.Call(p, u, KOS_SC_FILE_CLOSE, U64(d), 0, 0);
        return names;
    };
    auto has = [](const std::vector<std::string>& v, const std::string& s) {
        for (const auto& x : v) if (x == s) return true;
        return false;
    };
    std::vector<std::string> root = list("/");
    CHECK(has(root, "BIN/") && has(root, "HOME/") && has(root, "TMP/") && has(root, "README.TXT"));
    CHECK(!has(root, "./") && !has(root, "../"));
    std::vector<std::string> home = list("/home");
    CHECK(has(home, "Notes about x64.txt") && has(home, "DOCS/") && !has(home, "./"));
    CHECK(list("/readme.txt")[0] == "error " + std::to_string(KOS_SC_E_NOT_FOUND));

    // ---- the policy: writes only below /home and /tmp
    for (const char* bad : {"/bin/x.txt", "/x.txt", "/home", "/tmp", "/README.TXT", "/bin/../x.txt", "/homework/x"}) {
        CHECK(svc.Call(p, u, KOS_SC_FILE_OPEN, u.Str(bad), KOS_SC_OPEN_APPEND, 0) == KOS_SC_E_ACCESS);
        CHECK(svc.Call(p, u, KOS_SC_FILE_MKDIR, u.Str(bad), 0, 0) == KOS_SC_E_ACCESS);
        CHECK(svc.Call(p, u, KOS_SC_FILE_REMOVE, u.Str(bad), 0, 0) == KOS_SC_E_ACCESS);
    }
    CHECK(svc.Call(p, u, KOS_SC_FILE_RENAME, u.Str("/home/Notes about x64.txt"), u.Str2("/bin/n.txt"), 0) == KOS_SC_E_ACCESS);
    CHECK(svc.Call(p, u, KOS_SC_FILE_RENAME, u.Str("/bin/ls.elf"), u.Str2("/home/ls.elf"), 0) == KOS_SC_E_ACCESS);
    CHECK(svc.Call(p, u, KOS_SC_FILE_REMOVE, u.Str("/bin/ls.elf"), 0, 0) == KOS_SC_E_ACCESS);

    // ---- writing: append, read back, the 64 KiB limit
    const I64 w = svc.Call(p, u, KOS_SC_FILE_OPEN, u.Str("/home/new.txt"), KOS_SC_OPEN_APPEND, 0);
    CHECK(w > 0);
    CHECK(svc.Call(p, u, KOS_SC_FILE_OPEN, u.Str("/home/x/"), KOS_SC_OPEN_APPEND, 0) == KOS_SC_E_ARGUMENT);
    std::string want;
    for (int i = 0; i < 3; ++i) {
        const std::string part = "line " + std::to_string(i) + "\n";
        want += part;
        CHECK(svc.Call(p, u, KOS_SC_FILE_WRITE, U64(w), u.Put(65536, part), part.size()) == I64(part.size()));
    }
    CHECK(svc.Call(p, u, KOS_SC_FILE_WRITE, U64(w), 0x10, 4) == KOS_SC_E_ADDRESS);
    CHECK(svc.Call(p, u, KOS_SC_FILE_READ, U64(w), u.Buf(), 4) == KOS_SC_E_HANDLE);
    const I64 r = svc.Call(p, u, KOS_SC_FILE_OPEN, u.Str("/home/new.txt"), KOS_SC_OPEN_READ, 0);
    CHECK(svc.Call(p, u, KOS_SC_FILE_READ, U64(r), u.Buf(), 256) == I64(want.size()) && u.BufText(U32(want.size())) == want);
    xf::Service::Release(p);
    const I64 big = svc.Call(p, u, KOS_SC_FILE_OPEN, u.Str("/tmp/big.bin"), KOS_SC_OPEN_APPEND, 0);
    I64 last = 0;
    U32 written = 0;
    for (int i = 0; i < 300 && last >= 0; ++i) {
        last = svc.Call(p, u, KOS_SC_FILE_WRITE, U64(big), u.Buf(), 256);
        if (last > 0) written += U32(last);
    }
    CHECK(last == KOS_SC_E_CAPACITY && written == xf::kMaxAppendFile);
    xf::Service::Release(p);

    // ---- directories, rename, remove
    CHECK(svc.Call(p, u, KOS_SC_FILE_MKDIR, u.Str("/home/a/b"), 0, 0) == KOS_SC_E_NOT_FOUND);
    CHECK(svc.Call(p, u, KOS_SC_FILE_MKDIR, u.Str("/home/a/b"), KOS_SC_MKDIR_PARENTS, 0) == KOS_SC_OK);
    CHECK(svc.Call(p, u, KOS_SC_FILE_MKDIR, u.Str("/home/a"), 0, 0) == KOS_SC_E_EXISTS);
    CHECK(svc.Call(p, u, KOS_SC_FILE_MKDIR, u.Str("/home/a"), KOS_SC_MKDIR_PARENTS, 0) == KOS_SC_OK);
    CHECK(svc.Call(p, u, KOS_SC_FILE_MKDIR, u.Str("/home/new.txt"), 0, 0) == KOS_SC_E_EXISTS);
    CHECK(svc.Call(p, u, KOS_SC_FILE_MKDIR, u.Str("/home/x"), 4, 0) == KOS_SC_E_ARGUMENT);
    CHECK(svc.Call(p, u, KOS_SC_FILE_REMOVE, u.Str("/home/a"), 0, 0) == KOS_SC_E_IS_DIR);
    CHECK(svc.Call(p, u, KOS_SC_FILE_REMOVE, u.Str("/home/missing"), 0, 0) == KOS_SC_E_NOT_FOUND);
    CHECK(svc.Call(p, u, KOS_SC_FILE_REMOVE, u.Str("/home/a/."), 0, 0) == KOS_SC_E_ARGUMENT);
    CHECK(svc.Call(p, u, KOS_SC_FILE_REMOVE, u.Str("/home/a/"), 0, 0) == KOS_SC_E_ARGUMENT);
    CHECK(svc.Call(p, u, KOS_SC_FILE_RENAME, u.Str("/home/new.txt"), u.Str2("/home/Notes about x64.txt"), 0) == KOS_SC_E_EXISTS);
    CHECK(svc.Call(p, u, KOS_SC_FILE_RENAME, u.Str("/home/new.txt"), u.Str2("/home/a/b/renamed.txt"), 0) == KOS_SC_OK);
    CHECK(svc.Call(p, u, KOS_SC_FILE_OPEN, u.Str("/home/new.txt"), KOS_SC_OPEN_READ, 0) == KOS_SC_E_NOT_FOUND);

    // ---- the working directory
    CHECK(svc.Call(p, u, KOS_SC_CHDIR, u.Str("/home/a/b"), 0, 0) == KOS_SC_OK && std::string(p.cwd) == "/home/a/b");
    const I64 rel = svc.Call(p, u, KOS_SC_FILE_OPEN, u.Str("renamed.txt"), KOS_SC_OPEN_READ, 0);
    CHECK(rel > 0 && svc.Call(p, u, KOS_SC_FILE_READ, U64(rel), u.Buf(), 256) == I64(want.size()));
    CHECK(svc.Call(p, u, KOS_SC_FILE_REMOVE, u.Str("renamed.txt"), 0, 0) == KOS_SC_OK);
    CHECK(svc.Call(p, u, KOS_SC_CHDIR, u.Str("../.."), 0, 0) == KOS_SC_OK && std::string(p.cwd) == "/home");
    CHECK(svc.Call(p, u, KOS_SC_CHDIR, u.Str("Notes about x64.txt"), 0, 0) == KOS_SC_E_ARGUMENT && std::string(p.cwd) == "/home");
    CHECK(svc.Call(p, u, KOS_SC_CHDIR, u.Str("nowhere"), 0, 0) == KOS_SC_E_NOT_FOUND);
    CHECK(svc.Call(p, u, KOS_SC_CHDIR, u.Str("/"), 0, 0) == KOS_SC_OK && std::string(p.cwd) == "/");
    CHECK(svc.Call(p, u, KOS_SC_CHDIR, u.Str("/tmp"), 1, 0) == KOS_SC_E_ARGUMENT);
    xf::Process child;
    xf::Service::Inherit(child, p);
    CHECK(std::string(child.cwd) == "/");
    xf::Service::Release(p);

    // ---- handles: a limit per process
    std::vector<I64> hs;
    for (U32 i = 0; i < KOS_SC_HANDLE_LIMIT; ++i) hs.push_back(svc.Call(p, u, KOS_SC_FILE_OPEN, u.Str("/README.TXT"), KOS_SC_OPEN_READ, 0));
    for (I64 x : hs) CHECK(x > 0);
    CHECK(svc.Call(p, u, KOS_SC_FILE_OPEN, u.Str("/README.TXT"), KOS_SC_OPEN_READ, 0) == KOS_SC_E_CAPACITY);
    CHECK(xf::Service::OpenHandles(p) == KOS_SC_HANDLE_LIMIT);
    xf::Service::Release(p);
    CHECK(xf::Service::OpenHandles(p) == 0);
    CHECK(svc.Call(p, u, 99, 0, 0, 0) == KOS_SC_E_OPERATION);

    // ---- EXEC's loading
    char path[xf::kPath];
    static U8 image[1 << 17];
    CHECK(svc.Load(p, "/BIN/LS.ELF", image, sizeof image, path) == I64(program.size()));
    CHECK(std::memcmp(image, program.data(), program.size()) == 0 && std::string(path) == "/BIN/LS.ELF");
    CHECK(svc.Load(p, "/bin/ls.elf", image, 1000, path) == KOS_SC_E_CAPACITY);
    CHECK(svc.Load(p, "/bin", image, sizeof image, path) == KOS_SC_E_IS_DIR);
    CHECK(svc.Load(p, "/bin/none.elf", image, sizeof image, path) == KOS_SC_E_NOT_FOUND);

    // ---- what is on the disk: a new mount sees it, and fsck.fat finds no fault
    static kos::fs::FAT32 again(&dev);
    CHECK(again.Mount());
    svc.Attach(&again);
    std::vector<std::string> b = list("/home/a/b");
    CHECK(b.empty());
    const std::vector<std::string> home2 = list("/home");
    // "a" fits 8.3: FAT32 keeps it as the short name "A" (no long name)
    CHECK(has(home2, "A/") && has(home2, "Notes about x64.txt"));
    const I64 rb = svc.Call(p, u, KOS_SC_FILE_OPEN, u.Str("/tmp/big.bin"), KOS_SC_OPEN_READ, 0);
    U32 total = 0;
    for (I64 n; (n = svc.Call(p, u, KOS_SC_FILE_READ, U64(rb), u.Buf(), 256)) > 0;) total += U32(n);
    CHECK(total == xf::kMaxAppendFile);
    std::vector<U8> after(disk.begin() + 2048 * 512, disk.end());
    WriteFileHost(g_dir + "/after.img", after);
    const int fsck = std::system(("fsck.fat -n " + g_dir + "/after.img >" + g_dir + "/fsck.txt 2>&1").c_str());
    if (fsck != 0) {
        std::printf("fsck.fat:\n");
        if (std::system(("cat " + g_dir + "/fsck.txt").c_str()) != 0) std::printf("(no report)\n");
    }
    CHECK(fsck == 0);
    if (std::system(("rm -rf " + g_dir).c_str()) != 0) std::printf("could not remove %s\n", g_dir.c_str());
    if (g_fail) {
        std::printf("x86-64 file service: %d checks FAILED\n", g_fail);
        return 1;
    }
    std::printf("x86-64 file service over the real FAT32 driver (partition at sector 2048): read, list, append "
                "(64 KiB limit), mkdir, rename, remove, chdir, the /home and /tmp write policy, handles, "
                "EXEC loading, the volume clean for fsck.fat: PASS\n");
    return 0;
}
