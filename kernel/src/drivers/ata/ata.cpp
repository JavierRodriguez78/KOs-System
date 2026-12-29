#include <drivers/ata/ata.hpp>
#include <drivers/ata/ata_constants.hpp>
#include <drivers/ata/ata_transfer_policy.hpp>
#include <process/timer.hpp>
#include <console/logger.hpp>

using namespace kos::drivers::ata;
using namespace kos::common;

namespace {
class TransferDeadline {
    uint32_t start = kos::process::PIT::TickCount();
    uint32_t ticks = (kos::process::PIT::GetFrequency() * ATA_TRANSFER_TIMEOUT_MS + 999u) / 1000u;

public:
    bool Expired(uint32_t polls) const {
        // The polling ceiling also covers early boot or a stalled/masked IRQ0.
        if (polls >= ATA_TRANSFER_MAX_POLLS) return true;
        return (polls & 255u) == 0 &&
            TransferExpired(polls, start, kos::process::PIT::TickCount(), ticks);
    }
};
}

ATADriver::ATADriver(ATADriver::Bus bus, ATADriver::Drive drive)
    : dataPort((uint16_t)bus),
      errorPort((uint16_t)bus + 1),
      sectorCountPort((uint16_t)bus + 2),
      lbaLowPort((uint16_t)bus + 3),
      lbaMidPort((uint16_t)bus + 4),
      lbaHighPort((uint16_t)bus + 5),
      driveHeadPort((uint16_t)bus + 6),
      commandPort((uint16_t)bus + 7),
      controlPort((uint16_t)((bus == Primary) ? ATA_PRIMARY_CONTROL_PORT : ATA_SECONDARY_CONTROL_PORT))
{
    ioBase = (uint16_t)bus;
    driveSel = drive;
}

ATADriver::~ATADriver() {}

void ATADriver::Activate() {
    // Disable IDE IRQs (nIEN=1) since we use polling to avoid unhandled IRQ14 (0x2E)
    controlPort.Write(ATA_CTRL_nIEN);
}

void ATADriver::SelectDrive() {
    uint8_t driveSelValue = ATA_DRIVE_LBA; // LBA bit set, master
    if (driveSel == Slave){
        driveSelValue |= ATA_DRIVE_SLAVE ;
    } 
    driveHeadPort.Write(driveSelValue);
    // 400ns delay by reading alternate status
    for (int32_t i = 0; i < ATA_DELAY_400NS_READS; ++i){
        (void)controlPort.Read();
    } 
}

bool ATADriver::Identify() {
    identified = false;
    packetSignature = false;
    // Select drive
    SelectDrive();
    // Clear LBA regs and sector count
    sectorCountPort.Write(0);
    lbaLowPort.Write(0);
    lbaMidPort.Write(0);
    lbaHighPort.Write(0);
    // Send IDENTIFY (0xEC)
    commandPort.Write(0xEC);

    // Poll for status. If status is 0, no device. If ERR set, not ATA (maybe ATAPI).
    for (int32_t i = 0; i < ATA_IDENTIFY_TIMEOUT; ++i) {
        uint8_t s = commandPort.Read();
        if (s == 0x00) return false; // no device
        if (s & ATA_STATUS_ERR) {             // ERR => not ATA
            // An ATAPI device aborts IDENTIFY DEVICE and leaves its signature.
            packetSignature = s != 0xFF && lbaMidPort.Read() == 0x14 && lbaHighPort.Read() == 0xEB;
            return false;
        }
        if (!(s & ATA_STATUS_BSY) && (s & ATA_STATUS_DRQ)) {
            // DRQ ready: keep the 256 IDENTIFY words for the disk inventory
            for (int w = 0; w < ATA_WORDS_PER_SECTOR; ++w) identifyWords[w] = dataPort.Read();
            identified = true;
            return true;
        }
    }
    return false; // timeout
}

bool ATADriver::WaitForCommandSlot(bool selecting) {
    // ATA command registers may not be programmed while BSY/DRQ are set.
    // ERR from a previous command is not sticky permission to send another
    // while it is still busy. A floating/absent bus is checked separately
    // after drive select, so another drive can still be probed.
    const TransferDeadline deadline;
    for (uint32_t polls=0; !deadline.Expired(polls); ++polls) {
        const uint8_t status=commandPort.Read();
        if (CommandSlot(status,selecting)) return true;
        if (!selecting && (status==0 || status==0xff ||
                            (!(status&ATA_STATUS_BSY) && (status&ATA_STATUS_DF)))) return false;
    }
    kos::console::Logger::Log("ATA: previous command still busy; new command not issued");
    return false;
}

bool ATADriver::WaitForReady() {
    // Poll status with timeout: Bit7=BSY, Bit3=DRQ, Bit0=ERR, Bit5=DF
    uint8_t status;
    const TransferDeadline deadline;
    int32_t ffStreak = 0;
    for (uint32_t polls = 0; !deadline.Expired(polls); ++polls) {
        status = commandPort.Read();
        if (status == 0xFF) { // floating bus => no device
            if (++ffStreak > ATA_NO_DEVICE_FF_STREAK_LIMIT) return false;
        } else {
            ffStreak = 0;
        }
        // The other status bits are not meaningful while BSY is set.
        if (status & ATA_STATUS_BSY) continue;
        if (status & (ATA_STATUS_ERR | ATA_STATUS_DF)) return false;
        if (status & ATA_STATUS_DRQ) return true;
    }
    kos::console::Logger::Log("ATA: timed out waiting for data (DRQ)");
    return false;
}

