#include <drivers/ata/ata_transfer_policy.hpp>
#include <stdio.h>
using namespace kos::drivers;
using namespace kos::drivers::ata;
static_assert(ATA_TRANSFER_TIMEOUT_MS==2500);
static_assert(!TransferExpired(10000000,100,100,250),"Old poll ceiling cannot abort an unfinished transfer");
static_assert(!TransferExpired(100,0,50,250),"500ms host delay at 100Hz is not a device failure");
static_assert(!TransferExpired(100,0,249,250));
static_assert(TransferExpired(100,0,250,250));
static_assert(TransferExpired(ATA_TRANSFER_MAX_POLLS,42,42,250),"masked IRQ0 still bounded");
static_assert(!TransferExpired(100,42,42,0),"unknown clock uses polling fallback");
static_assert(TransferExpired(100,0xffffff00u,0x00000000u,250),"unsigned wrap");
static_assert(!CommandSlot(ATA_STATUS_BSY|ATA_STATUS_DRDY));
static_assert(!CommandSlot(ATA_STATUS_DRQ|ATA_STATUS_DRDY));
static_assert(!CommandSlot(ATA_STATUS_DF|ATA_STATUS_DRDY));
static_assert(CommandSlot(ATA_STATUS_DRDY));
static_assert(CommandSlot(ATA_STATUS_ERR|ATA_STATUS_DRDY),"stale error isn't busy");
static_assert(!CommandSlot(0)&&!CommandSlot(0xff),"absent selected device cannot receive commands");
static_assert(CommandSlot(0,true)&&CommandSlot(0xff,true),"absent bus may be selected then checked");
static_assert(CommandSlot(ATA_STATUS_DF,true),"a previously faulted drive need not prevent another selection");
int main(){puts("ATA PIO safe command slot, delayed transfer and bounded IRQ-off wait: PASS");}
