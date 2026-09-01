#include <fs/fat16.hpp>
#include <process/thread_manager.hpp>

using namespace kos::fs;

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

int32_t FAT16::WriteFile(const int8_t* path, const uint8_t* data, uint32_t len) {
    if (!mounted || !path || !data || len == 0) return -1;
    if (path[0] != '/') return -1;
    // Traverse components to reach parent directory of target file
    const int8_t* p = path + 1;
    bool atRoot = true;
    uint32_t dirCl = 0; // valid when !atRoot
    int8_t comp[13];
    int8_t finalName[13]; finalName[0] = 0;
    while (*p) {
        int ci=0; while (*p && *p != '/' && ci < 12) comp[ci++] = *p++;
        comp[ci] = 0; if (*p == '/') ++p; if (ci == 0) continue;
        // peek ahead
        const int8_t* q = p; while (*q == '/') ++q; bool isLast = (*q == 0);
        for (int i=0; comp[i]; ++i) if (comp[i] >= 'a' && comp[i] <= 'z') comp[i] -= ('a' - 'A');
        if (isLast) {
            int fi=0; while (comp[fi] && fi < 12) { finalName[fi] = comp[fi]; ++fi; } finalName[fi] = 0; break;
        }
        uint32_t childCl=0, childSz=0; bool isDir=false; bool ok=false;
        if (atRoot) ok = FindShortNameInRoot(comp, childCl, childSz, isDir);
        else ok = FindShortNameInDirCluster(dirCl, comp, childCl, childSz, isDir);
        if (!ok || !isDir) return -1;
        dirCl = childCl; atRoot = false;
    }
    if (finalName[0] == 0) return -1;
    uint8_t short11[11]; bool ok83=false; PackShortName11(finalName, short11, ok83, true); if (!ok83) return -1;
    uint32_t entryCl=0, entryOff=0, startCl=0, fileSize=0; uint8_t attr=0;
    bool exists = FindShortEntryWithOffset(dirCl, short11, atRoot, entryCl, entryOff, startCl, fileSize, attr);
    uint32_t bytesPerCluster = bpb.bytesPerSector * bpb.sectorsPerCluster;

    if (!exists) {
        // Create new file
        uint32_t newCl = AllocateCluster(); if (newCl < 2) return -1;
        // Zero initialize sectors in new cluster
        uint8_t zero[512]; for (int i=0;i<512;++i) zero[i]=0;
        uint32_t base = ClusterToLBA(newCl);
        for (uint8_t s=0; s<bpb.sectorsPerCluster; ++s) { if (!WriteSector(base + s, zero)) return -1; }
        if (!UpdateFAT(newCl, 0xFFFF)) return -1; // EOC

        // Write data across chain
        uint32_t remaining = len; const uint8_t* src = data; uint32_t current = newCl;
        while (remaining) {
            uint8_t* buf = (uint8_t*)0x2A000;
            for (uint32_t i=0;i<bytesPerCluster;++i) buf[i]=0;
            uint32_t chunk = (remaining > bytesPerCluster) ? bytesPerCluster : remaining;
            for (uint32_t i=0;i<chunk;++i) buf[i] = src[i];
            if (!WriteCluster(current, buf)) return -1;
            src += chunk; remaining -= chunk;
            if (remaining) {
                uint32_t nextCl = AllocateCluster(); if (nextCl < 2) return -1;
                if (!UpdateFAT(current, (uint16_t)nextCl)) return -1;
                if (!UpdateFAT(nextCl, 0xFFFF)) return -1;
                // zero new cluster
                base = ClusterToLBA(nextCl);
                for (uint8_t s=0; s<bpb.sectorsPerCluster; ++s) { if (!WriteSector(base + s, zero)) return -1; }
                current = nextCl;
            }
        }
        // Add entry
        if (atRoot) {
            if (!AddEntryToRoot(short11, newCl, false)) return -1;
        } else {
            if (!AddFileEntryToDir(dirCl, short11, newCl, len)) return -1;
        }
        RecordDiskWriteBytes((int32_t)len);
        return (int32_t)len;
    }

    // Append to existing file
    if (attr & 0x10) return -1; // is directory
    uint32_t lastCl = startCl;
    while (true) {
        uint32_t nxt = NextCluster(lastCl);
        if (nxt >= 0xFFF8 || nxt == 0) break;
        lastCl = nxt;
    }
    uint32_t offsetInLast = fileSize % bytesPerCluster;
    uint32_t remaining = len; const uint8_t* src = data;

    if (offsetInLast) {
        uint8_t* buf = (uint8_t*)0x2B000;
        if (!ReadCluster(lastCl, buf)) return -1;
        uint32_t space = bytesPerCluster - offsetInLast;
        uint32_t chunk = (remaining > space) ? space : remaining;
        for (uint32_t i=0;i<chunk;++i) buf[offsetInLast + i] = src[i];
        if (!WriteCluster(lastCl, buf)) return -1;
        src += chunk; remaining -= chunk; fileSize += chunk;
    }

    while (remaining) {
        uint32_t newCl = AllocateCluster(); if (newCl < 2) return -1;
        if (!UpdateFAT(lastCl, (uint16_t)newCl)) return -1;
        if (!UpdateFAT(newCl, 0xFFFF)) return -1;
        uint8_t* buf = (uint8_t*)0x2C000; for (uint32_t i=0;i<bytesPerCluster;++i) buf[i]=0;
        uint32_t chunk = (remaining > bytesPerCluster) ? bytesPerCluster : remaining;
        for (uint32_t i=0;i<chunk;++i) buf[i] = src[i];
        if (!WriteCluster(newCl, buf)) return -1;
        src += chunk; remaining -= chunk; fileSize += chunk; lastCl = newCl;
    }

    // Update directory entry size
    if (atRoot) {
        // Search and update in root directory sectors
        uint8_t sec[512];
        for (uint32_t s = 0; s < rootDirSectors; ++s) {
            if (!ReadSector(rootDirLBA + s, sec)) return -1;
            for (int i=0;i<512;i+=32) {
                uint8_t fb = sec[i]; if (fb == 0x00) break; if (fb == 0xE5) continue; uint8_t attrb = sec[i+11]; if (attrb==0x0F) continue;
                bool match=true; for (int j=0;j<11;++j) if (sec[i+j] != short11[j]) { match=false; break; }
                if (match) {
                    sec[i+28] = (uint8_t)(fileSize & 0xFF);
                    sec[i+29] = (uint8_t)((fileSize >> 8) & 0xFF);
                    sec[i+30] = (uint8_t)((fileSize >> 16) & 0xFF);
                    sec[i+31] = (uint8_t)((fileSize >> 24) & 0xFF);
                    if (!WriteSector(rootDirLBA + s, sec)) return -1;
                    RecordDiskWriteBytes((int32_t)len);
                    return (int32_t)len;
                }
            }
        }
        return -1;
    } else {
        uint8_t* dirBuf = (uint8_t*)0x2D000;
        if (!ReadCluster(entryCl, dirBuf)) return -1;
        dirBuf[entryOff + 28] = (uint8_t)(fileSize & 0xFF);
        dirBuf[entryOff + 29] = (uint8_t)((fileSize >> 8) & 0xFF);
        dirBuf[entryOff + 30] = (uint8_t)((fileSize >> 16) & 0xFF);
        dirBuf[entryOff + 31] = (uint8_t)((fileSize >> 24) & 0xFF);
        if (!WriteCluster(entryCl, dirBuf)) return -1;
        RecordDiskWriteBytes((int32_t)len);
        return (int32_t)len;
    }
}
#include <fs/fat16.hpp>
#include <console/tty.hpp>
#include <lib/string.hpp>
#include <lib/stdio.hpp>

