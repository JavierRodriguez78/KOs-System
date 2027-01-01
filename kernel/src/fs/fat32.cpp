#include <fs/fat32.hpp>
#include <console/tty.hpp>
#include <console/logger.hpp>
#include <lib/string.hpp>
#include <lib/stdio.hpp>
#include <memory/heap.hpp>
#include <process/thread_manager.hpp>

using namespace kos::fs;
using namespace kos::drivers;
using namespace kos::common;
using namespace kos::console;
using namespace kos::lib;

static TTY tty;
namespace kos { namespace sys { uint32_t CurrentListFlags(); } }

// Whole clusters are read through a scratch buffer. The i386 kernel keeps
// it at a fixed physical address it maps one to one; the x86-64 kernel has
// no such mapping (its low half belongs to processes), so it is a buffer of
// its own there (#389). Clusters larger than the buffer are refused.
namespace {
#if defined(__x86_64__)
constexpr uint32_t kClusterScratchBytes = 64 * 1024;
alignas(16) uint8_t g_cluster_scratch[kClusterScratchBytes];
inline uint8_t* ClusterScratch() { return g_cluster_scratch; }
#else
constexpr uint32_t kClusterScratchBytes = 64 * 1024;
inline uint8_t* ClusterScratch() { return (uint8_t*)0x30000; }
#endif
}

static inline void RecordDiskReadBytes(int32_t n) {
    if (n <= 0 || !kos::process::g_thread_manager) return;
    uint32_t tid = kos::process::ThreadManagerAPI::GetCurrentThreadId();
    if (tid) kos::process::g_thread_manager->RecordThreadDiskIO(tid, (uint32_t)n, 0);
}

static inline void RecordDiskWriteBytes(int32_t n) {
    if (n <= 0 || !kos::process::g_thread_manager) return;
    uint32_t tid = kos::process::ThreadManagerAPI::GetCurrentThreadId();
    if (tid) kos::process::g_thread_manager->RecordThreadDiskIO(tid, 0, (uint32_t)n);
}

// Debug helpers to print hex values >8 bits using TTY's 8-bit WriteHex
static void printHex16(uint16_t v) {
    tty.Write("0x");
    tty.WriteHex((uint8_t)((v >> 8) & 0xFF));
    tty.WriteHex((uint8_t)(v & 0xFF));
}

static void printHex32(uint32_t v) {
    tty.Write("0x");
    tty.WriteHex((uint8_t)((v >> 24) & 0xFF));
    tty.WriteHex((uint8_t)((v >> 16) & 0xFF));
    tty.WriteHex((uint8_t)((v >> 8) & 0xFF));
    tty.WriteHex((uint8_t)(v & 0xFF));
}

kos::fs::FAT32::FAT32(BlockDevice* dev)
    : dev(dev), volumeStartLBA(0), fatStartLBA(0), dataStartLBA(0), mountedFlag(false) {
    bpb = {};
}

kos::fs::FAT32::~FAT32() {}

bool FAT32::ReadSector(uint32_t lba, uint8_t* buf) {
    return dev->ReadSectors(lba, 1, buf);
}

bool FAT32::WriteSector(uint32_t lba, const uint8_t* buf) {
    return dev->WriteSectors(lba, 1, const_cast<uint8_t*>(buf));
}

bool FAT32::ReadSectors(uint32_t lba, uint32_t count, uint8_t* buf) {
    return dev->ReadSectors(lba, count, buf);
}

bool FAT32::WriteSectors(uint32_t lba, uint32_t count, const uint8_t* buf) {
    return dev->WriteSectors(lba, (uint8_t)count, const_cast<uint8_t*>(buf));
}

uint32_t FAT32::DetectFAT32PartitionStart() {
    uint8_t mbr[512];
    if (!ReadSector(0, mbr)) {
        tty.Write("FAT32: Error leyendo MBR (LBA 0)\n");
        return 0;
    }
    // Dump primeros bytes del MBR para depurar
    if (Logger::IsDebugEnabled()) {
        tty.Write("FAT32: Dump MBR[0..32) en LBA 0\n");
        for (int32_t i = 0; i < 32; ++i) { 
            tty.WriteHex(mbr[i]); 
            tty.PutChar(' ');
        }
        tty.PutChar('\n');
        tty.Write("FAT32: MBR firma (510,511): "); 
        tty.WriteHex(mbr[510]); 
        tty.PutChar(' '); 
        tty.WriteHex(mbr[511]); 
        tty.PutChar('\n');
    }
    bool bootSig = (mbr[510] == 0x55 && mbr[511] == 0xAA);
    bool hasPartitions = false;
    // MBR partition table at 446, four entries of 16 bytes each
    uint32_t fat32LBA = 0xFFFFFFFF; // marcador: MBR presente pero sin FAT32
    for (int32_t i = 0; i < 4; ++i) {
        int off = 446 + i * 16;
        uint8_t type = mbr[off + 4];
        if (type != 0x00) hasPartitions = true;
        uint32_t lbaStartDbg = (uint32_t)mbr[off + 8] |
                                    ((uint32_t)mbr[off + 9] << 8) |
                                    ((uint32_t)mbr[off + 10] << 16) |
                                    ((uint32_t)mbr[off + 11] << 24);
        if(Logger::IsDebugEnabled()){
            tty.Write("FAT32: Particion "); 
            tty.WriteHex((uint8_t)i); 
            tty.Write(": tipo="); 
            tty.WriteHex(type); 
            tty.Write(" startLBA=");
            printHex32(lbaStartDbg); 
            tty.PutChar('\n');
        }
        // Considerar particiones FAT clásicas: 0x01,0x04,0x06,0x0E, y FAT32 0x0B,0x0C
        if (type == 0x01 || type == 0x04 || type == 0x06 || type == 0x0E || type == 0x0B || type == 0x0C) {
            uint32_t lbaStart = lbaStartDbg;
            // Leer el boot sector de la partición y comprobar si es FAT32
            uint8_t bs[512];
            if (!ReadSector(lbaStart, bs)) {
                tty.Write("FAT32: No se pudo leer boot sector de particion en LBA "); printHex32(lbaStart); tty.PutChar('\n');
                continue;
            }
            if (!(bs[510] == 0x55 && bs[511] == 0xAA)) {
                tty.Write("FAT32: Boot sector sin firma 0x55AA en LBA "); printHex32(lbaStart); tty.PutChar('\n');
                continue;
            }
            // FS type string para FAT32 en offset 0x52 (82)
            bool isFAT32 = (bs[82] == 'F' && bs[83] == 'A' && bs[84] == 'T' && bs[85] == '3' && bs[86] == '2');
            if (isFAT32) {
                tty.Write("FAT32: Partición FAT32 encontrada en LBA "); printHex32(lbaStart); tty.PutChar('\n');
                return lbaStart;
            } else {
                // No es FAT32 (posible FAT12/16); continuar buscando
                fat32LBA = 0xFFFFFFFF;
            }
        }
    }
    if (bootSig && hasPartitions) {
        if (Logger::IsDebugEnabled()) {
            tty.Write("FAT32: MBR presente pero sin particiones FAT32. (Se detectó p.ej. FAT16 tipo 0x06)\n");
        }
        return 0xFFFFFFFF; // no intentar superfloppy si hay MBR válido
    }
    tty.Write("FAT32: No hay MBR (o sin entradas), intentando superfloppy en LBA 0\n");
    return 0; // superfloppy
}

