#pragma once
// GPT partition tables and the KOs data partition (#389, tracker #378).
//
// The x86-64 kernel writes to a disk in two cases only (blk64.hpp has the
// first): a test disk's scratch sector, and the inside of a *KOs data
// partition*. That is a GPT partition whose
//   - header is valid: "EFI PART", revision 1.0, header size 92..512, its
//     CRC32, its own LBA 1, a partition array inside the disk with its CRC32;
//   - type GUID is kDataType (made for KOs, no other system uses it);
//   - name is "KOS64DATA";
//   - range is inside the header's usable area and the disk.
// tools/x64_efi_image.py makes it. A real disk carries no such partition,
// so it is never written; any check that fails leaves the disk read-only.
//
// Pure: the kernel and the host tests run the same code.
#include <common/types.hpp>

namespace kos::x64drv::gpt {
using kos::common::uint8_t;
using kos::common::uint16_t;
using kos::common::uint32_t;
using kos::common::uint64_t;

constexpr uint32_t kSector = 512;
constexpr uint32_t kMaxEntries = 128, kEntryMin = 128;
// 4B4F5336-3634-4441-5441-4B4F53363464 ("KOS64DATAKOS64d"), as stored (mixed endian)
constexpr uint8_t kDataType[16] = {0x36, 0x53, 0x4F, 0x4B, 0x34, 0x36, 0x41, 0x44,
                                   0x54, 0x41, 0x4B, 0x4F, 0x53, 0x36, 0x34, 0x64};
constexpr uint8_t kEspType[16] = {0x28, 0x73, 0x2A, 0xC1, 0x1F, 0xF8, 0xD2, 0x11,
                                  0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B};
constexpr char kDataName[] = "KOS64DATA";

inline uint32_t Crc32(const uint8_t* p, uint64_t n, uint32_t crc = 0) {
    crc = ~crc;
    for (uint64_t i = 0; i < n; ++i) {
        crc ^= p[i];
        for (int k = 0; k < 8; ++k) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}
inline uint32_t Rd32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
inline uint64_t Rd64(const uint8_t* p) { return uint64_t(Rd32(p)) | uint64_t(Rd32(p + 4)) << 32; }

enum class Error : uint8_t {
    Ok, NoSignature, Revision, HeaderSize, HeaderCrc, NotLba1, BadArea, BadArray, ArrayCrc,
};
inline const char* ErrorText(Error e) {
    switch (e) {
    case Error::Ok: return "valid";
    case Error::NoSignature: return "no GPT header";
    case Error::Revision: return "unknown revision";
    case Error::HeaderSize: return "bad header size";
    case Error::HeaderCrc: return "header CRC32 wrong";
    case Error::NotLba1: return "header not at LBA 1";
    case Error::BadArea: return "usable area outside the disk";
    case Error::BadArray: return "partition array outside the disk";
    case Error::ArrayCrc: return "partition array CRC32 wrong";
    }
    return "?";
}

struct Header {
    uint64_t first_usable = 0, last_usable = 0, array_lba = 0;
    uint32_t entries = 0, entry_size = 0, array_crc = 0;
    // Sectors the array takes
    uint64_t ArraySectors() const { return (uint64_t(entries) * entry_size + kSector - 1) / kSector; }
};

// LBA 1 of a disk of `sectors` sectors
inline Error ParseHeader(const uint8_t* s, uint64_t sectors, Header& h) {
    static const uint8_t sig[8] = {'E', 'F', 'I', ' ', 'P', 'A', 'R', 'T'};
    for (int i = 0; i < 8; ++i)
        if (s[i] != sig[i]) return Error::NoSignature;
    if (Rd32(s + 8) != 0x00010000u) return Error::Revision;
    const uint32_t size = Rd32(s + 12);
    if (size < 92 || size > kSector) return Error::HeaderSize;
    uint8_t copy[kSector];
    for (uint32_t i = 0; i < size; ++i) copy[i] = s[i];
    copy[16] = copy[17] = copy[18] = copy[19] = 0;
    if (Crc32(copy, size) != Rd32(s + 16)) return Error::HeaderCrc;
    if (Rd64(s + 24) != 1) return Error::NotLba1;
    h.first_usable = Rd64(s + 40);
    h.last_usable = Rd64(s + 48);
    h.array_lba = Rd64(s + 72);
    h.entries = Rd32(s + 80);
    h.entry_size = Rd32(s + 84);
    h.array_crc = Rd32(s + 88);
    if (h.first_usable < 2 || h.last_usable < h.first_usable || h.last_usable >= sectors) return Error::BadArea;
    if (!h.entries || h.entries > kMaxEntries || h.entry_size < kEntryMin || h.entry_size > 1024 ||
        h.entry_size % 8 || h.array_lba < 2 || h.array_lba >= sectors || h.ArraySectors() > sectors - h.array_lba)
        return Error::BadArray;
    // The array must not overlap the usable area
    if (h.array_lba + h.ArraySectors() > h.first_usable && h.array_lba <= h.last_usable) return Error::BadArray;
    return Error::Ok;
}

struct Partition {
    bool found = false;
    uint32_t index = 0;
    uint64_t first = 0, last = 0;     // inclusive LBAs
    uint64_t Sectors() const { return last - first + 1; }
};

inline bool SameGuid(const uint8_t* a, const uint8_t* b) {
    for (int i = 0; i < 16; ++i)
        if (a[i] != b[i]) return false;
    return true;
}
// The entry's UTF-16LE name equals an ASCII name (the rest NUL)
inline bool NameIs(const uint8_t* e, const char* name) {
    uint32_t i = 0;
    for (; name[i]; ++i)
        if (e[56 + 2 * i] != uint8_t(name[i]) || e[57 + 2 * i] != 0) return false;
    return i < 36 && e[56 + 2 * i] == 0 && e[57 + 2 * i] == 0;
}

// The array (h.ArraySectors() sectors read from h.array_lba): its CRC32,
// then the first partition of `type` (and `name` when given) inside the
// usable area
inline Error FindPartition(const Header& h, const uint8_t* array, const uint8_t* type, const char* name,
                           Partition& out) {
    out = Partition{};
    if (Crc32(array, uint64_t(h.entries) * h.entry_size) != h.array_crc) return Error::ArrayCrc;
    for (uint32_t i = 0; i < h.entries; ++i) {
        const uint8_t* e = array + uint64_t(i) * h.entry_size;
        if (!SameGuid(e, type)) continue;
        const uint64_t first = Rd64(e + 32), last = Rd64(e + 40);
        if (first < h.first_usable || last > h.last_usable || last < first) continue;
        if (name && !NameIs(e, name)) continue;
        out.found = true;
        out.index = i;
        out.first = first;
        out.last = last;
        return Error::Ok;
    }
    return Error::Ok;
}

// A write of [sector, sector + count) stays inside the partition
inline bool Inside(const Partition& p, uint64_t sector, uint64_t count) {
    return p.found && count && sector >= p.first && sector <= p.last && count <= p.last - sector + 1;
}

}  // namespace kos::x64drv::gpt
