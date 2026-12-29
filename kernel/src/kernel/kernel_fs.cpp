#include <drivers/keyboard/keyboard_layout.hpp>
#include <kernel/fs.hpp>
#include <drivers/ata/ata.hpp>
#include <fs/fat16.hpp>
#include <fs/fat32.hpp>
#include <console/logger.hpp>
#include <kernel/globals.hpp>
#include <hwinfo/disk_store.hpp>

using namespace kos;
using namespace kos::drivers::ata;
using namespace kos::fs;
using namespace kos::drivers;

namespace kos { namespace kernel {

// Prepare ATA drivers for all 4 IDE positions and FAT instances for scanning
static ATADriver g_ata_p0m(ATADriver::Primary, ATADriver::Master);
static ATADriver g_ata_p0s(ATADriver::Primary, ATADriver::Slave);
static ATADriver g_ata_p1m(ATADriver::Secondary, ATADriver::Master);
static ATADriver g_ata_p1s(ATADriver::Secondary, ATADriver::Slave);

static FAT32 g_fs32_p0m(&g_ata_p0m);
static FAT32 g_fs32_p0s(&g_ata_p0s);
static FAT32 g_fs32_p1m(&g_ata_p1m);
static FAT32 g_fs32_p1s(&g_ata_p1s);

// Simple FAT16 instances with no pre-known startLBA
static FAT16 g_fs16_p0m(&g_ata_p0m);
static FAT16 g_fs16_p0s(&g_ata_p0s);
static FAT16 g_fs16_p1m(&g_ata_p1m);
static FAT16 g_fs16_p1s(&g_ata_p1s);

namespace {
struct Candidate { ATADriver* ata; FAT32* fs32; FAT16* fs16; const char* name; const char* location; };

// The disk inventory (#332): identity from IDENTIFY DEVICE, partitions from
// sector 0. Only commands that read: IDENTIFY and READ SECTORS.
void CaptureDisks(Candidate* cands, unsigned n, const bool* probed, int mounted, const char* fs, uint32_t start) {
    static uint8_t sector0[512];
    for (unsigned i = 0; i < n; ++i) {
        ATADriver& ata = *cands[i].ata;
        if (!probed[i]) { ata.Activate(); (void)ata.Identify(); }
        kos::hwinfo::disk::Disk d;
        d.location = cands[i].location;
        d.bus = "ATA PIO";
        if (const uint16_t* words = ata.IdentifyData()) {
            if (kos::hwinfo::disk::ParseIdentify(words, d.id)) {
                d.kind = kos::hwinfo::disk::Kind::Ata;
                if (ata.ReadSectors(0, 1, sector0))
                    kos::hwinfo::disk::ParseSector0(sector0, d.id.sectors, d.table);
            } else {
                d.kind = kos::hwinfo::disk::Kind::NoIdentity;
            }
        } else if (ata.PacketDevice()) {
            d.kind = kos::hwinfo::disk::Kind::Packet;
        }
        const int32_t index = kos::hwinfo::NoteDisk(d);
        if (int(i) == mounted && index >= 0) kos::hwinfo::NoteVolume(fs, index, start, true);
    }
    kos::hwinfo::NoteStorageLimitations();
    kos::hwinfo::LogDiskInventory();
}
}  // namespace

bool ScanAndMountFilesystems()
{
    Candidate cands[] = {
        { &g_ata_p0m, &g_fs32_p0m, &g_fs16_p0m, "Primary Master", "ata0-master" },
        { &g_ata_p0s, &g_fs32_p0s, &g_fs16_p0s, "Primary Slave", "ata0-slave" },
        { &g_ata_p1m, &g_fs32_p1m, &g_fs16_p1m, "Secondary Master", "ata1-master" },
        { &g_ata_p1s, &g_fs32_p1s, &g_fs16_p1s, "Secondary Slave", "ata1-slave" }
    };
    constexpr unsigned kCount = sizeof(cands) / sizeof(cands[0]);
    bool probed[kCount] = {};
    int mounted = -1;
    const char* fs = nullptr;
    uint32_t start = 0;

    Logger::Log("Scanning ATA devices for filesystems");
    for (unsigned i = 0; i < kCount && mounted < 0; ++i) {
        cands[i].ata->Activate();
        Logger::LogKV("Probe", cands[i].name);
        probed[i] = true;
        if (!cands[i].ata->Identify()) {
            Logger::LogKV("No ATA device detected at", cands[i].name);
            continue;
        }
        if (cands[i].fs32->Mount()) {
            Logger::LogKV("FAT32 mounted on", cands[i].name);
            Logger::LogStatus("Filesystem ready", true);
            SetMountedFilesystem(cands[i].fs32);
            mounted = int(i); fs = "FAT32"; start = cands[i].fs32->VolumeStart();
        } else {
            Logger::LogKV("Not FAT32 at", cands[i].name);
            Logger::LogStatus("FAT32 mount failed", false);
            if (cands[i].fs16->Mount()) {
                Logger::LogKV("FAT16 mounted on", cands[i].name);
                Logger::LogStatus("Filesystem ready", true);
                SetMountedFilesystem(cands[i].fs16);
                mounted = int(i); fs = "FAT16"; start = cands[i].fs16->VolumeStart();
            }
        }
    }
    if (mounted >= 0) kos::drivers::keyboard::layout::Load();   // ES unless /ETC/KEYBOARD.CFG says otherwise
    else Logger::Log("No filesystem mounted; continuing without disk");
    CaptureDisks(cands, kCount, probed, mounted, fs, start);
    return mounted >= 0;
}

} }
