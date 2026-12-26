#pragma once
#include <drivers/ata/ata_constants.hpp>

namespace kos::drivers::ata {
// Wrap-safe IRQ0 deadline plus independent hard ceiling when IRQ0 is masked.
constexpr bool TransferExpired(uint32_t polls,uint32_t start,uint32_t now,uint32_t ticks) {
    return polls >= ATA_TRANSFER_MAX_POLLS || (ticks && now-start >= ticks);
}
// An absent bus is not a busy drive; the caller checks presence after select.
// An ERR bit from a completed command may persist until the next command.
constexpr bool CommandSlot(uint8_t status,bool selecting=false) {
    if (status==0 || status==0xff) return selecting;
    return !(status&(ATA_STATUS_BSY|ATA_STATUS_DRQ|(selecting?0:ATA_STATUS_DF)));
}
}