using namespace kos::fs;
using namespace kos::common;
using namespace kos::console;
using namespace kos::drivers;
using namespace kos::lib;

static TTY tty;
namespace kos { namespace sys { uint32_t CurrentListFlags(); } }

FAT16::FAT16(BlockDevice* dev, uint32_t startLBA)
    : dev(dev), volumeStartLBA(startLBA), mounted(false) {
    bpb = {};
}

bool FAT16::ReadSector(uint32_t lba, uint8_t* buf) {
    return dev->ReadSectors(lba, 1, buf);
}

bool FAT16::WriteSector(uint32_t lba, const uint8_t* buf) {
    return dev->WriteSectors(lba, 1, const_cast<uint8_t*>(buf));
}

bool FAT16::Mount() {
    uint8_t sector[512];
    // If startLBA not provided, attempt to detect a FAT16 partition in MBR
    if (volumeStartLBA == 0) {
        uint8_t mbr[512];
        if (ReadSector(0, mbr) && mbr[510] == 0x55 && mbr[511] == 0xAA) {
            for (int32_t i = 0; i < 4; ++i) {
                int32_t off = 446 + i * 16;
                uint8_t type = mbr[off + 4];
                if (type == 0x04 || type == 0x06 || type == 0x0E || type == 0x01) {
                    uint32_t lba = (uint32_t)mbr[off + 8] | ((uint32_t)mbr[off + 9] << 8) | ((uint32_t)mbr[off + 10] << 16) | ((uint32_t)mbr[off + 11] << 24);
                    volumeStartLBA = lba;
                    break;
                }
            }
        }
    }
    if (!ReadSector(volumeStartLBA, sector)) {
        tty.Write("FAT16: Error read sector boot\n");
        return false;
    }
    if (!(sector[510] == 0x55 && sector[511] == 0xAA)) {
        tty.Write("FAT16: Invalid boot signature\n");
        return false;
    }
    // Parse BPB
    bpb.bytesPerSector    = sector[11] | (sector[12] << 8);
    bpb.sectorsPerCluster = sector[13];
    bpb.reservedSectors   = sector[14] | (sector[15] << 8);
    bpb.numFATs           = sector[16];
    bpb.rootEntryCount    = sector[17] | (sector[18] << 8);
    bpb.sectorsPerFAT     = sector[22] | (sector[23] << 8);

    if (bpb.bytesPerSector != 512 || bpb.sectorsPerCluster == 0 || bpb.numFATs == 0) {
        tty.Write("FAT16: Invalid BPB\n");
        return false;
    }

    fatStartLBA = volumeStartLBA + bpb.reservedSectors;
    rootDirSectors = ((bpb.rootEntryCount * 32) + (bpb.bytesPerSector - 1)) / bpb.bytesPerSector;
    rootDirLBA = fatStartLBA + (bpb.numFATs * bpb.sectorsPerFAT);
    dataStartLBA = rootDirLBA + rootDirSectors;

    mounted = true;
    return true;
}

