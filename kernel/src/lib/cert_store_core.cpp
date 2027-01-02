// The record logic of the certificate store (#620): staging, the atomic
// replacement with its rollback, recovery, removal and listing. No kernel
// dependency, so tests/webserver/test_cert_store.cpp runs it on the host.
#include <lib/cert_store.hpp>

namespace kos::lib::cert_store {
namespace {

char Fold(char c) { return c >= 'A' && c <= 'Z' ? char(c + 32) : c; }

// "/etc/tls/NAME.ext"
bool PathOf(const char* name, const char* ext, char (&out)[40]) {
    if (!kos_cert_name_ok(name)) return false;
    uint32_t n = 0;
    for (const char* p = kFolder; *p; ++p) out[n++] = *p;
    out[n++] = '/';
    for (const char* p = name; *p; ++p) out[n++] = *p;
    out[n++] = '.';
    for (const char* p = ext; *p; ++p) out[n++] = *p;
    out[n] = 0;
    return true;
}

bool Exists(Disk& disk, const char* path) {
    uint32_t size = 0;
    return disk.Size(path, size) >= 0;
}

// Reads a whole file that must be a valid record
int32_t ReadRecord(Disk& disk, const char* path, uint8_t* scratch, uint32_t& size) {
    const int32_t r = disk.Size(path, size);
    if (r < 0) return r;
    if (size < sizeof(kos_cert_head_t) || size > KOS_CERT_RECORD_MAX) return KOS_SC_E_FORMAT;
    const int32_t got = disk.Read(path, scratch, size);
    if (got < 0) return got;
    if (uint32_t(got) != size || !Valid(scratch, size)) return KOS_SC_E_FORMAT;
    return KOS_SC_OK;
}

}  // namespace

bool Within(const char* path) {
    const char* root = kFolder;
    for (; *root; ++root, ++path)
        if (!*path || Fold(*path) != *root) return false;
    return *path == 0 || *path == '/';
}

bool Valid(const uint8_t* record, uint32_t size) {
    if (size < sizeof(kos_cert_head_t)) return false;
    kos_cert_head_t h;
    for (uint32_t i = 0; i < sizeof h; ++i) reinterpret_cast<uint8_t*>(&h)[i] = record[i];
    if (h.magic[0] != KOS_CERT_MAGIC0 || h.magic[1] != KOS_CERT_MAGIC1 || h.version != 1) return false;
    if (!h.cert_len || h.cert_len > KOS_CERT_CHAIN_MAX || !h.key_len || h.key_len > KOS_CERT_KEY_MAX) return false;
    if (size != sizeof h + h.cert_len + h.key_len) return false;
    return kos_cert_checksum(&h, record + sizeof h) == h.checksum;
}

int32_t Stage(Disk& disk, const char* name, uint32_t offset, const uint8_t* bytes, uint32_t len) {
    char staged[40];
    if (!PathOf(name, "new", staged) || !len || len > KOS_CERT_CHUNK || !bytes) return KOS_SC_E_ARGUMENT;
    if (offset > KOS_CERT_RECORD_MAX || len > KOS_CERT_RECORD_MAX - offset) return KOS_SC_E_TOO_LONG;
    if (offset == 0) {
        const int32_t r = disk.MakeFolder(kFolder);
        if (r < 0) return r;
        return disk.Write(staged, bytes, len, false) < 0 ? KOS_SC_E_IO : KOS_SC_OK;
    }
    uint32_t size = 0;
    if (disk.Size(staged, size) < 0 || size != offset) return KOS_SC_E_ARGUMENT;  // out of order
    return disk.Write(staged, bytes, len, true) < 0 ? KOS_SC_E_IO : KOS_SC_OK;
}

int32_t Commit(Disk& disk, const char* name, uint8_t* scratch) {
    char staged[40], live[40], old[40];
    if (!PathOf(name, "new", staged) || !PathOf(name, "kcs", live) || !PathOf(name, "old", old))
        return KOS_SC_E_ARGUMENT;
    uint32_t size = 0;
    int32_t r = ReadRecord(disk, staged, scratch, size);
    if (r < 0) {
        (void)disk.Remove(staged);
        return r == KOS_SC_E_NOT_FOUND ? KOS_SC_E_ARGUMENT : r;
    }
    // A record left as NAME.old alone is the live one (Load puts it back)
    if (!Exists(disk, live) && Exists(disk, old) && disk.Rename(old, live) < 0) return KOS_SC_E_IO;
    bool moved = false;
    if (Exists(disk, live)) {
        if (Exists(disk, old) && disk.Remove(old) < 0) return KOS_SC_E_IO;
        if (disk.Rename(live, old) < 0) return KOS_SC_E_IO;
        moved = true;
    }
    auto rollback = [&]() {
        if (moved) (void)disk.Rename(old, live);
        return KOS_SC_E_IO;
    };
    if (disk.Rename(staged, live) < 0) return rollback();
    r = ReadRecord(disk, live, scratch, size);
    if (r < 0) {
        // The new record did not land whole: take it away, put the old one back
        if (disk.Remove(live) < 0) return KOS_SC_E_IO;
        return rollback();
    }
    if (moved) (void)disk.Remove(old);   // if it stays, the live record still wins
    return KOS_SC_OK;
}

int32_t Abort(Disk& disk, const char* name) {
    char staged[40];
    if (!PathOf(name, "new", staged)) return KOS_SC_E_ARGUMENT;
    if (!Exists(disk, staged)) return KOS_SC_OK;
    return disk.Remove(staged) < 0 ? KOS_SC_E_IO : KOS_SC_OK;
}

int32_t Load(Disk& disk, const char* name, uint8_t* scratch, uint32_t& size) {
    char live[40], old[40];
    if (!PathOf(name, "kcs", live) || !PathOf(name, "old", old)) return KOS_SC_E_ARGUMENT;
    if (!Exists(disk, live) && Exists(disk, old) && disk.Rename(old, live) < 0) return KOS_SC_E_IO;
    return ReadRecord(disk, live, scratch, size);
}

int32_t Stamp(Disk& disk, const char* name, uint32_t& checksum) {
    char live[40], old[40];
    if (!PathOf(name, "kcs", live) || !PathOf(name, "old", old)) return KOS_SC_E_ARGUMENT;
    if (!Exists(disk, live) && Exists(disk, old) && disk.Rename(old, live) < 0) return KOS_SC_E_IO;
    uint32_t size = 0;
    const int32_t r = disk.Size(live, size);
    if (r < 0) return r;
    kos_cert_head_t h;
    if (size < sizeof h || disk.Read(live, reinterpret_cast<uint8_t*>(&h), sizeof h) != int32_t(sizeof h))
        return KOS_SC_E_FORMAT;
    checksum = h.checksum;
    return KOS_SC_OK;
}

int32_t Remove(Disk& disk, const char* name) {
    char paths[3][40];
    if (!PathOf(name, "kcs", paths[0]) || !PathOf(name, "old", paths[1]) || !PathOf(name, "new", paths[2]))
        return KOS_SC_E_ARGUMENT;
    bool any = false;
    for (auto& p : paths)
        if (Exists(disk, p)) {
            if (disk.Remove(p) < 0) return KOS_SC_E_IO;
            any = true;
        }
    return any ? KOS_SC_OK : KOS_SC_E_NOT_FOUND;
}

int32_t Name(Disk& disk, uint32_t index, char (&name)[20]) {
    uint32_t found = 0;
    char entry[64];
    for (uint32_t i = 0;; ++i) {
        const int32_t r = disk.Entry(kFolder, i, entry, sizeof entry);
        if (r < 0) return r;
        uint32_t n = 0;
        while (entry[n]) ++n;
        if (n < 5 || n - 4 > KOS_CERT_NAME_MAX) continue;
        if (Fold(entry[n - 4]) != '.' || Fold(entry[n - 3]) != 'k' || Fold(entry[n - 2]) != 'c' ||
            Fold(entry[n - 1]) != 's')
            continue;
        char candidate[20];
        for (uint32_t k = 0; k < n - 4; ++k) candidate[k] = Fold(entry[k]);
        candidate[n - 4] = 0;
        if (!kos_cert_name_ok(candidate)) continue;
        if (found++ == index) {
            for (uint32_t k = 0; k < sizeof name; ++k) name[k] = k <= n - 4 ? candidate[k] : 0;
            return KOS_SC_OK;
        }
    }
}

}  // namespace kos::lib::cert_store
