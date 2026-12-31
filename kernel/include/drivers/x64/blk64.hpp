#pragma once
// x86-64 reference storage (#388): virtio-blk requests and the test disk.
//
// - virtio-blk (VIRTIO 1.0, 5.2) over the shared transport of
//   drivers/virtio/virtio_pci.hpp: a request is a chain of three buffers,
//   the header (type, sector) the device reads, the data, the status byte
//   it writes. Its configuration: the capacity in 512-byte sectors and, when
//   offered, the block size; VIRTIO_BLK_F_RO makes it read-only.
// - The test disk: this kernel writes to no disk it does not know. A disk
//   is written only when its sector 0 says it is a KOs x86-64 test disk
//   that allows it, and only its one scratch sector. Every other sector of
//   every disk is only read. Physical disks are never written (a real disk
//   carries no such header).
//
// Pure: kernel/arch/x86_64/drivers64.cpp and the host tests run the same code.
#include <common/types.hpp>

namespace kos::x64drv::blk {
using kos::common::uint8_t;
using kos::common::uint16_t;
using kos::common::uint32_t;
using kos::common::uint64_t;

constexpr uint32_t kSector = 512;
constexpr uint16_t kDeviceModern = 0x1042, kDeviceTransitional = 0x1001;

// Features (5.2.3)
constexpr uint64_t kFeatureSizeMax = 1ull << 1, kFeatureSegMax = 1ull << 2, kFeatureRo = 1ull << 5;
constexpr uint64_t kFeatureBlkSize = 1ull << 6, kFeatureFlush = 1ull << 9;

// Request types and status (5.2.6)
constexpr uint32_t kIn = 0, kOut = 1, kFlush = 4, kGetId = 8;
constexpr uint8_t kOk = 0, kIoErr = 1, kUnsupported = 2;

struct __attribute__((packed)) Header {
    uint32_t type;
    uint32_t reserved;
    uint64_t sector;
};
static_assert(sizeof(Header) == 16, "virtio_blk_req header");

inline uint32_t Rd32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
inline uint64_t Rd64(const uint8_t* p) { return uint64_t(Rd32(p)) | uint64_t(Rd32(p + 4)) << 32; }

// The device's configuration (its first 24 bytes)
struct Geometry {
    uint64_t sectors = 0;       // capacity in 512-byte units
    uint32_t block = 512;       // the logical block size when offered
    bool read_only = false;
};
inline Geometry ParseConfig(const uint8_t (&cfg)[24], uint64_t features) {
    Geometry g;
    g.sectors = Rd64(cfg);
    if (features & kFeatureBlkSize) {
        const uint32_t b = Rd32(cfg + 20);
        if (b >= 512 && b <= 65536 && !(b & (b - 1))) g.block = b;
    }
    g.read_only = (features & kFeatureRo) != 0;
    return g;
}

// A request of `count` sectors at `sector` fits the disk and one page of data
inline bool InRange(const Geometry& g, uint64_t sector, uint32_t count) {
    if (!count || count > 8) return false;
    return sector < g.sectors && count <= g.sectors - sector;
}

// ---- the test disk (sector 0), written by tools/x64_desktop_test.py

constexpr char kMagic[16] = {'K', 'O', 'S', '6', '4', ' ', 'T', 'E', 'S', 'T', ' ', 'D', 'I', 'S', 'K', 0};
constexpr uint32_t kVersion = 1;
constexpr uint32_t kMaxPattern = 256;   // sectors 1..pattern are a known pattern

struct TestDisk {
    bool valid = false;         // the header is a KOs test disk's, version 1
    uint32_t pattern = 0;       // sectors 1..pattern hold PatternByte()
    bool writable = false;      // it allows the scratch sector to be written
    uint64_t scratch = 0;       // that one sector
};

// Sector 0: magic[16], version, pattern sectors, writable (0/1), scratch
// sector, then a checksum: the sum of those 32 bytes as uint32
inline TestDisk ParseTestDisk(const uint8_t* s0, uint64_t sectors) {
    TestDisk t;
    for (int i = 0; i < 16; ++i)
        if (s0[i] != uint8_t(kMagic[i])) return t;
    uint32_t sum = 0;
    for (int i = 0; i < 32; ++i) sum += s0[i];
    if (Rd32(s0 + 32) != sum || Rd32(s0 + 16) != kVersion) return t;
    const uint32_t pattern = Rd32(s0 + 20), writable = Rd32(s0 + 24), scratch = Rd32(s0 + 28);
    if (pattern > kMaxPattern || uint64_t(pattern) + 1 > sectors || writable > 1) return t;
    if (writable && (scratch <= pattern || scratch >= sectors)) return t;   // never over the pattern or sector 0
    t.valid = true;
    t.pattern = pattern;
    t.writable = writable == 1;
    t.scratch = scratch;
    return t;
}
inline uint8_t PatternByte(uint64_t sector, uint32_t i) { return uint8_t(sector * 31u + i * 7u + 0x5A); }

// The only write this kernel makes to a disk
inline bool MayWrite(const TestDisk& t, const Geometry& g, uint64_t sector, uint32_t count) {
    return t.valid && t.writable && !g.read_only && count == 1 && sector == t.scratch && InRange(g, sector, count);
}

}  // namespace kos::x64drv::blk