void FAT16::ListRoot() {
    
    if (!mounted) { 
        tty.Write("FAT16: not mounted\n"); 
        return; 
    }
    uint32_t flags = kos::sys::CurrentListFlags();

    uint8_t sector[512];
    // Read some sectors from the root dir (up to 4 sectors for demo)
    int col = 0; const int colWidth = 16; const int colsPerRow = 4;
    for (int32_t s = 0; s < 4; ++s) {
        if (!ReadSector(rootDirLBA + s, sector)){
            tty.Write("FAT16: Error reading root dir sector\n");
            break;
        }
        for (int32_t i = 0; i < 512; i += 32) {
            uint8_t first = sector[i];
            if (first == 0x00) { if (col>0 && !(flags & 1u)) tty.PutChar('\n'); return; }
            if (first == 0xE5) {
                 continue; // deleted
            }
            uint8_t attr = sector[i + 11];
            if (attr == 0x0F) {
                continue; // LFN
            }
            int8_t name[9]; 
            int8_t ext[4];
            int32_t n = 0; 
            for (int32_t j = 0; j < 8; ++j) { 
                char c = (char)sector[i + j]; if (c == ' ') break; 
                name[n++] = c; 
            }
            name[n] = 0;
            int32_t e = 0; 
            for (int32_t  j = 0; j < 3; ++j) { 
                int8_t c = (int8_t)sector[i + 8 + j]; 
                if (c == ' '){
                    break;
                }
                ext[e++] = c; 
            }
            ext[e] = 0;
            // Filter . and .. unless -a
            if (!(flags & (1u<<1))) { if (e == 0 && ((n == 1 && name[0] == '.') || (n == 2 && name[0] == '.' && name[1] == '.'))) continue; }
            // Build display string
            int8_t display[20]; int di = 0;
            for (int k=0; k<n && di < (int)sizeof(display)-1; ++k) display[di++] = name[k];
            if (!(attr & 0x10) && e>0) { if (di < (int)sizeof(display)-1) display[di++]='.'; for (int k=0; k<e && di < (int)sizeof(display)-1; ++k) display[di++] = ext[k]; }
            if (attr & 0x10) { if (di < (int)sizeof(display)-1) display[di++] = '/'; }
            display[di] = 0;
            if (flags & 1u) {
                uint32_t size = (uint32_t)sector[i + 28] | ((uint32_t)sector[i + 29] << 8) | ((uint32_t)sector[i + 30] << 16) | ((uint32_t)sector[i + 31] << 24);
                uint16_t time = (uint16_t)sector[i + 22] | ((uint16_t)sector[i + 23] << 8);
                uint16_t date = (uint16_t)sector[i + 24] | ((uint16_t)sector[i + 25] << 8);
                uint32_t year = 1980 + ((date >> 9) & 0x7F);
                uint32_t month = (date >> 5) & 0x0F;
                uint32_t day = date & 0x1F;
                uint32_t hour = (time >> 11) & 0x1F;
                uint32_t min = (time >> 5) & 0x3F;
                tty.Write((const int8_t*)((attr & 0x10) ? "d " : "- "));
                tty.Write((const int8_t*)" "); tty.Write(display);
                tty.Write((const int8_t*)"  ");
                kos::sys::printf((const int8_t*)"%10u  %04u-%02u-%02u %02u:%02u\n", size, year, month, day, hour, min);
            } else {
                int len = di;
                if (attr & 0x10) TTY::SetColor(10,0);
                tty.Write(display);
                if (attr & 0x10) TTY::SetAttr(0x07);
                for (int sps=len; sps<colWidth; ++sps) tty.PutChar(' ');
                if (++col >= colsPerRow) { tty.PutChar('\n'); col = 0; }
            }
        }
    }
    if (col>0 && !(flags & 1u)) tty.PutChar('\n');
}
void FAT16::ListDir(const int8_t* path) {
    if (!mounted) { tty.Write((const int8_t*)"FAT16: not mounted\n"); return; }
    if (!path || (path[0]=='/' && path[1]==0)) { ListRoot(); return; }
    // Traverse path components from root and ensure each is a directory
    uint32_t flags = kos::sys::CurrentListFlags();
    const int8_t* p = (path[0] == '/') ? (path + 1) : path;
    uint32_t dirCl = 0; bool atRoot = true;
    int8_t comp[13];
    while (*p) {
        int ci = 0; while (*p && *p != '/' && ci < 12) comp[ci++] = *p++;
        comp[ci] = 0; if (*p == '/') ++p; if (ci == 0) continue;
        for (int i = 0; comp[i]; ++i) if (comp[i] >= 'a' && comp[i] <= 'z') comp[i] -= ('a' - 'A');
        uint32_t childCl = 0, childSz = 0; bool isDir = false; bool ok = false;
        if (atRoot) ok = FindShortNameInRoot(comp, childCl, childSz, isDir);
        else ok = FindShortNameInDirCluster(dirCl, comp, childCl, childSz, isDir);
        if (!ok || !isDir) {
            // Print the full path provided to help debugging instead of only the failing component
            tty.Write((const int8_t*)"ls: path not found: ");
            tty.Write(path ? path : (const int8_t*)"(null)");
            tty.PutChar('\n');
            return;
        }
        dirCl = childCl; atRoot = false;
    }
    uint8_t* buf = (uint8_t*)0x24000;
    if (!ReadCluster(dirCl, buf)) { tty.Write((const int8_t*)"ls: read dir failed\n"); return; }
    int col = 0; const int colWidth = 16; const int colsPerRow = 4;
    for (uint32_t i=0; i < bpb.sectorsPerCluster*512; i += 32) {
        uint8_t first = buf[i]; if (first==0x00) break; if (first==0xE5) continue; uint8_t attr = buf[i+11]; if (attr==0x0F) continue;
        int8_t name[13]; int ni=0; for (int j=0;j<8;++j){ int8_t c=(int8_t)buf[i+j]; if(c==' ') break; name[ni++]=c; } name[ni]=0;
        int8_t ext[4]; int ei=0; for (int j=0;j<3;++j){ int8_t c=(int8_t)buf[i+8+j]; if(c==' ') break; ext[ei++]=c; } ext[ei]=0;
        // Filter . and .. unless -a
        if (!(flags & (1u<<1))) { if (ei==0 && ((ni==1 && name[0]=='.') || (ni==2 && name[0]=='.' && name[1]=='.'))) continue; }
        int8_t display[20]; int di=0; for (int k=0;k<ni && di < (int)sizeof(display)-1; ++k) display[di++]=name[k];
        if (!(attr & 0x10) && ei>0) { if (di < (int)sizeof(display)-1) display[di++]='.'; for (int k=0;k<ei && di < (int)sizeof(display)-1; ++k) display[di++]=ext[k]; }
        if (attr & 0x10) { if (di < (int)sizeof(display)-1) display[di++]='/'; }
        display[di]=0;
        if (flags & 1u) {
            uint32_t size = (uint32_t)buf[i + 28] | ((uint32_t)buf[i + 29] << 8) | ((uint32_t)buf[i + 30] << 16) | ((uint32_t)buf[i + 31] << 24);
            uint16_t time = (uint16_t)buf[i + 22] | ((uint16_t)buf[i + 23] << 8);
            uint16_t date = (uint16_t)buf[i + 24] | ((uint16_t)buf[i + 25] << 8);
            uint32_t year = 1980 + ((date >> 9) & 0x7F);
            uint32_t month = (date >> 5) & 0x0F;
            uint32_t day = date & 0x1F;
            uint32_t hour = (time >> 11) & 0x1F;
            uint32_t min = (time >> 5) & 0x3F;
            tty.Write((const int8_t*)((attr & 0x10) ? "d " : "- "));
            tty.Write((const int8_t*)" "); tty.Write(display);
            tty.Write((const int8_t*)"  ");
            kos::sys::printf((const int8_t*)"%10u  %04u-%02u-%02u %02u:%02u\n", size, year, month, day, hour, min);
        } else {
            int len = di;
            if (attr & 0x10) TTY::SetColor(10,0);
            tty.Write(display);
            if (attr & 0x10) TTY::SetAttr(0x07);
            for (int sps=len; sps<colWidth; ++sps) tty.PutChar(' ');
            if (++col >= colsPerRow) { tty.PutChar('\n'); col=0; }
        }
    }
    if (col>0 && !(flags & 1u)) tty.PutChar('\n');
}