bool FAT32::Mount() {
    uint8_t sector[512];
    // Detect partition; if none, assume superfloppy (volume at LBA 0)
    volumeStartLBA = DetectFAT32PartitionStart();
    if (volumeStartLBA == 0xFFFFFFFF) {
        if (Logger::IsDebugEnabled()) {
            tty.Write("FAT32: Abortando montaje: no hay particion FAT32 y MBR existe\n");
        }
        return false;
    }
    if (!ReadSector(volumeStartLBA, sector)) {
        tty.Write("FAT32: Error leyendo BPB en volumen LBA ");
        printHex32(volumeStartLBA);
        tty.PutChar('\n');
        return false;
    }
    // Hexdump primeros 64 bytes del sector leído
    tty.Write("FAT32: Dump BPB[0..64) en LBA "); printHex32(volumeStartLBA); tty.PutChar('\n');
    for (int i = 0; i < 64; ++i) {
        tty.WriteHex(sector[i]);
        tty.PutChar(' ');
    }
    tty.PutChar('\n');

    // Comprobaciones básicas de Boot Sector
    uint8_t sigLo = sector[510];
    uint8_t sigHi = sector[511];
    tty.Write("FAT32: Firma boot sector (esperado 0x55 0xAA): ");
    tty.WriteHex(sigLo); tty.PutChar(' '); tty.WriteHex(sigHi); tty.PutChar('\n');
    if (!(sigLo == 0x55 && sigHi == 0xAA)) {
        tty.Write("FAT32: Firma del boot sector inválida. No es un volumen FAT válido en LBA ");
        printHex32(volumeStartLBA); tty.PutChar('\n');
        return false;
    }
    uint8_t j0 = sector[0];
    uint8_t j2 = sector[2];
    tty.Write("FAT32: Salto inicial: "); 
    tty.WriteHex(j0); 
    tty.PutChar(' '); 
    tty.WriteHex(j2); 
    tty.PutChar('\n');
    // Tipo FS string para FAT32 en offset 82 (0x52), 8 bytes
    tty.Write("FAT32: FS type string en 0x52: ");
    for (int32_t i = 0; i < 8; ++i) {
        int8_t c = (int8_t)sector[82 + i];
        if (c >= 32 && c <= 126) tty.PutChar(c); else tty.PutChar('.');
    }
    tty.PutChar('\n');
    // Si estamos en modo superfloppy y no es FAT32, abortar
    if (volumeStartLBA == 0) {
        bool isFAT32 = (sector[82] == 'F' && sector[83] == 'A' && sector[84] == 'T' && sector[85] == '3' && sector[86] == '2');
        if (!isFAT32) {
            tty.Write("FAT32: Superfloppy en LBA 0 no es FAT32. Abortando.\n");
            return false;
        }
    }

    // Parse BPB (offsets per FAT32 spec)
    bpb.bytesPerSector   = sector[11] | (sector[12] << 8);
    bpb.sectorsPerCluster= sector[13];
    bpb.reservedSectors  = sector[14] | (sector[15] << 8);
    bpb.numFATs          = sector[16];
    bpb.sectorsPerFAT    = (uint32_t)sector[36] | ((uint32_t)sector[37] << 8) | ((uint32_t)sector[38] << 16) | ((uint32_t)sector[39] << 24);
    bpb.rootCluster      = (uint32_t)sector[44] | ((uint32_t)sector[45] << 8) | ((uint32_t)sector[46] << 16) | ((uint32_t)sector[47] << 24);
    // Total sectors (FAT32: 32-bit at offset 32)
    bpb.totalSectors     = (uint32_t)sector[32] | ((uint32_t)sector[33] << 8) | ((uint32_t)sector[34] << 16) | ((uint32_t)sector[35] << 24);

    fsInfoSector = uint16_t(sector[48]) | (uint16_t(sector[49]) << 8);
    backupBootSector = uint16_t(sector[50]) | (uint16_t(sector[51]) << 8);
    mirroredFat = !(sector[40] & 0x80);
    fsInfoInvalidated = false;
    writeBlocked = false;
    fatStartLBA = volumeStartLBA + bpb.reservedSectors;
    dataStartLBA = fatStartLBA + bpb.numFATs * bpb.sectorsPerFAT;

    // Debug BPB and layout
    tty.Write("FAT32: BPB bytes/sector="); 
    printHex16(bpb.bytesPerSector); 
    tty.PutChar('\n');
    tty.Write("FAT32: BPB sectores/cluster="); 
    tty.WriteHex(bpb.sectorsPerCluster); 
    tty.PutChar('\n');
    tty.Write("FAT32: BPB reservados="); 
    printHex16(bpb.reservedSectors); 
    tty.PutChar('\n');
    tty.Write("FAT32: BPB numFATs="); 
    tty.WriteHex(bpb.numFATs); 
    tty.PutChar('\n');
    tty.Write("FAT32: BPB sectoresPorFAT="); 
    printHex32(bpb.sectorsPerFAT); 
    tty.PutChar('\n');
    tty.Write("FAT32: BPB rootCluster="); 
    printHex32(bpb.rootCluster); 
    tty.PutChar('\n');
    tty.Write("FAT32: volumenLBA="); 
    printHex32(volumeStartLBA); 
    tty.PutChar('\n');
    tty.Write("FAT32: fatStartLBA="); 
    printHex32(fatStartLBA); 
    tty.PutChar('\n');
    tty.Write("FAT32: dataStartLBA="); 
    printHex32(dataStartLBA); 
    tty.PutChar('\n');

    if (bpb.bytesPerSector != 512 || bpb.sectorsPerCluster == 0) {
        tty.Write("FAT32: BPB inválido (bytes/sector != 512 o sectores/cluster == 0)\n");
        tty.Write("FAT32: bytes/sector="); 
        printHex16(bpb.bytesPerSector); 
        tty.Write(" spc="); 
        tty.WriteHex(bpb.sectorsPerCluster); 
        tty.PutChar('\n');
        tty.Write("FAT32: numFATs="); 
        tty.WriteHex(bpb.numFATs); 
        tty.Write(" reservados="); 
        printHex16(bpb.reservedSectors); 
        tty.PutChar('\n');
        return false;
    }
    mountedFlag = true;
#ifdef KOS_VFAT_READ_TEST
    TestAliasPlanning();
    TestCreation();
    TestMutations();
#endif
    return true;
}

uint32_t FAT32::ClusterToLBA(uint32_t cluster) {
    return dataStartLBA + (cluster - 2) * bpb.sectorsPerCluster;
}

bool FAT32::ReadCluster(uint32_t cluster, uint8_t* buf) {
    return ReadSectors(ClusterToLBA(cluster), bpb.sectorsPerCluster, buf);
}

uint32_t FAT32::ClusterLimit() const {
    const uint64_t overhead = uint64_t(bpb.reservedSectors) + uint64_t(bpb.numFATs) * bpb.sectorsPerFAT;
    if (!bpb.sectorsPerCluster || !bpb.numFATs ||
        overhead >= bpb.totalSectors || uint64_t(volumeStartLBA) + bpb.totalSectors > 0x100000000ull) return 0;
    uint32_t limit = (bpb.totalSectors - uint32_t(overhead)) / bpb.sectorsPerCluster;
    limit = limit >= 0x0fffffeeu ? 0x0ffffff0u : limit + 2;
    const uint64_t fatEntries = uint64_t(bpb.sectorsPerFAT) * 128;
    return fatEntries < limit ? uint32_t(fatEntries) : limit;
}

bool FAT32::ReadFatLink(uint32_t cluster, uint32_t& next) {
    if (cluster < 2 || cluster >= ClusterLimit()) return false;
    const uint32_t off = cluster * 4;
    uint8_t bytes[512];
    if (!ReadSector(fatStartLBA + off/512,bytes)) return false;
    const auto* p = bytes + off%512;
    next = (uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24)) & 0x0fffffffu;
    return true;
}

uint32_t FAT32::NextCluster(uint32_t cluster) {
    uint32_t next;
    return ReadFatLink(cluster,next) ? next : 0x0fffffffu;
}

bool FAT32::BeginWrite() {
    if (writeBlocked || bpb.numFATs > 2 || ClusterLimit() <= 2 || !mirroredFat) return false;
    if (fsInfoInvalidated) return true;
    // FSInfo is an optional cache, not allocation metadata. Mark free count
    // and allocation hint unknown; the next OS can recalculate them.
    const auto invalidate = [&](uint32_t rel) {
        if (!rel || rel >= bpb.reservedSectors) return true;
        uint8_t bytes[512];
        if (!ReadSector(volumeStartLBA+rel,bytes)) return false;
        if (bytes[0]!=0x52 || bytes[1]!=0x52 || bytes[2]!=0x61 || bytes[3]!=0x41 ||
            bytes[484]!=0x72 || bytes[485]!=0x72 || bytes[486]!=0x41 || bytes[487]!=0x61 ||
            bytes[510]!=0x55 || bytes[511]!=0xaa) return true;
        bool dirty = false;
        for (unsigned i=488;i<496;++i) {
            if (bytes[i] != 0xff) dirty = true;
            bytes[i] = 0xff;
        }
        return !dirty || WriteSector(volumeStartLBA+rel,bytes);
    };
    fsInfoInvalidated = invalidate(fsInfoSector) &&
        (!backupBootSector || !fsInfoSector || invalidate(uint32_t(backupBootSector)+fsInfoSector));
    return fsInfoInvalidated;
}

bool FAT32::UpdateFAT(uint32_t cluster, uint32_t value) {
    if (cluster < 2 || cluster >= ClusterLimit() || !BeginWrite()) return false;
    const uint32_t offset = cluster * 4;
    const uint32_t lba = fatStartLBA + offset/512;
    const uint32_t index = offset%512;
    uint8_t before[2][512], edit[512];
    for (unsigned i=0;i<bpb.numFATs;++i)
        if (!ReadSector(lba+i*bpb.sectorsPerFAT,before[i])) return false;
    for (unsigned i=0;i<bpb.numFATs;++i) {
        String::memmove(edit,before[i],sizeof(edit));
        for (unsigned j=0;j<3;++j) edit[index+j] = uint8_t(value>>(j*8));
        edit[index+3] = (before[i][index+3]&0xf0) | ((value>>24)&0x0f);
        if (!WriteSector(lba+i*bpb.sectorsPerFAT,edit)) {
            do {
                if (!WriteSector(lba+i*bpb.sectorsPerFAT,before[i])) writeBlocked = true;
            } while (i-- != 0);
            return false;
        }
    }
    return true;
}

bool FAT32::WriteCluster(uint32_t cluster, const uint8_t* buf) {
    return WriteSectors(ClusterToLBA(cluster), bpb.sectorsPerCluster, buf);
}