bool ATADriver::WaitForCompletion() {
    // Let the device update status before polling it after a PIO block or
    // a non-data command. Do not send the next command with BSY or DRQ set.
    for (int32_t i = 0; i < ATA_DELAY_400NS_READS; ++i) (void)controlPort.Read();
    const TransferDeadline deadline;
    for (uint32_t polls = 0; !deadline.Expired(polls); ++polls) {
        const uint8_t status = commandPort.Read();
        if (status == 0xFF || status == 0) return false;
        if (status & ATA_STATUS_BSY) continue;
        if (status & (ATA_STATUS_ERR | ATA_STATUS_DF)) return false;
        if (!(status & ATA_STATUS_DRQ)) return true;
    }
    kos::console::Logger::Log("ATA: timed out waiting for command completion");
    return false;
}

bool ATADriver::ReadSectors(uint32_t lba, uint8_t sectorCount, uint8_t* buffer) {
    if (sectorCount == 0){
        return true;
    } 

    if (!WaitForCommandSlot(true)) return false;
    SelectDrive();
    // Program drive/head first with high LBA bits and LBA mode
    uint8_t driveHead = 0xE0 | (driveSel == Slave ? 0x10 : 0) | ((lba >> 24) & 0x0F);
    driveHeadPort.Write(driveHead);

    for (int32_t i = 0; i < ATA_DELAY_400NS_READS; ++i){
         (void)controlPort.Read(); // 400ns
    }

    // Quick presence check: if status reads 0xFF or 0x00 consistently, assume no device
    {
        int32_t tries = ATA_NO_DEVICE_CHECK_LIMIT; int32_t ffCount = 0; int32_t zCount = 0; bool anyOther = false;
        while (tries--) {
            uint8_t s = commandPort.Read();
            if (s == 0xFF) ffCount++; else if (s == 0x00) zCount++; else { anyOther = true; break; }
        }
        if (!anyOther && (ffCount > ATA_NO_DEVICE_THRESHOLD || zCount > ATA_NO_DEVICE_THRESHOLD)) {
            return false;
        }
    }

    // Then set sector count and LBA low/mid/high
    if (!WaitForCommandSlot()) return false;
    sectorCountPort.Write(sectorCount);
    lbaLowPort.Write((uint8_t)(lba & 0xFF));
    lbaMidPort.Write((uint8_t)((lba >> 8) & 0xFF));
    lbaHighPort.Write((uint8_t)((lba >> 16) & 0xFF));
    
    // Send READ SECTORS (0x20)(LBA28)
    commandPort.Write(ATA_CMD_READ_SECTORS);
    
    // Read each sector
    for (uint8_t s = 0; s < sectorCount; ++s) {
        if (!WaitForReady()){
            return false;
        } 
        // Each sector is 512 bytes = 256 words
        for (int32_t i = 0; i < ATA_WORDS_PER_SECTOR; ++i) {
            uint16_t word = dataPort.Read();
            buffer[s*ATA_SECTOR_SIZE + i*2 + 0] = (uint8_t)(word & 0xFF);
            buffer[s*ATA_SECTOR_SIZE + i*2 + 1] = (uint8_t)((word >> 8) & 0xFF);
        }
    }
    // A PIO data block is not the final ATA command status. Check it before
    // returning success and allowing the next read/write to program registers.
    return WaitForCompletion();
}

bool ATADriver::WriteSectors(uint32_t lba, uint8_t sectorCount, const uint8_t* buffer) {
    if (sectorCount == 0) return true;
    if (!WaitForCommandSlot(true)) return false;

    SelectDrive();
    uint8_t driveHead = 0xE0 | (driveSel == Slave ? 0x10 : 0) | ((lba >> 24) & 0x0F);
    driveHeadPort.Write(driveHead);
    for (int32_t i = 0; i < ATA_DELAY_400NS_READS; ++i) { (void)controlPort.Read(); }

    // Presence check similar to read
    {
        int32_t tries = ATA_NO_DEVICE_CHECK_LIMIT; int32_t ffCount = 0; int32_t zCount = 0; bool anyOther = false;
        while (tries--) {
            uint8_t s = commandPort.Read();
            if (s == 0xFF) ffCount++; else if (s == 0x00) zCount++; else { anyOther = true; break; }
        }
        if (!anyOther && (ffCount > ATA_NO_DEVICE_THRESHOLD || zCount > ATA_NO_DEVICE_THRESHOLD)) {
            return false;
        }
    }

    if (!WaitForCommandSlot()) return false;
    sectorCountPort.Write(sectorCount);
    lbaLowPort.Write((uint8_t)(lba & 0xFF));
    lbaMidPort.Write((uint8_t)((lba >> 8) & 0xFF));
    lbaHighPort.Write((uint8_t)((lba >> 16) & 0xFF));

    // WRITE SECTORS (0x30)
    commandPort.Write(ATA_CMD_WRITE_SECTORS);

    for (uint8_t s = 0; s < sectorCount; ++s) {
        if (!WaitForReady()) return false;
        // Write 256 words per sector
        for (int32_t i = 0; i < ATA_WORDS_PER_SECTOR; ++i) {
            uint16_t word = (uint16_t)buffer[s*ATA_SECTOR_SIZE + i*2 + 0] |
                            (uint16_t)((uint16_t)buffer[s*ATA_SECTOR_SIZE + i*2 + 1] << 8);
            dataPort.Write(word);
        }
    }
    // The final data word is not WRITE SECTORS completion. On a
    // write-through backend it may still be busy with the host write.
    // Wait for that completion before issuing a separate FLUSH CACHE.
    if (!WaitForCompletion()) return false;
    commandPort.Write(0xE7);
    return WaitForCompletion();
}