bool FAT16::DirExists(const int8_t* path) {
    if (!mounted) return false;
    if (!path) return false;
    if (path[0]=='/' && path[1]==0) return true;
    const int8_t* p = (path[0]=='/') ? (path+1) : path;
    uint32_t dirCl = 0; bool atRoot = true; int8_t comp[13];
    while (*p) {
        int ci=0; while (*p && *p!='/') { if (ci<12) comp[ci++]=*p; ++p; }
        comp[ci]=0; if (*p=='/') ++p; if (ci==0) continue;
        for (int i=0; comp[i]; ++i) if (comp[i]>='a'&&comp[i]<='z') comp[i]-=('a'-'A');
        uint32_t childCl=0, childSz=0; bool isDir=false; bool ok=false;
        if (atRoot) ok = FindShortNameInRoot(comp, childCl, childSz, isDir);
        else ok = FindShortNameInDirCluster(dirCl, comp, childCl, childSz, isDir);
        if (!ok || !isDir) return false;
        dirCl = childCl; atRoot = false;
    }
    return true;
}

bool FAT16::ReadSectors(uint32_t lba, uint32_t count, uint8_t* buf) {
    return dev->ReadSectors(lba, (uint8_t)count, buf);
}

bool FAT16::WriteSectors(uint32_t lba, uint32_t count, const uint8_t* buf) {
    return dev->WriteSectors(lba, (uint8_t)count, const_cast<uint8_t*>(buf));
}

uint32_t FAT16::ClusterToLBA(uint32_t cluster) {
    return dataStartLBA + (cluster - 2) * bpb.sectorsPerCluster;
}

bool FAT16::ReadCluster(uint32_t cluster, uint8_t* buf) {
    return ReadSectors(ClusterToLBA(cluster), bpb.sectorsPerCluster, buf);
}

bool FAT16::WriteCluster(uint32_t cluster, const uint8_t* buf) {
    return WriteSectors(ClusterToLBA(cluster), bpb.sectorsPerCluster, buf);
}

uint32_t FAT16::NextCluster(uint32_t cluster) {
    // FAT16 entries are 16-bit
    uint32_t fatOffset = cluster * 2;
    uint32_t fatSector = fatStartLBA + (fatOffset / 512);
    uint32_t entOff = fatOffset % 512;
    uint8_t sec[512];
    if (!ReadSector(fatSector, sec)) return 0xFFFF;
    uint16_t val = (uint16_t)sec[entOff] | ((uint16_t)sec[entOff+1] << 8);
    return val;
}

bool FAT16::UpdateFAT(uint32_t cluster, uint16_t value) {
    uint32_t fatOffset = cluster * 2;
    uint32_t fatSector = fatStartLBA + (fatOffset / 512);
    uint32_t entOff = fatOffset % 512;
    uint8_t sec[512];
    if (!ReadSector(fatSector, sec)) return false;
    sec[entOff] = (uint8_t)(value & 0xFF);
    sec[entOff+1] = (uint8_t)((value >> 8) & 0xFF);
    if (!WriteSector(fatSector, sec)) return false;
    // Mirror to other FATs if any
    for (uint8_t f = 1; f < bpb.numFATs; ++f) {
        uint32_t mirror = fatSector + f * bpb.sectorsPerFAT;
        if (!WriteSector(mirror, sec)) return false;
    }
    return true;
}

uint32_t FAT16::AllocateCluster() {
    // naive scan for free FAT16 cluster (0x0000 free). Start from 2.
    // Calculate approximate cluster count from data region size
    // For FAT16, total sectors not cached; we scan FAT sectors size*512/2 entries
    uint32_t entries = (uint32_t)bpb.sectorsPerFAT * 512 / 2;
    uint8_t sec[512];
    for (uint32_t cl = 2; cl < entries; ++cl) {
        uint32_t fatOffset = cl * 2;
        uint32_t fatSector = fatStartLBA + (fatOffset / 512);
        uint32_t entOff = fatOffset % 512;
        if (!ReadSector(fatSector, sec)) return 0;
        uint16_t val = (uint16_t)sec[entOff] | ((uint16_t)sec[entOff+1] << 8);
        if (val == 0x0000) {
            if (UpdateFAT(cl, 0xFFFF)) return cl; // mark EOC
            return 0;
        }
    }
    return 0;
}

bool FAT16::InitDirCluster(uint32_t newCluster, uint32_t parentCluster) {
    // Zero the entire cluster sector-by-sector to avoid large stack buffers
    uint32_t lba = ClusterToLBA(newCluster);
    uint8_t zeroSec[512];
    for (int i = 0; i < 512; ++i) zeroSec[i] = 0;
    for (uint8_t s = 0; s < bpb.sectorsPerCluster; ++s) {
        if (!WriteSector(lba + s, zeroSec)) return false;
    }

    // Prepare first sector with '.' and '..' entries
    uint8_t sec[512];
    for (int i = 0; i < 512; ++i) sec[i] = 0;

    auto writeEntry = [&](uint32_t off, const char* name, uint32_t startCl, bool isDir) {
        for (int i = 0; i < 11; ++i) sec[off + i] = ' ';
        sec[off + 0] = name[0]; if (name[1]) sec[off + 1] = name[1];
        sec[off + 11] = isDir ? 0x10 : 0x20;
        // FAT16 cluster number low word at 26-27
        sec[off + 26] = (uint8_t)(startCl & 0xFF);
        sec[off + 27] = (uint8_t)((startCl >> 8) & 0xFF);
        // size=0 for directories
        sec[off + 28] = sec[off + 29] = sec[off + 30] = sec[off + 31] = 0;
    };
    writeEntry(0, ".", newCluster, true);
    // For root parent in FAT16, parentCluster is 0 in '..'
    writeEntry(32, "..", parentCluster, true);
    return WriteSector(lba, sec);
}