uint32_t FAT32::AllocateCluster() {
    if (!BeginWrite()) return 0;
#ifdef KOS_VFAT_READ_TEST
    if (allocationBudgetForTest==0) return 0;
#endif
    const uint32_t limit = ClusterLimit();
    uint8_t sec[512];
    uint32_t loaded = 0xffffffffu;
    uint32_t cl = (allocHint >= 2 && allocHint < limit) ? allocHint : 2;
    for (uint32_t n=2; n<limit; ++n,++cl) {
        if (cl == limit) cl=2;
        const uint32_t offset=cl*4;
        const uint32_t lba = fatStartLBA+offset/512;
        if (lba!=loaded) {
            if (!ReadSector(lba,sec)) return 0;
            loaded=lba;
        }
        const uint8_t* e=sec+offset%512;
        if (e[0] || e[1] || e[2] || (e[3]&0x0f)) continue;
        if (!UpdateFAT(cl,0x0fffffffu)) return 0;
        allocHint=cl+1;
#ifdef KOS_VFAT_READ_TEST
        if (allocationBudgetForTest>0) --allocationBudgetForTest;
#endif
        return cl;
    }
    return 0;
}

void FAT32::ReleaseNewChain(uint32_t start) {
    if (!start || writeBlocked) return;
    const uint32_t limit = ClusterLimit();
    for (uint32_t steps=2, cl=start; steps<limit; ++steps) {
        uint32_t next;
        if (!ReadFatLink(cl,next) || !UpdateFAT(cl,0)) break;
        if (next >= 0x0ffffff8u) return;
        cl=next;
    }
    // This chain was allocated by this operation. Failure here means
    // recovery is incomplete; avoid making any further metadata changes.
    writeBlocked=true;
}

void FAT32::PackShortName11(const int8_t* name83, uint8_t out11[11], bool& okIs83, bool upperOnly) {
    // Convert NAME[.EXT] into padded 8 + 3 upper-case; never turn a long name into a different name.
    for (int i = 0; i < 11; ++i) out11[i] = ' ';
    okIs83 = true;
    int n = 0; int e = -1;
    for (int i = 0; name83 && name83[i]; ++i) {
        if (name83[i] == '.') { if (e >= 0) { okIs83 = false; break; } e = 0; continue; }
        int8_t c = name83[i];
        if (c >= 'a' && c <= 'z' && upperOnly) c = c - ('a' - 'A');
        // Basic allowed set; if not allowed, fail
        bool ok = vfat::AliasChar(static_cast<uint8_t>(c));
        if (!ok) { okIs83 = false; break; }
        if (e < 0) {
            if (n == 8) { okIs83 = false; break; }
            out11[n++] = (uint8_t)c;
        } else {
            if (e == 3) { okIs83 = false; break; }
            out11[8 + (e++)] = (uint8_t)c;
        }
    }
    if (!n || e == 0) okIs83 = false;
}

bool FAT32::InitDirCluster(uint32_t newDir, uint32_t parent) {
    if (newDir < 2 || newDir >= ClusterLimit()) return false;
    uint8_t sector[512]{};
    auto dot = [&](unsigned off, uint32_t cluster, bool up) {
        auto* e = sector+off;
        for (unsigned j=0;j<11;++j) e[j]=' ';
        e[0]='.';
        if (up) e[1]='.';
        e[11]=0x10;
        e[20]=uint8_t(cluster>>16); e[21]=uint8_t(cluster>>24);
        e[26]=uint8_t(cluster); e[27]=uint8_t(cluster>>8);
    };
    dot(0,newDir,false);
    dot(32,parent == bpb.rootCluster ? 0 : parent,true);
    uint32_t lba = ClusterToLBA(newDir);
    if (!WriteSector(lba,sector)) return false;
    for (unsigned j=0;j<64;++j) sector[j]=0;
    for (unsigned s=1;s<bpb.sectorsPerCluster;++s) if (!WriteSector(lba+s,sector)) return false;
    return true;
}

namespace {
template<class T> struct Scratch {
    T* p = static_cast<T*>(kos::memory::Heap::Alloc(sizeof(T)));
    ~Scratch() { if (p) kos::memory::Heap::Free(p); }
};

void WriteShortRecord(uint8_t* e, const uint8_t* alias, uint32_t first, uint32_t length, uint8_t attr) {
    for (unsigned j=0;j<32;++j) e[j]=0;
    for (unsigned j=0;j<11;++j) e[j]=alias[j];
    e[11]=attr;
    e[20]=uint8_t(first>>16); e[21]=uint8_t(first>>24);
    e[26]=uint8_t(first); e[27]=uint8_t(first>>8);
    for (unsigned j=0;j<4;++j) e[28+j]=uint8_t(length>>(8*j));
}
}

bool FAT32::LoadDirectoryGroup(uint32_t dir,const DirPosition& target,DirectoryGroup& out) {
    vfat::LongName decoder;
    uint8_t bytes[512];
    const uint32_t limit=ClusterLimit();
    unsigned previous=0;
    for (uint32_t cl=dir, visited=2; visited<limit; ++visited) {
        if (cl<2 || cl>=limit) return false;
        const uint32_t lba=ClusterToLBA(cl);
        for (unsigned s=0;s<bpb.sectorsPerCluster;++s) {
            if (!ReadSector(lba+s,bytes)) return false;
            for (unsigned off=0;off<512;off+=32) {
                const auto* e=bytes+off;
                if (!e[0]) return false;
                if (e[0]==0xe5) { previous=0; decoder.Reset(); continue; }
                if (e[11]==0x0f) {
                    if (previous<vfat::SlotCount) out.slots[previous]={lba+s,uint16_t(off)};
                    if (previous<=vfat::SlotCount) ++previous;
                    decoder.Add(e);
                    continue;
                }
                if (lba+s==target.lba && off==target.offset) {
                    if (e[11]&0x08) return false;
                    if (previous) {
                        // Never erase a malformed or unrelated LFN run.
                        int8_t validated[vfat::MaxNameBytes+1];
                        if (previous>vfat::SlotCount || decoder.total!=previous ||
                            !decoder.Decode(e,validated)) return false;
                    }
                    out.count=previous+1;
                    out.slots[previous]={lba+s,uint16_t(off)};
                    String::memmove(out.entry,e,sizeof(out.entry));
                    return true;
                }
                previous=0;
                decoder.Reset();
            }
        }
        uint32_t next;
        if (!ReadFatLink(cl,next) || next==cl || next>=0x0ffffff8u) return false;
        cl=next;
    }
    return false;
}

uint8_t* FAT32::StageDirectorySlot(DirectoryEdits& edits,const DirectorySlot& slot,unsigned& sectorIndex) {
    for (unsigned i=0;i<edits.count;++i) {
        if (edits.sectors[i].lba==slot.lba) {
            sectorIndex=i; return edits.sectors[i].after+slot.off;
        }
    }
    if (edits.count==DirectoryEdits::Capacity) return nullptr;
    auto& e=edits.sectors[edits.count];
    e.lba=slot.lba;
    if (!ReadSector(e.lba,e.before)) return nullptr;
    String::memmove(e.after,e.before,sizeof(e.before));
    sectorIndex=edits.count++;
    return e.after+slot.off;
}

bool FAT32::StageErase(DirectoryEdits& edits,const DirectoryGroup& group) {
    if (!group.count || group.count>vfat::SlotCount+1) return false;
    for (unsigned i=0;i<group.count;++i) {
        unsigned ignored;
        auto* e=StageDirectorySlot(edits,group.slots[i],ignored);
        if (!e) return false;
        e[0]=0xe5;
    }
    return true;
}

bool FAT32::CommitDirectoryEdits(DirectoryEdits& edits,unsigned aliasSector,unsigned dstSectors) {
    unsigned written[DirectoryEdits::Capacity], n=0;
    auto write = [&](unsigned i) {
        written[n++]=i; // the failed write may also have reached the device
        const auto& e=edits.sectors[i];
        const bool ok=WriteSector(e.lba,e.after);
#ifdef KOS_VFAT_READ_TEST
        if (ok && i==aliasSector && failPublishForTest) {
            failPublishForTest=false; // device reports an error after completion
            return false;
        }
        if (ok && i>=dstSectors && failEraseForTest) {
            failEraseForTest=false;
            return false;
        }
#endif
        return ok;
    };
    auto rollback = [&]() {
        while (n) {
            const auto& e=edits.sectors[written[--n]];
            if (!WriteSector(e.lba,e.before)) writeBlocked=true;
        }
        return false;
    };
    for (unsigned i=0;i<dstSectors;++i)
        if (i!=aliasSector && !write(i)) return rollback();
    if (aliasSector<dstSectors && !write(aliasSector)) return rollback();
    // Source-only sectors last; sectors shared with the destination were
    // edited once with both operations in the same after-image.
    for (unsigned i=dstSectors;i<edits.count;++i)
        if (!write(i)) return rollback();
    return true;
}

