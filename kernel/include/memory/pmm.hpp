#pragma once
#ifndef __KOS__MEMORY__PMM_H
#define __KOS__MEMORY__PMM_H

#include <common/types.hpp>
#include <memory/memory.hpp>

namespace kos::boot { enum class Exclusion : kos::common::uint8_t; }

namespace kos { 
    namespace memory {

        // Very simple bitmap-based physical frame allocator
        // Frames are PAGE_SIZE (4KiB). The bitmap itself is stored in the .bss.
        class PMM {
            public:
    
                // Initialize the allocator with the boot memory limit and MB1/MB2 map.
                // Absent map retains legacy compatibility, never MMIO authority.
                static void Init(uint32_t memLowerKB, uint32_t memUpperKB,
                     phys_addr_t kernelStart, phys_addr_t kernelEnd,
                     const void* multibootInfo, uint32_t multibootMagic);
                // Negative result is only exclusion of firmware-described RAM;
                // never evidence of PCI resource ownership or BAR extent.
                static bool FirmwareMapAvailable();
                static bool FirmwareRamOverlap(uint64_t base, uint64_t bytes);
                static bool FirmwareAcpiRange(uint64_t base, uint64_t bytes);
                // Boot-owned physical exclusions only; not PCI granting authority.
                static bool BootResourceExclusionsAvailable();
                static kos::boot::Exclusion BootResourceOverlap(uint64_t base,uint64_t bytes);

                // Allocate one 4KiB frame; returns physical address or 0 on failure
                static phys_addr_t AllocFrame();
                // A frame below 16 MiB, identity-mapped in every address space
                // (for page directories and tables); 0 if none is left.
                static phys_addr_t AllocLowFrame();
                // A fresh user frame with a stable supervisor identity alias.
                // Returns 0 instead of using frames outside the low RAM pool.
                static phys_addr_t AllocUserFrame();
                static void FreeFrame(phys_addr_t addr);

                static uint32_t TotalFrames();
                static uint32_t FreeFrames();

            private:
                static void markRangeUsed(phys_addr_t start, phys_addr_t end);
                static void markRangeFree(phys_addr_t start, phys_addr_t end);
        };
    }
}

#endif