bool FAT16::AddFileEntryToDir(uint32_t dirCluster, const uint8_t shortName11[11], uint32_t startCluster, uint32_t initialSize) {
    uint8_t* cl = (uint8_t*)0x2E000;
    uint32_t bytesPerCluster = bpb.bytesPerSector * bpb.sectorsPerCluster;
    uint32_t cur = dirCluster;
    while (true) {
        if (!ReadCluster(cur, cl)) return false;
        uint32_t off = 0;
        for (; off < bytesPerCluster; off += 32) {
            uint8_t fb = cl[off]; if (fb == 0x00 || fb == 0xE5) break; }
        if (off < bytesPerCluster) {
            for (int i=0;i<11;++i) cl[off+i] = shortName11[i];
            cl[off+11] = 0x20; // file
            cl[off+26] = (uint8_t)(startCluster & 0xFF);
            cl[off+27] = (uint8_t)((startCluster >> 8) & 0xFF);
            cl[off+28] = (uint8_t)(initialSize & 0xFF);
            cl[off+29] = (uint8_t)((initialSize >> 8) & 0xFF);
            cl[off+30] = (uint8_t)((initialSize >> 16) & 0xFF);
            cl[off+31] = (uint8_t)((initialSize >> 24) & 0xFF);
            return WriteCluster(cur, cl);
        }
        uint32_t nxt = NextCluster(cur);
        if (nxt >= 0xFFF8 || nxt == 0) {
            uint32_t newCl = AllocateCluster(); if (newCl < 2) return false;
            if (!UpdateFAT(cur, (uint16_t)newCl)) return false;
            if (!UpdateFAT(newCl, 0xFFFF)) return false;
            // zero new cluster
            uint8_t zero[512]; for (int i=0;i<512;++i) zero[i]=0;
            uint32_t base = ClusterToLBA(newCl);
            for (uint8_t s=0; s<bpb.sectorsPerCluster; ++s) { if (!WriteSector(base + s, zero)) return false; }
            cur = newCl;
        } else {
            cur = nxt;
        }
    }
}

bool FAT16::FindShortEntryWithOffset(uint32_t dirCluster, const uint8_t shortName11[11], bool atRoot,
                                     uint32_t& outClusterContaining, uint32_t& outEntryOffset,
                                     uint32_t& outStartCluster, uint32_t& outFileSize, uint8_t& outAttr) {
    outClusterContaining = 0; outEntryOffset = 0; outStartCluster = 0; outFileSize = 0; outAttr = 0;
    if (atRoot) {
        uint8_t sec[512];
        for (uint32_t s=0; s<rootDirSectors; ++s) {
            if (!ReadSector(rootDirLBA + s, sec)) return false;
            for (int i=0;i<512;i+=32) {
                uint8_t fb = sec[i]; if (fb == 0x00) return false; if (fb == 0xE5) continue; uint8_t attr = sec[i+11]; if (attr==0x0F) continue;
                bool match = true; for (int j=0;j<11;++j) if (sec[i+j] != shortName11[j]) { match=false; break; }
                if (match) {
                    uint16_t cl = (uint16_t)sec[i+26] | ((uint16_t)sec[i+27] << 8);
                    outClusterContaining = 0; // root special; we'll use sector write for size update
                    outEntryOffset = (uint32_t)(s * 512 + i); // encode absolute offset for root updates
                    outStartCluster = cl;
                    outFileSize = (uint32_t)sec[i+28] | ((uint32_t)sec[i+29]<<8) | ((uint32_t)sec[i+30]<<16) | ((uint32_t)sec[i+31]<<24);
                    outAttr = attr; return true;
                }
            }
        }
        return false;
    }
    uint8_t* cl = (uint8_t*)0x2E800; uint32_t cur = dirCluster; uint32_t bytesPerCluster = bpb.bytesPerSector * bpb.sectorsPerCluster;
    while (cur >= 2 && cur < 0xFFF8) {
        if (!ReadCluster(cur, cl)) return false;
        for (uint32_t off=0; off < bytesPerCluster; off += 32) {
            uint8_t fb = cl[off]; if (fb == 0x00) break; if (fb == 0xE5) continue; uint8_t attr = cl[off+11]; if (attr==0x0F) continue;
            bool match = true; for (int j=0;j<11;++j) if (cl[off+j] != shortName11[j]) { match=false; break; }
            if (match) {
                uint16_t clow = (uint16_t)cl[off+26] | ((uint16_t)cl[off+27] << 8);
                outClusterContaining = cur; outEntryOffset = off; outAttr = attr; outStartCluster = clow;
                outFileSize = (uint32_t)cl[off+28] | ((uint32_t)cl[off+29]<<8) | ((uint32_t)cl[off+30]<<16) | ((uint32_t)cl[off+31]<<24);
                return true;
            }
        }
        uint32_t nxt = NextCluster(cur); if (nxt >= 0xFFF8 || nxt == 0) break; cur = nxt;
    }
    return false;
}

bool FAT16::AddEntryToRoot(const uint8_t shortName11[11], uint32_t startCluster, bool isDir) {
    uint8_t sec[512];
    for (uint32_t s = 0; s < rootDirSectors; ++s) {
        if (!ReadSector(rootDirLBA + s, sec)) return false;
        for (int i = 0; i < 512; i += 32) {
            uint8_t fb = sec[i];
            if (fb == 0x00 || fb == 0xE5) {
                // write entry here
                for (int j = 0; j < 11; ++j) sec[i + j] = shortName11[j];
                sec[i + 11] = isDir ? 0x10 : 0x20;
                sec[i + 26] = (uint8_t)(startCluster & 0xFF);
                sec[i + 27] = (uint8_t)((startCluster >> 8) & 0xFF);
                sec[i + 28] = sec[i + 29] = sec[i + 30] = sec[i + 31] = 0;
                return WriteSector(rootDirLBA + s, sec);
            }
        }
    }
    tty.Write((const int8_t*)"FAT16: Root directory full\n");
    return false;
}