bool FAT32::StoreDirectoryRecord(uint32_t dir, const vfat::NamePlan& plan, const int8_t* name,
                                 unsigned length, uint32_t first, uint32_t size, uint8_t attr,const DirectoryGroup* source) {
    if (!BeginWrite()) return false;
    struct Work { uint16_t units[vfat::MaxUnits]; DirectorySlot slots[vfat::SlotCount+2]; DirectoryEdits edits; };
    Scratch<Work> scratch;
    if (!scratch.p) return false;
    auto& w=*scratch.p;
    unsigned units=0;
    if (plan.needsLfn && !vfat::Encode(name,length,w.units,units)) return false;
    const unsigned lfnSlots=(units+12)/13;
    const unsigned required=lfnSlots+1;
    const uint32_t limit=ClusterLimit();
    uint32_t oldTail=0, oldEnd=0, extension=0;
    auto detach = [&]() {
        if (extension && !writeBlocked) {
            if (UpdateFAT(oldTail,oldEnd)) ReleaseNewChain(extension);
            else writeBlocked=true;
        }
        return false;
    };
    uint8_t sector[512];
    uint32_t cl=dir;
    unsigned run=0, seen=0, visited=0;
    bool end=false, freeTail=false, ready=false, previousLfn=false;
    for (; cl>=2 && cl<limit && visited++<limit-2 && !ready;) {
        const auto lba=ClusterToLBA(cl);
        for (unsigned s=0;s<bpb.sectorsPerCluster && !ready;++s) {
            if (!ReadSector(lba+s,sector)) return detach();
            for (unsigned off=0;off<512;off+=32) {
                if (++seen>65536) return detach();
                if (freeTail && run==required) {
                    // Preserve the end marker after a newly occupied tail.
                    w.slots[run++]={lba+s,uint16_t(off)};
                    ready=true;
                    break;
                }
                const auto* e=sector+off;
                if (!e[0]) end=true;
                if (end || e[0]==0xe5) {
                    // Do not put an SFN directly after an orphan LFN, where
                    // its checksum could accidentally adopt that name.
                    if (!run && !lfnSlots && previousLfn) {
                        if (end) return detach();
                    } else {
                        w.slots[run++]={lba+s,uint16_t(off)};
                        if (end) freeTail=true;
                        if (run==required && (!freeTail || seen==65536)) { ready=true; break; }
                    }
                    previousLfn=false;
                } else {
                    run=0;
                    previousLfn=e[11]==0x0f;
                }
            }
        }
        if (ready) break;
        uint32_t next;
        if (!ReadFatLink(cl,next)) return detach();
        if (next >= 0x0ffffff8u) {
            // At true EOC, a full final sector does not need another cluster
            // merely to hold an end marker.
            if (run==required) { ready=true; break; }
            if (seen==65536) return detach();
            const uint32_t newCluster=AllocateCluster();
            if (!newCluster) return detach();
            for (unsigned j=0;j<512;++j) sector[j]=0;
            bool initialized=true;
            const auto dest=ClusterToLBA(newCluster);
            for (unsigned j=0;j<bpb.sectorsPerCluster;++j)
                if (!WriteSector(dest+j,sector)) { initialized=false; break; }
            if (!initialized || !UpdateFAT(cl,newCluster)) {
                ReleaseNewChain(newCluster);
                return detach();
            }
            if (!extension) { oldTail=cl; oldEnd=next; extension=newCluster; }
            next=newCluster;
            end=true;
        }
        if (next==cl) return detach();
        cl=next;
    }
    if (!ready) return detach();
    for (unsigned i=0;i<run;++i) {
        for (unsigned j=0;j<i;++j)
            if (w.slots[i].lba==w.slots[j].lba && w.slots[i].off==w.slots[j].off)
                return detach();   // the directory chain must not wrap on itself
    }
    unsigned aliasSectorIndex=0;
    w.edits.count=0;
    const uint8_t sum=vfat::Checksum(plan.alias);
    for (unsigned i=0;i<run;++i) {
        unsigned index;
        auto* e=StageDirectorySlot(w.edits,w.slots[i],index);
        if (!e) return detach();
        if (i==lfnSlots) {
            if (source) {
                // Preserve attributes, timestamps, size and data-chain
                // identity. The old alias case flags do not describe the new name.
                String::memmove(e,source->entry,sizeof(source->entry));
                for (unsigned j=0;j<11;++j) e[j]=plan.alias[j];
                e[12]=0;
            } else WriteShortRecord(e,plan.alias,first,size,attr);
            aliasSectorIndex=index;
        } else {
            for (unsigned j=0;j<32;++j) e[j]=0;
            if (i==required) continue;  // trailing end marker
            const unsigned ordinal=lfnSlots-i;
            e[0]=uint8_t(ordinal | (i==0 ? 0x40 : 0));
            e[11]=0x0f; e[13]=sum;
            for (unsigned j=0;j<13;++j) {
                const unsigned k=(ordinal-1)*13+j, off=vfat::UnitOffsets[j];
                const uint16_t value=k<units ? w.units[k] : k==units ? 0 : 0xffff;
                e[off]=uint8_t(value); e[off+1]=uint8_t(value>>8);
            }
        }
    }
    const unsigned dstSectors=w.edits.count;
    if (source && !StageErase(w.edits,*source)) return detach();
    return CommitDirectoryEdits(w.edits,aliasSectorIndex,dstSectors) || detach();
}

bool FAT32::WriteNewPayload(const uint8_t* data, uint32_t len, uint32_t& first) {
    first=0;
    uint32_t tail=0;
    uint8_t bytes[512];
    while (len) {
        const uint32_t cl=AllocateCluster();
        if (!cl) { ReleaseNewChain(first); return false; }
        if (!first) first=cl;
        if (tail && !UpdateFAT(tail,cl)) {
            ReleaseNewChain(cl);
            ReleaseNewChain(first);
            return false;
        }
        tail=cl;
        const auto lba=ClusterToLBA(cl);
        for (unsigned s=0;s<bpb.sectorsPerCluster;++s) {
            unsigned n=len<512 ? len : 512;
            for (unsigned j=0;j<n;++j) bytes[j]=data[j];
            for (unsigned j=n;j<512;++j) bytes[j]=0;
            if (!WriteSector(lba+s,bytes)) { ReleaseNewChain(first); return false; }
            data+=n; len-=n;
        }
    }
    return true;
}

bool FAT32::ReplacePayload(const FileLocation& file,const uint8_t* data,uint32_t len) {
    if (file.attr&0x11) return false;
    uint8_t original[512], work[512];
    if (!ReadSector(file.pos.lba,original)) return false;
    uint32_t first;
    if (!WriteNewPayload(data,len,first)) return false;
    String::memmove(work,original,sizeof(work));
    auto* entry=work+file.pos.offset;
    entry[20]=uint8_t(first>>16); entry[21]=uint8_t(first>>24);
    entry[26]=uint8_t(first); entry[27]=uint8_t(first>>8);
    for (unsigned j=0;j<4;++j) entry[28+j]=uint8_t(len>>(j*8));
    if (!WriteSector(file.pos.lba,work)) {
        if (!WriteSector(file.pos.lba,original)) writeBlocked=true;
        ReleaseNewChain(first);
        return false;
    }
    ReleaseNewChain(file.pos.first);
    return true;
}

bool FAT32::AppendPayload(const FileLocation& file, const uint8_t* data, uint32_t len) {
    if ((file.attr & 0x11) || len > 0xffffffffu-file.size) return false;
    if (!len) return true;
    const uint32_t bytes=bpb.sectorsPerCluster*512u;
    const uint32_t limit=ClusterLimit();
    uint32_t cl=file.pos.first, end=0;
    if (!cl && file.size) return false;
    const uint32_t clustersNeeded=file.size ? ((file.size-1)/bytes)+1 : 0;
    if (clustersNeeded >= limit) return false;
    if (cl) {
        for (uint32_t i=1;i<clustersNeeded;++i) {
            uint32_t next;
            if (!ReadFatLink(cl,next) || next<2 || next>=limit || next==cl) return false;
            cl=next;
        }
        if (!ReadFatLink(cl,end) || end<0x0ffffff8u) return false;
    }
    uint8_t original[512], work[512];
    if (!ReadSector(file.pos.lba,original)) return false;
    uint32_t written=0;
    if (cl && (!file.size || file.size%bytes)) {
        const uint32_t off=file.size%bytes;
        uint32_t pos=off%512;
        for (unsigned s=off/512;s<bpb.sectorsPerCluster && written<len;++s) {
            const uint32_t lba=ClusterToLBA(cl)+s;
            if (pos && !ReadSector(lba,work)) return false;
            unsigned n=len-written<512-pos ? len-written : 512-pos;
            for (unsigned j=0;j<n;++j) work[pos+j]=data[written+j];
            for (unsigned j=pos+n;j<512;++j) work[j]=0;
            if (!WriteSector(lba,work)) return false;
            pos=0;
            written+=n;
        }
    }
    uint32_t additional=0;
    if (!WriteNewPayload(data+written,len-written,additional)) return false;
    if (cl && additional && !UpdateFAT(cl,additional)) { ReleaseNewChain(additional); return false; }
    String::memmove(work,original,sizeof(work));
    auto* entry=work+file.pos.offset;
    if (!file.pos.first) {
        entry[20]=uint8_t(additional>>16); entry[21]=uint8_t(additional>>24);
        entry[26]=uint8_t(additional); entry[27]=uint8_t(additional>>8);
    }
    const uint32_t size=file.size+len;
    for (unsigned j=0;j<4;++j) entry[28+j]=uint8_t(size>>(j*8));
    if (WriteSector(file.pos.lba,work)) return true;
    if (!WriteSector(file.pos.lba,original)) writeBlocked=true;
    if (!writeBlocked && cl && additional && !UpdateFAT(cl,end)) writeBlocked=true;
    ReleaseNewChain(additional);
    return false;
}

vfat::NamePlanStatus FAT32::PlanCreation(uint32_t dir,const int8_t* name,unsigned len,vfat::NamePlan& plan) {
    // Preserve established 8.3 behavior for normal ASCII short spellings.
    // Longer or otherwise unrepresentable names retain their spelling via LFN.
    if (len <= 12) {
        int8_t copy[13]{};
        for (unsigned j=0;j<len;++j) copy[j]=name[j];
        uint8_t alias[11]; bool shortOnly;
        PackShortName11(copy,alias,shortOnly);
        if (shortOnly) {
            vfat::FormatAlias(alias,copy);
            unsigned n=0; while (copy[n]) ++n;
            return PrepareNewName(dir,copy,n,plan);
        }
    }
    return PrepareNewName(dir,name,len,plan);
}

int32_t FAT32::WriteFile(const int8_t* path, const uint8_t* data, uint32_t len) {
    return WriteFileMode(path,data,len,true);
}

int32_t FAT32::WriteFileMode(const int8_t* path, const uint8_t* data, uint32_t len, bool append) {
    if ((len && !data) || len>0x7fffffffu) return -1;
    uint32_t dir;
    const int8_t* name;
    unsigned length;
    if (!EntryParent(path,dir,name,length) || vfat::Reserved(name,length)) return -1;
    FileLocation current{};
    const int32_t exists=Locate(dir,name,length,current);
    if (exists<0 || !BeginWrite()) return -1;
    ++fsGen;
    if (exists) {
        if (current.attr & 0x10) return -3;
        if (!ValidateFileChain(current)) return -1;
        if (!(append ? AppendPayload(current,data,len) : ReplacePayload(current,data,len))) return -1;
    } else {
        vfat::NamePlan plan;
        if (PlanCreation(dir,name,length,plan)!=vfat::NamePlanStatus::Ready) return -1;
        uint32_t first;
        if (!WriteNewPayload(data,len,first)) return -1;
        if (!StoreDirectoryRecord(dir,plan,name,length,first,len,0x20)) {
            ReleaseNewChain(first);
            return -1;
        }
    }
    RecordDiskWriteBytes(int32_t(len));
    return int32_t(len);
}

bool FAT32::EntryParent(const int8_t* path,uint32_t& dir,const int8_t*& leaf,unsigned& length) {
    if (!mountedFlag || !path || path[0]!='/') return false;
    unsigned n=0,last=0;
    while (n<=vfat::MaxPathBytes && path[n]) {
        if (path[n]=='/') last=n;
        ++n;
    }
    if (!n || n>vfat::MaxPathBytes || last+1==n) return false;
    leaf=path+last+1;
    length=n-last-1;
    if (!vfat::ValidateComponent(leaf,length)) return false;
    dir=bpb.rootCluster;
    if (!last) return true;
    struct ParentPath { int8_t bytes[vfat::MaxPathBytes+1]; };
    Scratch<ParentPath> parent;
    if (!parent.p) return false;
    for (unsigned j=0;j<last;++j) parent.p->bytes[j]=path[j];
    parent.p->bytes[last]=0;
    uint32_t ignored;
    return ResolveEntry(parent.p->bytes,dir,ignored,true);
}

bool FAT32::ValidateFileChain(const FileLocation& file) {
    const bool isDir=(file.attr&0x10)!=0;
    const auto first=file.pos.first;
    if (!first) return !isDir && !file.size;
    if (first==bpb.rootCluster) return false;
    const uint32_t bytes=bpb.sectorsPerCluster*512u;
    const uint32_t expected=file.size ? (file.size-1)/bytes+1 : 1;
    const uint32_t limit=ClusterLimit();
    uint32_t checkpoint=first, period=1, since=0;
    for (uint32_t cl=first, count=1; count<limit-1; ++count) {
        uint32_t next;
        if (cl==bpb.rootCluster || !ReadFatLink(cl,next) || next==cl) return false;
        if (next>=0x0ffffff8u) return isDir || count==expected;
        if ((!isDir && count>=expected) || next==checkpoint) return false;
        if (++since==period) {
            checkpoint=next; since=0; period*=2;
        }
        cl=next;
    }
    return false;
}

int32_t FAT32::Remove(const int8_t* path) {
    if (writeBlocked) return -1;
    uint32_t dir;
    const int8_t* name;
    unsigned length;
    FileLocation current{};
    if (!EntryParent(path,dir,name,length) ||
        Locate(dir,name,length,current)!=1 || (current.attr&0x01) ||
        current.pos.first==dir || !ValidateFileChain(current)) return -1;
    if (current.attr&0x10) {
        bool nonempty=false;
        const auto count=WalkDirectory(current.pos.first,[](const DirEntryV2& e,const DirPosition&,void* raw) {
            if (e.shortName[0]=='.' && (!e.shortName[1] ||
                (e.shortName[1]=='.' && !e.shortName[2]))) return true;
            *static_cast<bool*>(raw)=true;
            return false;
        },&nonempty);
        if (count<0) return -1;
        if (nonempty) return -2;
    }
    DirectoryGroup group{};
    if (!LoadDirectoryGroup(dir,current.pos,group) || !BeginWrite()) return -1;
    Scratch<DirectoryEdits> edits;
    if (!edits.p) return -1;
    edits.p->count=0;
    if (!StageErase(*edits.p,group) || !CommitDirectoryEdits(*edits.p,0,0)) return -1;
    ++fsGen;
    ReleaseNewChain(current.pos.first);
    return writeBlocked ? -1 : 0;
}

void FAT32::ListRoot() {
    if (bpb.bytesPerSector == 0) {
        tty.Write("FAT32 not mounted\n");
        return;
    }
    ListDir((const int8_t*)"/");
}

void FAT32::ListDir(const int8_t* path) {
    if (!mountedFlag) { tty.Write((const int8_t*)"FAT32 not mounted\n"); return; }
    uint32_t flags = kos::sys::CurrentListFlags();
    uint32_t dirCl = 0, ignored = 0;
    if (!ResolveEntry(path ? path : "/", dirCl, ignored, true)) {
        tty.Write("ls: path not found: ");
        tty.Write(path ? path : "/");
        tty.PutChar('\n');
        return;
    }
    struct ListLayout { uint32_t flags; unsigned column; } layout{flags, 0};
    const int32_t count = WalkDirectory(dirCl, [](const DirEntryV2& e, const DirPosition& p, void* raw) {
        auto& display = *static_cast<ListLayout*>(raw);
        const bool details = (display.flags & 1u) != 0;
        const int8_t* name = e.name;
        if (!(display.flags & 2u) && name[0] == '.' &&
            (!name[1] || (name[1] == '.' && !name[2]))) return true;
        // Put long entries on their own lines. The current consoles use
        // byte glyphs; render UTF-8 as reversible shell escapes, not '?'.
        if (e.hasLongName && display.column) { tty.PutChar('\n'); display.column = 0; }
        if (details) tty.Write(e.isDir ? "d  " : "-  ");
        if (!details && e.isDir) tty.SetColor(10, 0);
        unsigned len = 0;
        if (e.hasLongName) {
            const int8_t* end = name;
            while (*end) ++end;
            tty.PutChar('"');
            for (const int8_t* it = name; it < end;) {
                uint32_t cp = 0;
                if (!vfat::ReadUtf8(it, end, cp)) break; // already validated by WalkDirectory
                if (cp < 0x80) tty.PutChar(char(cp));
                else {
                    constexpr char hex[] = "0123456789abcdef";
                    tty.Write("\\u{");
                    unsigned shift = 20;
                    while (shift && !(cp >> shift)) shift -= 4;
                    for (;;) {
                        tty.PutChar(hex[(cp >> shift) & 15u]);
                        if (!shift) break;
                        shift -= 4;
                    }
                    tty.PutChar('}');
                }
            }
            tty.PutChar('"');
        } else {
            for (; name[len]; ++len) tty.PutChar(name[len]);
        }
        if (e.isDir) { tty.PutChar('/'); ++len; }
        if (!details && e.isDir) tty.SetAttr(0x07);
        if (details) {
            if (e.hasLongName) { tty.Write(" ["); tty.Write(e.shortName); tty.PutChar(']'); }
            kos::sys::printf("  %10u  %04u-%02u-%02u %02u:%02u\n", e.size,
                1980u + ((p.date >> 9) & 0x7f), (p.date >> 5) & 0xf, p.date & 0x1f,
                (p.time >> 11) & 0x1f, (p.time >> 5) & 0x3f);
        } else if (e.hasLongName) tty.PutChar('\n');
        else {
            for (unsigned i = len; i < 16; ++i) tty.PutChar(' ');
            if (++display.column == 4) { tty.PutChar('\n'); display.column = 0; }
        }
        return true;
    }, &layout);
    if (layout.column) tty.PutChar('\n');
    if (count < 0) tty.Write("ls: read dir failed\n");
}

bool FAT32::DirExists(const int8_t* path) {
    uint32_t cluster, size;
    return ResolveEntry(path, cluster, size, true);
}