void FAT16::PackShortName11(const int8_t* name83, uint8_t out11[11], bool& okIs83, bool upperOnly) {
    for (int i = 0; i < 11; ++i) out11[i] = ' ';
    okIs83 = true; int n = 0; int e = -1;
    for (int i = 0; name83 && name83[i]; ++i) {
        if (name83[i] == '.') { if (e >= 0) { okIs83 = false; break; } e = 0; continue; }
        int8_t c = name83[i]; if (c >= 'a' && c <= 'z' && upperOnly) c -= ('a' - 'A');
        bool ok = (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c=='_' || c=='$' || c=='~' || c=='!';
        if (!ok) { okIs83 = false; break; }
        if (e < 0) { if (n < 8) out11[n++] = (uint8_t)c; }
        else { if (e < 3) out11[8 + (e++)] = (uint8_t)c; }
    }
}

int32_t FAT16::Mkdir(const int8_t* path, int32_t parents) {
    if (!mounted || !path) { tty.Write((const int8_t*)"FAT16: Mkdir invalid\n"); return -1; }
    const int8_t* p = (path[0] == '/') ? (path + 1) : path;
    uint32_t curCl = 0; bool atRoot = true; // Root directory is special (no cluster)
    int8_t comp[13];
    while (*p) {
        int ci = 0; while (*p && *p != '/' && ci < 12) comp[ci++] = *p++;
        comp[ci] = 0; if (*p == '/') ++p; if (ci == 0) continue;
        // Uppercase comp
        for (int i = 0; comp[i]; ++i) if (comp[i] >= 'a' && comp[i] <= 'z') comp[i] -= ('a' - 'A');
        // Check if exists
        uint32_t childCl = 0, childSz = 0; bool isDir = false; bool found = false;
        if (atRoot) {
            found = FindShortNameInRoot(comp, childCl, childSz, isDir);
        } else {
            found = FindShortNameInDirCluster(curCl, comp, childCl, childSz, isDir);
        }
        if (found) {
            if (!isDir) { tty.Write((const int8_t*)"FAT16: name exists as file\n"); return -1; }
            curCl = childCl; atRoot = false; continue;
        }
        // not found; must create here
        const int8_t* q = p; while (*q == '/') ++q; bool final = (*q == 0);
        if (!parents && !final) { tty.Write((const int8_t*)"FAT16: parent missing and -p not set\n"); return -1; }
        uint8_t short11[11]; bool ok83=false; PackShortName11(comp, short11, ok83, true);
        if (!ok83) { tty.Write((const int8_t*)"FAT16: invalid 8.3 name\n"); return -1; }
        uint32_t newCl = AllocateCluster(); if (newCl < 2) { tty.Write((const int8_t*)"FAT16: no free clusters\n"); return -1; }
        if (!InitDirCluster(newCl, atRoot ? 0 : curCl)) { tty.Write((const int8_t*)"FAT16: init dir failed\n"); return -1; }
        bool ok = false;
        if (atRoot) {
            ok = AddEntryToRoot(short11, newCl, true);
            if (!ok) return -1;
        } else {
            // Walk entire directory chain to find a free entry; extend chain if needed
            uint8_t* clbuf = (uint8_t*)0x28000;
            uint32_t bytesPerCluster = bpb.bytesPerSector * bpb.sectorsPerCluster;
            uint32_t curDirCl = curCl;
            while (true) {
                if (!ReadCluster(curDirCl, clbuf)) return -1;
                uint32_t off = 0;
                for (; off < bytesPerCluster; off += 32) {
                    uint8_t fb = clbuf[off];
                    if (fb == 0x00 || fb == 0xE5) break;
                }
                if (off < bytesPerCluster) {
                    // Write short entry here
                    for (int j=0; j<11; ++j) clbuf[off+j] = short11[j];
                    clbuf[off+11] = 0x10; // ATTR: directory
                    clbuf[off+26] = (uint8_t)(newCl & 0xFF);
                    clbuf[off+27] = (uint8_t)((newCl >> 8) & 0xFF);
                    clbuf[off+28] = clbuf[off+29] = clbuf[off+30] = clbuf[off+31] = 0;
                    if (!WriteCluster(curDirCl, clbuf)) return -1;
                    ok = true;
                    break;
                }
                // No free slot in this cluster; move to next or extend
                uint32_t nxt = NextCluster(curDirCl);
                if (nxt >= 0xFFF8 || nxt == 0) {
                    // Allocate a new cluster and link it
                    uint32_t extCl = AllocateCluster();
                    if (extCl < 2) { tty.Write((const int8_t*)"FAT16: no free clusters (extend)\n"); return -1; }
                    if (!UpdateFAT(curDirCl, (uint16_t)extCl)) return -1;
                    if (!UpdateFAT(extCl, 0xFFFF)) return -1; // EOC
                    // Zero initialize new cluster
                    uint8_t zero[512]; for (int i=0;i<512;++i) zero[i]=0;
                    uint32_t baseLBA = ClusterToLBA(extCl);
                    for (uint8_t sct=0; sct<bpb.sectorsPerCluster; ++sct) {
                        if (!WriteSector(baseLBA + sct, zero)) return -1;
                    }
                    curDirCl = extCl; // loop and write into new cluster
                } else {
                    curDirCl = nxt;
                }
            }
            if (!ok) return -1;
        }
        curCl = newCl; atRoot = false;
    }
    return 0;
}

bool FAT16::FindShortNameInRoot(const int8_t* shortName83, uint32_t& outStartCluster, uint32_t& outFileSize, bool& isDir) {
    uint8_t sec[512];
    for (uint32_t s = 0; s < rootDirSectors; ++s) {
        if (!ReadSector(rootDirLBA + s, sec)) return false;
        for (int i = 0; i < 512; i += 32) {
            uint8_t first = sec[i];
            if (first == 0x00) return false;
            if (first == 0xE5) continue;
            uint8_t attr = sec[i + 11];
            if (attr == 0x0F) continue;
            // Build short name
            int8_t name[13]; int ni = 0;
            for (int j = 0; j < 8; ++j) { int8_t c = (int8_t)sec[i+j]; if (c==' ') break; name[ni++] = c; }
            int8_t ext[4]; int ei = 0; for (int j = 0; j < 3; ++j) { int8_t c = (int8_t)sec[i+8+j]; if (c==' ') break; ext[ei++] = c; }
            name[ni] = 0;
            int8_t merged[13]; int m=0;
            if (ni > 0) { String::memmove(merged + m, name, (uint32_t)ni); m += ni; }
            if (ei > 0) { merged[m++]='.'; String::memmove(merged + m, ext, (uint32_t)ei); m += ei; }
            merged[m]=0;
            // Uppercase merged for case-insensitive short-name compare
            for (int t=0; merged[t]; ++t) if (merged[t] >= 'a' && merged[t] <= 'z') merged[t] -= ('a' - 'A');
            if (String::strcmp((const uint8_t*)merged, (const uint8_t*)shortName83) == 0) {
                uint16_t cl = (uint16_t)sec[i+26] | ((uint16_t)sec[i+27] << 8);
                outStartCluster = cl;
                outFileSize = (uint32_t)sec[i+28] | ((uint32_t)sec[i+29]<<8) | ((uint32_t)sec[i+30]<<16) | ((uint32_t)sec[i+31]<<24);
                isDir = (attr & 0x10) != 0;
                return true;
            }
        }
    }
    return false;
}

bool FAT16::FindShortNameInDirCluster(uint32_t dirCluster, const int8_t* shortName83, uint32_t& outStartCluster, uint32_t& outFileSize, bool& isDir) {
    uint8_t* buf = (uint8_t*)0x24000;
    uint32_t cl = dirCluster;
    while (cl >= 2 && cl < 0xFFF8) {
        if (!ReadCluster(cl, buf)) return false;
        for (uint32_t i = 0; i < bpb.sectorsPerCluster*512; i += 32) {
            uint8_t first = buf[i];
            if (first == 0x00) break;
            if (first == 0xE5) continue;
            uint8_t attr = buf[i + 11];
            if (attr == 0x0F) continue;
        int8_t name[13]; int ni=0; for (int j=0;j<8;++j){ int8_t c=(int8_t)buf[i+j]; if(c==' ') break; name[ni++]=c; } name[ni]=0;
        int8_t ext[4]; int ei=0; for (int j=0;j<3;++j){ int8_t c=(int8_t)buf[i+8+j]; if(c==' ') break; ext[ei++]=c; } ext[ei]=0;
    int8_t merged[13]; int m=0;
    if (ni > 0) { String::memmove(merged + m, name, (uint32_t)ni); m += ni; }
    if (ei > 0) { merged[m++]='.'; String::memmove(merged + m, ext, (uint32_t)ei); m += ei; }
    merged[m]=0;
        // Uppercase merged for case-insensitive short-name compare
        for (int t=0; merged[t]; ++t) if (merged[t] >= 'a' && merged[t] <= 'z') merged[t] -= ('a' - 'A');
        if (String::strcmp((const uint8_t*)merged, (const uint8_t*)shortName83) == 0) {
            uint16_t cl = (uint16_t)buf[i+26] | ((uint16_t)buf[i+27] << 8);
            outStartCluster = cl;
            outFileSize = (uint32_t)buf[i+28] | ((uint32_t)buf[i+29]<<8) | ((uint32_t)buf[i+30]<<16) | ((uint32_t)buf[i+31]<<24);
            isDir = (attr & 0x10) != 0;
            return true;
        }
        }
        uint32_t next = NextCluster(cl);
        if (next >= 0xFFF8 || next == 0) break;
        cl = next;
    }
    return false;
}

int32_t FAT16::ReadFile(const int8_t* path, uint8_t* outBuf, uint32_t maxLen) {
    if (!mounted) return -1;
    if (!path || path[0] != '/') return -1;

    // Traverse path components from root; FAT16 root is special (no cluster id)
    const int8_t* p = path + 1; // skip leading '/'
    bool atRoot = true;
    uint32_t curDirCl = 0; // only valid when atRoot == false
    int8_t comp[13];

    // Extract components one by one
    while (*p) {
        // Read next component into comp (max 12 + nul)
        int ci = 0; while (*p && *p != '/' && ci < 12) comp[ci++] = *p++;
        comp[ci] = 0;
        // Skip consecutive '/'
        if (*p == '/') ++p;
        if (ci == 0) continue; // ignore empty components

        // Uppercase for 8.3 short-name compare
        for (int i = 0; comp[i]; ++i) if (comp[i] >= 'a' && comp[i] <= 'z') comp[i] -= ('a' - 'A');

        // Determine if this is the last component (file) or an intermediate directory
        const int8_t* q = p; while (*q == '/') ++q; bool isLast = (*q == 0);

        if (!isLast) {
            // Must descend into a directory named 'comp'
            uint32_t childCl = 0, childSz = 0; bool isDir = false; bool ok = false;
            if (atRoot) ok = FindShortNameInRoot(comp, childCl, childSz, isDir);
            else ok = FindShortNameInDirCluster(curDirCl, comp, childCl, childSz, isDir);
            if (!ok || !isDir) return -1; // path component not found or not a directory
            curDirCl = childCl; atRoot = false;
            continue;
        }

        // Last component: look up file entry in current directory (root or subdir)
        uint32_t startCl = 0, fileSz = 0; bool isDir = false; bool ok = false;
        if (atRoot) ok = FindShortNameInRoot(comp, startCl, fileSz, isDir);
        else ok = FindShortNameInDirCluster(curDirCl, comp, startCl, fileSz, isDir);
        if (!ok || isDir) return -1; // not found or is a directory

        // Read file chain into outBuf
        uint32_t bytesPerCluster = bpb.bytesPerSector * bpb.sectorsPerCluster;
        uint32_t toRead = (fileSz < maxLen) ? fileSz : maxLen;
        uint8_t* dst = outBuf;
        uint32_t read = 0;
        uint8_t* clBuf = (uint8_t*)0x26000;
        uint32_t cl = startCl;
        while (cl >= 2 && cl < 0xFFF8 && read < toRead) {
            if (!ReadCluster(cl, clBuf)) break;
            uint32_t chunk = bytesPerCluster; if (read + chunk > toRead) chunk = toRead - read;
            for (uint32_t i = 0; i < chunk; ++i) dst[read + i] = clBuf[i];
            read += chunk;
            uint32_t nxt = NextCluster(cl);
            if (nxt >= 0xFFF8 || nxt == 0) break; cl = nxt;
        }
        RecordDiskReadBytes((int32_t)read);
        return (int32_t)read;
    }
    return -1; // empty path or root
}


void FAT16::DebugInfo() {
    if (!mounted) { 
        tty.Write("FAT16: not mounted\n"); 
        return; 
    }
    tty.Write("FAT16 Debug Info\n");
    tty.Write(" bytes/sector="); 
    tty.WriteHex((uint8_t)(bpb.bytesPerSector >> 8)); 
    tty.WriteHex((uint8_t)(bpb.bytesPerSector & 0xFF)); 
    tty.PutChar('\n');
    tty.Write(" sectors/cluster="); 
    tty.WriteHex(bpb.sectorsPerCluster); 
    tty.PutChar('\n');
    tty.Write(" reserved="); 
    tty.WriteHex((uint8_t)(bpb.reservedSectors >> 8)); 
    tty.WriteHex((uint8_t)(bpb.reservedSectors & 0xFF)); 
    tty.PutChar('\n');
    tty.Write(" numFATs="); 
    tty.WriteHex(bpb.numFATs); 
    tty.PutChar('\n');
    tty.Write(" root entries="); 
    tty.WriteHex((uint8_t)(bpb.rootEntryCount >> 8)); 
    tty.WriteHex((uint8_t)(bpb.rootEntryCount & 0xFF)); 
    tty.PutChar('\n');
}

int32_t FAT16::EnumDir(const int8_t* path, DirEnumCallback callback, void* userdata) {
    if (!mounted || !callback) return -1;
    
    bool atRoot = (!path || (path[0] == '/' && path[1] == 0));
    uint32_t dirCluster = 0;
    
    if (!atRoot) {
        // Traverse path to find directory cluster
        const int8_t* p = (path[0] == '/') ? (path + 1) : path;
        int8_t comp[13];
        bool firstComponent = true;
        
        while (*p) {
            int ci = 0; while (*p && *p != '/' && ci < 12) comp[ci++] = *p++;
            comp[ci] = 0; if (*p == '/') ++p; if (ci == 0) continue;
            for (int i = 0; comp[i]; ++i) if (comp[i] >= 'a' && comp[i] <= 'z') comp[i] -= ('a' - 'A');
            
            uint32_t childCl = 0, childSz = 0;
            bool isDir = false;
            if (firstComponent) {
                if (!FindShortNameInRoot(comp, childCl, childSz, isDir)) return -1;
                firstComponent = false;
            } else {
                if (!FindShortNameInDirCluster(dirCluster, comp, childCl, childSz, isDir)) return -1;
            }
            if (!isDir) return -1;
            dirCluster = childCl;
        }
        
        if (firstComponent) atRoot = true;
    }
    
    int32_t count = 0;
    
    if (atRoot) {
        // Enumerate root directory entries
        uint8_t sec[512];
        for (uint32_t s = 0; s < rootDirSectors; ++s) {
            if (!ReadSector(rootDirLBA + s, sec)) return -1;
            for (int i = 0; i < 512; i += 32) {
                uint8_t fb = sec[i];
                if (fb == 0x00) goto done;
                if (fb == 0xE5) continue;
                uint8_t attr = sec[i + 11];
                if (attr == 0x0F) continue;
                
                DirEntry entry;
                int ni = 0;
                for (int j = 0; j < 8; ++j) {
                    int8_t c = (int8_t)sec[i + j];
                    if (c == ' ') break;
                    entry.name[ni++] = c;
                }
                int8_t ext[4]; int ei = 0;
                for (int j = 0; j < 3; ++j) {
                    int8_t c = (int8_t)sec[i + 8 + j];
                    if (c == ' ') break;
                    ext[ei++] = c;
                }
                if (!(attr & 0x10) && ei > 0) {
                    entry.name[ni++] = '.';
                    for (int k = 0; k < ei; ++k) entry.name[ni++] = ext[k];
                }
                entry.name[ni] = 0;
                entry.size = (uint32_t)sec[i + 28] | ((uint32_t)sec[i + 29] << 8) |
                             ((uint32_t)sec[i + 30] << 16) | ((uint32_t)sec[i + 31] << 24);
                entry.attr = attr;
                entry.isDir = (attr & 0x10) != 0;
                
                if (entry.name[0] == '.' && (entry.name[1] == 0 || (entry.name[1] == '.' && entry.name[2] == 0)))
                    continue;
                
                ++count;
                if (!callback(&entry, userdata)) goto done;
            }
        }
    } else {
        // Enumerate subdirectory cluster chain
        uint8_t* clusterBuf = (uint8_t*)0x2E800;
        uint32_t cl = dirCluster;
        uint32_t bytesPerCluster = bpb.bytesPerSector * bpb.sectorsPerCluster;
        
        while (cl >= 2 && cl < 0xFFF8) {
            if (!ReadCluster(cl, clusterBuf)) return -1;
            
            for (uint32_t i = 0; i < bytesPerCluster; i += 32) {
                uint8_t fb = clusterBuf[i];
                if (fb == 0x00) goto done;
                if (fb == 0xE5) continue;
                uint8_t attr = clusterBuf[i + 11];
                if (attr == 0x0F) continue;
                
                DirEntry entry;
                int ni = 0;
                for (int j = 0; j < 8; ++j) {
                    int8_t c = (int8_t)clusterBuf[i + j];
                    if (c == ' ') break;
                    entry.name[ni++] = c;
                }
                int8_t ext[4]; int ei = 0;
                for (int j = 0; j < 3; ++j) {
                    int8_t c = (int8_t)clusterBuf[i + 8 + j];
                    if (c == ' ') break;
                    ext[ei++] = c;
                }
                if (!(attr & 0x10) && ei > 0) {
                    entry.name[ni++] = '.';
                    for (int k = 0; k < ei; ++k) entry.name[ni++] = ext[k];
                }
                entry.name[ni] = 0;
                entry.size = (uint32_t)clusterBuf[i + 28] | ((uint32_t)clusterBuf[i + 29] << 8) |
                             ((uint32_t)clusterBuf[i + 30] << 16) | ((uint32_t)clusterBuf[i + 31] << 24);
                entry.attr = attr;
                entry.isDir = (attr & 0x10) != 0;
                
                if (entry.name[0] == '.' && (entry.name[1] == 0 || (entry.name[1] == '.' && entry.name[2] == 0)))
                    continue;
                
                ++count;
                if (!callback(&entry, userdata)) goto done;
            }
            
            cl = NextCluster(cl);
        }
    }
    
done:
    return count;
}