namespace {
uint32_t ReadLe32(const uint8_t* p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

void ShortAlias(const uint8_t* e, int8_t (&out)[13]) {
    unsigned n = 0;
    for (unsigned j = 0; j < 8 && e[j] != ' '; ++j)
        out[n++] = j == 0 && e[j] == 5 ? char(0xe5) : char(e[j]);
    if (e[8] != ' ') {
        out[n++] = '.';
        for (unsigned j = 8; j < 11 && e[j] != ' '; ++j) out[n++] = char(e[j]);
    }
    out[n] = 0;
}

bool DotEntry(const int8_t* s) {
    return s[0] == '.' && (!s[1] || (s[1] == '.' && !s[2]));
}

// The base image predates VFAT and explicitly packs these binaries as 8.3.
// Do not use ambiguous generic truncation for arbitrary user file names.
struct ImageAlias { const char* name; const char* alias; };
constexpr ImageAlias ImageAliases[] = {
    {"traceroute.elf", "TRACEROU.ELF"},
    {"process_monitor_app.elf", "PROCESS_.ELF"},
    {"hardware_info_app.elf", "HARDWARE.ELF"},
    {"kcursers_demo.elf", "KCURSERS.ELF"},
};
}

int32_t FAT32::WalkDirectory(uint32_t dir, EntryVisitor visit, void* context) {
    // All scratch data is per call: callbacks may read files or recurse via the lock.
    uint8_t sector[512];
    vfat::LongName lfn;
    DirEntryV2 entry{};
    const uint32_t limit = ClusterLimit();
    int32_t count = 0;
    for (uint32_t cl = dir, visited = 2; visited < limit; ++visited) {
        if (cl < 2 || cl >= limit) return -1;
        const uint32_t lba = ClusterToLBA(cl);
        for (unsigned s = 0; s < bpb.sectorsPerCluster; ++s) {
            if (!ReadSector(lba + s, sector)) return -1;
            for (unsigned i = 0; i < sizeof(sector); i += 32) {
                const uint8_t* e = sector + i;
                if (!e[0]) return count;
                if (e[0] == 0xe5) { lfn.Reset(); continue; }
                if (e[11] == 0x0f) { lfn.Add(e); continue; }
                ShortAlias(e, entry.shortName);
                entry.hasLongName = !DotEntry(entry.shortName) && lfn.Decode(e, entry.name);
                lfn.Reset();
                if (e[11] & 0x08) continue;  // volume label, not a file
                if (!entry.hasLongName) {
                    unsigned j = 0;
                    for (; entry.shortName[j]; ++j) entry.name[j] = entry.shortName[j];
                    entry.name[j] = 0;
                }
                entry.attr = e[11];
                entry.isDir = (e[11] & 0x10) != 0;
                entry.size = ReadLe32(e + 28);
                const uint32_t first = ((uint32_t(e[20]) | (uint32_t(e[21]) << 8)) << 16) |
                                       (uint32_t(e[26]) | (uint32_t(e[27]) << 8));
                entry.firstCluster = first & 0x0fffffffu;
                ++count;
                if (!visit(entry, {first & 0x0fffffffu, lba+s, uint16_t(i),
                                   uint16_t(e[22] | (uint16_t(e[23]) << 8)),
                                   uint16_t(e[24] | (uint16_t(e[25]) << 8))}, context)) return count;
            }
        }
        uint32_t next;
        if (!ReadFatLink(cl,next)) return -1;
        if (next >= 0x0ffffff8u) return count;
        if (next == cl) return -1;
        cl = next;
    }
    return -1;
}

int32_t FAT32::Locate(uint32_t dir,const int8_t* part,unsigned length,FileLocation& file) {
    struct Lookup { const int8_t* name; unsigned length; FileLocation* file; int32_t found=0; }
        c{part,length,&file};
    const int32_t count=WalkDirectory(dir,[](const DirEntryV2& e,const DirPosition& pos,void* raw) {
        auto& m=*static_cast<Lookup*>(raw);
        if (!vfat::Equal(e.shortName,m.name,m.length) &&
            !(e.hasLongName && vfat::Equal(e.name,m.name,m.length))) return true;
        if (m.found) { m.found=-1; return false; }
        *m.file={pos,e.size,e.attr};
        m.found=1;
        return true;
    },&c);
    return count<0 ? -1 : c.found;
}

vfat::NamePlanStatus FAT32::PrepareNewName(uint32_t dir, const int8_t* name, unsigned length,
                                             vfat::NamePlan& plan,const DirPosition* ignore) {
    return vfat::PlanNewName(name,length,[&](const int8_t* candidate, unsigned n) {
        struct Lookup { const int8_t* name; unsigned length; const DirPosition* ignore; bool found; } c{candidate,n,ignore,false};
        const auto count = WalkDirectory(dir, [](const DirEntryV2& e, const DirPosition& p, void* raw) {
            auto& c = *static_cast<Lookup*>(raw);
            if (c.ignore && p.lba==c.ignore->lba && p.offset==c.ignore->offset) return true;
            c.found = vfat::Equal(e.shortName,c.name,c.length) ||
                      (e.hasLongName && vfat::Equal(e.name,c.name,c.length));
            return !c.found;
        }, &c);
        if (count < 0) return vfat::NameAvailability::Unreadable;
        return c.found ? vfat::NameAvailability::Occupied : vfat::NameAvailability::Free;
    },plan);
}

#ifdef KOS_VFAT_READ_TEST
void FAT32::TestAliasPlanning() {
    uint32_t dir = 0, root = 0, ignored = 0;
    if (!ResolveEntry("/Documentos de prueba/Copia de trabajo",dir,ignored,true)) return;
    if (!ResolveEntry("/",root,ignored,true)) return;
    vfat::NamePlan plan;
    using vfat::NamePlanStatus;
    auto prepare = [&](const char* name, uint32_t folder) {
        unsigned n = 0;
        while (name[n]) ++n;
        return PrepareNewName(folder,name,n,plan);
    };
    auto same = [&](const char* expected) {
        char actual[13];
        unsigned n = 0;
        while (expected[n]) ++n;
        vfat::FormatAlias(plan.alias,actual);
        return vfat::Equal(actual,expected,n);
    };
    bool ok = true;
    ok &= prepare("TEXTO DE EDICIÓN.TXT",dir) == NamePlanStatus::Exists;
    ok &= prepare("textod~1.txt",dir) == NamePlanStatus::Exists;
    ok &= prepare("Edición nueva.txt",dir) == NamePlanStatus::Ready && plan.needsLfn && same("EDICI_~2.TXT");
    ok &= prepare("Edición nueva.txt",root) == NamePlanStatus::Ready && plan.needsLfn && same("EDICI_~1.TXT");
    ok &= prepare("MODELO.TXT",dir) == NamePlanStatus::Ready && !plan.needsLfn && same("MODELO.TXT");
    ok &= prepare("COM9.txt",dir) == NamePlanStatus::Invalid;
    Logger::Log(ok ? "vfat-alias: PASS" : "vfat-alias: FAIL");
}
#endif

#ifdef KOS_VFAT_READ_TEST
void FAT32::TestCreation() {
    uint8_t flag;
    if (ReadFile("/WRITETST.FLG",&flag,1)!=1) return;
    bool ok=true;
    const auto check=[&](const char* name,bool result) {
        Logger::LogKV(name,result ? "pass" : "FAIL");
        ok &= result;
    };
    const char* dir="/Escritura de prueba/Sección de prueba";
    check("vfat-create directories", Mkdir(dir,1)==0 && DirExists(dir));
    constexpr char path[]="/Escritura de prueba/Sección de prueba/Informe de edición.txt";
    constexpr char longPath[]="/Escritura de prueba/Sección de prueba/"
        "abcdefghijklmnopqrstuvwxy0123456789-abcdefghijklmnopqrstuvwxy0123456789-"
        "abcdefghijklmnopqrstuvwxy0123456789-abcdefghijklmnopqrstuvwxy0123456789-"
        "abcdefghijklmnopqrstuvwxy0123456789-abcdefghijklmnopqrstuvwxy0123456789-"
        "abcdefghijklmnopqrstuvwxy0123456789.txt";
    constexpr char emptyPath[]="/Escritura de prueba/Sección de prueba/Archivo vacío.txt";
    uint8_t payload[700], data[700];
    for (unsigned i=0;i<sizeof(payload);++i) payload[i]=uint8_t(i&63);
    const auto readMatches = [&](const char* filename,const uint8_t* expected,unsigned n) {
        if (ReadFile(filename,data,sizeof(data))!=int32_t(n)) return false;
        for (unsigned i=0;i<n;++i) if (data[i]!=expected[i]) return false;
        return true;
    };
    check("vfat-create append boundary", WriteFile(path,payload,512)==512 &&
        WriteFile(path,payload+512,sizeof(payload)-512)==int32_t(sizeof(payload)-512) &&
        readMatches(path,payload,sizeof(payload)));
    static constexpr uint8_t published[]={'V','F','A','T','-','O','K','\n'};
    check("vfat-create replacement", WriteFileMode(path,published,sizeof(published),false)==sizeof(published) &&
        readMatches(path,published,sizeof(published)));
    check("vfat-create empty then append", WriteFile(emptyPath,nullptr,0)==0 &&
        ReadFile(emptyPath,data,sizeof(data))==0 &&
        WriteFile(emptyPath,published,sizeof(published))==sizeof(published) && readMatches(emptyPath,published,sizeof(published)));
    check("vfat-create directory extension", WriteFile(longPath,published,sizeof(published))==sizeof(published) &&
        readMatches(longPath,published,sizeof(published)));
    check("vfat-create invalid component", Mkdir("/No crear/NUL.txt",1)<0 && !DirExists("/No crear"));

    constexpr char failed[]="/ROLLBACK/Texto que no debe quedar visible.txt";
    failPublishForTest=true;
    const int32_t reported=WriteFile(failed,payload,sizeof(payload));
    check("vfat-create publication rollback", reported<0 && !failPublishForTest &&
        ReadFile(failed,data,sizeof(data))<0 && ReadFile("/ROLLBACK/TEXTOQ~1.TXT",data,sizeof(data))<0);
    allocationBudgetForTest=1;
    const int32_t spaceError=WriteFile("/ROLLBACK/No hay espacio.txt",payload,sizeof(payload));
    allocationBudgetForTest=-1;
    check("vfat-create allocation rollback", spaceError<0 && ReadFile("/ROLLBACK/No hay espacio.txt",data,sizeof(data))<0);
    const uint8_t old[]={'O','L','D'};
    check("vfat-create neighbours unchanged", readMatches("/ROLLBACK/FILL13.TXT",old,sizeof(old)));
    Logger::Log(ok ? "vfat-write: PASS" : "vfat-write: FAIL");
}
#endif

#ifdef KOS_VFAT_READ_TEST
void FAT32::TestMutations() {
    uint8_t flag;
    if (ReadFile("/WRITETST.FLG",&flag,1)!=1) return;
    bool ok=true;
    const auto check=[&](const char* name,bool result) {
        Logger::LogKV(name,result?"pass":"FAIL");
        ok &= result;
    };
    constexpr char src[]="/ROLLBACK/Pieza de trabajo origen.txt";
    constexpr char oldAlias[]="/ROLLBACK/PIEZAD~1.TXT";
    constexpr char revised[]="/ROLLBACK/Pieza de trabajo revisada.txt";
    constexpr char revisedAlias[]="/ROLLBACK/PIEZAD~2.TXT";
    constexpr char dst[]="/Escritura de prueba/Sección de prueba/Pieza movida.txt";
    constexpr char destAlias[]="/Escritura de prueba/Sección de prueba/PIEZAM~1.TXT";
    constexpr char busy[]="/Escritura de prueba/Sección de prueba/ARCHIVO VACÍO.TXT";
    constexpr char oldDir[]="/ROLLBACK/Carpeta temporal";
    constexpr char newDir[]="/ROLLBACK/Carpeta renovada";
    constexpr char oldChild[]="/ROLLBACK/Carpeta temporal/Dato hijo.txt";
    constexpr char newChild[]="/ROLLBACK/Carpeta renovada/Dato hijo.txt";
    static constexpr uint8_t proof[]={'V','F','A','T','-','M','V','\n'};
    const auto has = [&](const char* path) {
        uint8_t read[8];
        if (ReadFile(path,read,sizeof(read))!=sizeof(proof)) return false;
        for (unsigned j=0;j<sizeof(proof);++j) if (read[j]!=proof[j]) return false;
        return true;
    };
    const auto missing = [&](const char* path) { uint8_t b; return ReadFile(path,&b,1)<0; };
    check("vfat-mutate rename across directory slots",
        WriteFile(src,proof,sizeof(proof))==sizeof(proof) && has(oldAlias) &&
        Rename(src,revised)==0 && has(revised) && has(revisedAlias) && missing(src) && missing(oldAlias));
    check("vfat-mutate collision preserves source", Rename(revised,busy)<0 && has(revised));

    failEraseForTest=true;
    check("vfat-mutate move rollback", Rename(revised,dst)<0 && !failEraseForTest &&
        has(revisedAlias) && missing(dst) && missing(destAlias));
    failEraseForTest=false;
    check("vfat-mutate file move", Rename(revised,dst)==0 &&
        has(dst) && has(destAlias) && missing(revised) && missing(revisedAlias));
    check("vfat-mutate folder and child", Mkdir(oldDir,0)==0 &&
        WriteFile(oldChild,proof,sizeof(proof))==sizeof(proof) &&
        Remove(oldDir)==-2 &&
        Rename(oldDir,"/Escritura de prueba/Sección de prueba/Carpeta temporal")<0 && has(oldChild) &&
        Rename(oldDir,newDir)==0 && !DirExists(oldDir) && has(newChild));

    failEraseForTest=true;
    check("vfat-mutate erase rollback", Remove(newChild)<0 && !failEraseForTest && has(newChild));
    failEraseForTest=false;
    check("vfat-mutate delete by alias", Remove("/ROLLBACK/Carpeta renovada/DATOHI~1.TXT")==0 &&
        missing(newChild) && missing("/ROLLBACK/Carpeta renovada/DATOHI~1.TXT"));
    check("vfat-mutate delete empty directory", Remove(newDir)==0 && !DirExists(newDir) &&
        !DirExists("/ROLLBACK/CARPET~2"));
    check("vfat-mutate rename case only", Rename(dst,"/Escritura de prueba/Sección de prueba/PIEZA movida.txt")==0 &&
        has(dst) && has(destAlias));

    constexpr char tooFull[]="/ESPACIO/"
        "abcdefghijklmnopqrstuvwxy0123456789-abcdefghijklmnopqrstuvwxy0123456789-"
        "abcdefghijklmnopqrstuvwxy0123456789-abcdefghijklmnopqrstuvwxy0123456789-"
        "abcdefghijklmnopqrstuvwxy0123456789-abcdefghijklmnopqrstuvwxy0123456789-"
        "abcdefghijklmnopqrstuvwxy0123456789.txt";
    check("vfat-mutate setup disk-full fixture", Mkdir("/ESPACIO",0)==0 &&
        WriteFile("/ESPACIO/ORIG.TXT",proof,sizeof(proof))==sizeof(proof));
    allocationBudgetForTest=0;
    const auto full=Rename("/ESPACIO/ORIG.TXT",tooFull);
    allocationBudgetForTest=-1;
    check("vfat-mutate no space keeps original", full<0 && has("/ESPACIO/ORIG.TXT") && missing(tooFull));
    Logger::Log(ok ? "vfat-mutation: PASS" : "vfat-mutation: FAIL");
}
#endif

bool FAT32::ResolveEntry(const int8_t* path, uint32_t& first, uint32_t& size, bool wantDir) {
    if (!mountedFlag || !path) return false;
    unsigned length = 0;
    while (length <= vfat::MaxPathBytes && path[length]) ++length;
    if (length > vfat::MaxPathBytes) return false;

    uint32_t dir = bpb.rootCluster;
    const int8_t* p = path;
    bool atRoot = true, inBin = false;
    for (;;) {
        while (*p == '/') ++p;
        if (!*p) {
            if (!wantDir) return false;
            first = dir; size = 0; return true;
        }
        const int8_t* part = p;
        while (*p && *p != '/') ++p;
        const unsigned n = p - part;
        const bool trailingSlash = *p == '/';
        while (*p == '/') ++p;
        const bool final = !*p;
        const bool dot = n == 1 && part[0] == '.';
        const bool parent = n == 2 && part[0] == '.' && part[1] == '.';
        if (dot || (parent && atRoot)) {
            if (final && !wantDir) return false;
            continue;
        }
        if (!parent && !vfat::ValidateComponent(part, n)) return false;
        struct Search {
            const int8_t* part; unsigned n;
            uint32_t first = 0, size = 0;
            bool found = false, isDir = false, ambiguous = false;
        } found{part,n};
        const auto match = [](const DirEntryV2& e, const DirPosition& pos, void* raw) {
            auto& m = *static_cast<Search*>(raw);
            if (!vfat::Equal(e.shortName,m.part,m.n) &&
                !(e.hasLongName && vfat::Equal(e.name,m.part,m.n))) return true;
            if (m.found) { m.ambiguous = true; return false; }  // ambiguous; never select one
            m.found = true; m.first = pos.first; m.size = e.size; m.isDir = e.isDir;
            return true;
        };
        if (WalkDirectory(dir, match, &found) < 0 || found.ambiguous) return false;
        if (!found.found && inBin && final) {
            for (const auto& a : ImageAliases) if (vfat::Equal(a.name,part,n)) {
                found.part = a.alias; found.n = 0;
                while (a.alias[found.n]) ++found.n;
                if (WalkDirectory(dir, match, &found) < 0 || found.ambiguous) return false;
                break;
            }
        }
        if (!found.found) return false;
        if (final && !wantDir) {
            if (found.isDir || trailingSlash) return false;
            first = found.first; size = found.size; return true;
        }
        if (!found.isDir) return false;
        inBin = atRoot && vfat::Equal("BIN",part,n);
        dir = parent && !found.first ? bpb.rootCluster : found.first;
        atRoot = dir == bpb.rootCluster;
    }
}

bool FAT32::ResolvePath(const int8_t* path, uint32_t& first, uint32_t& size) {
    return path && path[0] == '/' && ResolveEntry(path, first, size, false);
}

int32_t FAT32::ReadFile(const int8_t* path, uint8_t* outBuf, uint32_t maxLen) {
    uint32_t entryCl = 0, entrySize = 0;
    if (!ResolvePath(path, entryCl, entrySize)) return -1;

    // Read its FAT chain
    uint32_t toRead = (entrySize < maxLen) ? entrySize : maxLen;
    uint32_t bytesRead = 0;
    uint8_t* dst = outBuf;
    uint32_t cluster = entryCl;
    uint32_t bytesPerCluster = bpb.bytesPerSector * bpb.sectorsPerCluster;
    uint8_t* clBuf = ClusterScratch();
    if (!clBuf || bytesPerCluster > kClusterScratchBytes) return -1;
    while (cluster >= 2 && cluster < 0x0FFFFFF8 && bytesRead < toRead) {
        if (!ReadCluster(cluster, clBuf)) break;
        uint32_t chunk = bytesPerCluster;
        if (bytesRead + chunk > toRead) chunk = toRead - bytesRead;
        kos::lib::String::memmove(dst + bytesRead, clBuf, chunk);
        bytesRead += chunk;
        uint32_t next = NextCluster(cluster);
        if (next >= 0x0FFFFFF8 || next == 0) break;
        cluster = next;
    }
    RecordDiskReadBytes((int32_t)bytesRead);
    return (int32_t)bytesRead;
}

int32_t FAT32::ReadAt(const int8_t* path, uint32_t offset, uint8_t* outBuf, uint32_t len, uint32_t* size) {
    uint32_t first = 0, fileSize = 0;
    if (!outBuf || !ResolvePath(path, first, fileSize)) return -1;
    if (size) *size = fileSize;
    if (offset >= fileSize || len == 0) return 0;
    if (len > fileSize - offset) len = fileSize - offset;
    if (first < 2 || first >= 0x0FFFFFF8) return -1;

    const uint32_t bytesPerCluster = bpb.bytesPerSector * bpb.sectorsPerCluster;
    const uint32_t index = offset / bytesPerCluster;
    // Walk to the cluster holding `offset`: from where the last read of
    // this file stopped when that is not past it, else from the start
    uint32_t cluster = first, at = 0;
    if (hintGen == fsGen && hintFirst == first && hintCluster >= 2 && hintIndex <= index) {
        cluster = hintCluster;
        at = hintIndex;
    }
    while (at < index) {
        const uint32_t next = NextCluster(cluster);
        if (next < 2 || next >= 0x0FFFFFF8) return -1;   // chain shorter than the size says
        cluster = next;
        ++at;
    }

    uint8_t* clBuf = ClusterScratch();
    if (!clBuf || bytesPerCluster > kClusterScratchBytes) return -1;
    uint32_t done = 0, inCluster = offset % bytesPerCluster;
    for (;;) {
        if (!ReadCluster(cluster, clBuf)) break;
        uint32_t chunk = bytesPerCluster - inCluster;
        if (chunk > len - done) chunk = len - done;
        kos::lib::String::memmove(outBuf + done, clBuf + inCluster, chunk);
        done += chunk;
        inCluster = 0;
        hintGen = fsGen; hintFirst = first; hintIndex = at; hintCluster = cluster;
        if (done >= len) break;
        const uint32_t next = NextCluster(cluster);
        if (next < 2 || next >= 0x0FFFFFF8) break;
        cluster = next;
        ++at;
    }
    if (done == 0) return -1;
    RecordDiskReadBytes((int32_t)done);
    return (int32_t)done;
}

int32_t FAT32::Mkdir(const int8_t* path, int32_t parents) {
    if (!mountedFlag || !path || !*path) return -1;
    unsigned n=0;
    while (n<=vfat::MaxPathBytes && path[n]) ++n;
    if (n>vfat::MaxPathBytes) return -1;
    // Before creating even the first parent, validate all requested names.
    const auto* p=path;
    while (*p) {
        while (*p=='/') ++p;
        if (!*p) break;
        const auto* part=p;
        while (*p && *p!='/') ++p;
        const unsigned n=p-part;
        if (!vfat::ValidateComponent(part,n) || vfat::Reserved(part,n)) return -1;
    }
    uint32_t dir=bpb.rootCluster;
    for (p=path;*p;) {
        while (*p=='/') ++p;
        if (!*p) break;
        const auto* part=p;
        while (*p && *p!='/') ++p;
        const unsigned n=p-part;
        while (*p=='/') ++p;
        FileLocation found{};
        const int32_t status=Locate(dir,part,n,found);
        if (status<0) return -1;
        if (status) {
            if (!(found.attr&0x10) || found.pos.first<2 || found.pos.first>=ClusterLimit()) return -1;
            dir=found.pos.first;
            continue;
        }
        if ((!parents && *p) || !BeginWrite()) return -1;
        vfat::NamePlan plan;
        if (PlanCreation(dir,part,n,plan)!=vfat::NamePlanStatus::Ready) return -1;
        ++fsGen;
        const uint32_t next=AllocateCluster();
        if (!next) return -1;
        if (!InitDirCluster(next,dir) || !StoreDirectoryRecord(dir,plan,part,n,next,0,0x10)) {
            ReleaseNewChain(next);
            return -1;
        }
        dir=next;
    }
    return 0;
}

void FAT32::DebugInfo() {
    if (!mountedFlag) {
        tty.Write("FAT32: no montado\n");
        return;
    }
    tty.Write("FAT32 Debug Info\n");
    tty.Write(" bytes/sector="); 
    printHex16(bpb.bytesPerSector); 
    tty.PutChar('\n');
    tty.Write(" sectores/cluster="); 
    tty.WriteHex(bpb.sectorsPerCluster); 
    tty.PutChar('\n');
    tty.Write(" reservados="); 
    printHex16(bpb.reservedSectors); 
    tty.PutChar('\n');
    tty.Write(" numFATs="); 
    tty.WriteHex(bpb.numFATs); 
    tty.PutChar('\n');
    tty.Write(" sectoresPorFAT="); 
    printHex32(bpb.sectorsPerFAT); 
    tty.PutChar('\n');
    tty.Write(" rootCluster="); 
    printHex32(bpb.rootCluster); 
    tty.PutChar('\n');
    tty.Write(" volumenLBA="); 
    printHex32(volumeStartLBA); 
    tty.PutChar('\n');
    tty.Write(" fatStartLBA="); 
    printHex32(fatStartLBA); 
    tty.PutChar('\n');
    tty.Write(" dataStartLBA="); 
    printHex32(dataStartLBA); 
    tty.PutChar('\n');
}

// (No DebugInfo method; detailed logs are printed during Mount())

int32_t FAT32::Rename(const int8_t* src, const int8_t* dst) {
    if (writeBlocked) return -1;
    uint32_t srcDir,dstDir;
    const int8_t *srcName,*dstName;
    unsigned srcLength,dstLength;
    FileLocation current{}, other{};
    if (!EntryParent(src,srcDir,srcName,srcLength) || !EntryParent(dst,dstDir,dstName,dstLength) ||
        Locate(srcDir,srcName,srcLength,current)!=1 || (current.attr&0x01) ||
        current.pos.first==srcDir || !ValidateFileChain(current)) return -1;
    // Moving a directory to another parent would need to rewrite its '..'
    // and prove that the target is outside its tree. Keep that unsupported.
    if ((current.attr&0x10) && srcDir!=dstDir) return -1;
    const int32_t exists=Locate(dstDir,dstName,dstLength,other);
    if (exists<0) return -1;
    const bool same=exists==1 && current.pos.lba==other.pos.lba && current.pos.offset==other.pos.offset;
    if (exists && !same) return -1;
    if (same && srcLength==dstLength) {
        bool identical=true;
        for (unsigned j=0;j<srcLength;++j) if (srcName[j]!=dstName[j]) identical=false;
        if (identical) return 0;
    }
    DirectoryGroup source{};
    vfat::NamePlan plan;
    if (!LoadDirectoryGroup(srcDir,current.pos,source) ||
        PrepareNewName(dstDir,dstName,dstLength,plan,same ? &current.pos : nullptr)!=vfat::NamePlanStatus::Ready) return -1;
    if (!StoreDirectoryRecord(dstDir,plan,dstName,dstLength,current.pos.first,current.size,current.attr,&source)) return -1;
    ++fsGen;
    return 0;
}

int32_t FAT32::EnumDirV2(const int8_t* path, DirEnumCallbackV2 callback, void* userdata) {
    uint32_t dir, size;
    if (!callback || !ResolveEntry(path ? path : "/", dir, size, true)) return -1;
    struct Context { DirEnumCallbackV2 cb; void* data; int32_t count; } c{callback,userdata,0};
    const int32_t result = WalkDirectory(dir, [](const DirEntryV2& e, const DirPosition&, void* raw) {
        if (DotEntry(e.shortName)) return true;
        auto& ctx = *static_cast<Context*>(raw);
        ++ctx.count;
        return ctx.cb(&e,ctx.data);
    }, &c);
    return result < 0 ? -1 : c.count;
}

int32_t FAT32::EnumDir(const int8_t* path, DirEnumCallback callback, void* userdata) {
    if (!callback) return -1;
    struct Context { DirEnumCallback cb; void* data; } c{callback,userdata};
    return EnumDirV2(path, [](const DirEntryV2* src, void* raw) {
        DirEntry e{};
        for (unsigned i = 0; i < sizeof(e.name); ++i) {
            e.name[i] = src->shortName[i];
            if (!e.name[i]) break;
        }
        e.size = src->size; e.attr = src->attr; e.isDir = src->isDir;
        auto& ctx = *static_cast<Context*>(raw);
        return ctx.cb(&e,ctx.data);
    }, &c);
}
