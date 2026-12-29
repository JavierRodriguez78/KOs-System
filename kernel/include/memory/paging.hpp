#pragma once
#ifndef __KOS__MEMORY__PAGING_H
#define __KOS__MEMORY__PAGING_H

#include <common/types.hpp>
#include <memory/memory.hpp>

namespace kos { 
    namespace memory {
        class Paging {
            public:
                // Setup initial page directory/tables and enable paging (identity maps low memory and kernel)
                static void Init(phys_addr_t kernelStart, phys_addr_t kernelEnd);

                // Map a single 4KiB page: virt -> phys with flags
                static void MapPage(virt_addr_t vaddr, phys_addr_t paddr, uint32_t flags);
                static void UnmapPage(virt_addr_t vaddr);
                static phys_addr_t GetPhys(virt_addr_t vaddr);
                // Flag bits (low 12 bits) of the page's entry; 0 if not present
                static uint32_t GetFlags(virt_addr_t vaddr);
                static void UnmapRange(virt_addr_t vaddr, uint32_t size);
                static void FlushAll();
                // Enable supervisor write protection once boot has populated
                // the fixed legacy call table. APs inherit the BSP CR0.
                static void EnableWriteProtection();
                static bool WriteProtectionEnabled();

                // Exclusive, read-only, uncached boot MMIO window. Caller
                // must independently establish the full PCI resource extent.
                // No data access here; no admission after the SMP seal.
                static constexpr uint32_t BootMmioBase=0x15400000u;
                static constexpr uint32_t BootMmioCapacity=65536u;
                static uint32_t OpenBootMmio(uint64_t resource_base,uint64_t resource_size,
                    uint32_t first_page,uint32_t pages);
                static bool CloseBootMmio(uint32_t token);
                static bool SealBootMmio();

                // Runtime, kernel-only, read-only window. Same permanent
                // supervisor PDE, distinct state after boot seal. Caller:
                // BSP thread, interrupts enabled, no locks; independently
                // certified full resource extent, no device reprogramming.
                // Open returns a lease only after all CPU acknowledgments.
                enum class RuntimeMmioState : uint8_t { Idle, Installing, Active, Revoking, Quarantined };
                struct RuntimeMmioPin { uint32_t ticket, address; };
                static constexpr uint32_t RuntimeMmioMaxPins=8;
                static uint32_t OpenRuntimeMmio(uint64_t resource_base,uint64_t resource_size,
                    uint32_t first_page,uint32_t pages,uint32_t byte_offset,uint32_t bytes);
                // Borrow only the requested bytes; each pin must be returned
                // exactly once after the last access. No pointer may outlive it.
                static RuntimeMmioPin PinRuntimeMmio(uint32_t lease,uint32_t offset,uint32_t bytes);
                static bool UnpinRuntimeMmio(uint32_t lease,uint32_t ticket);
                static bool CloseRuntimeMmio(uint32_t lease);
                static RuntimeMmioState GetRuntimeMmioState();

            // Convenience helpers
            static void MapRange(virt_addr_t vaddr, phys_addr_t paddr, uint32_t size, uint32_t flags);
            static void RemapPageFlags(virt_addr_t vaddr, uint32_t flags);
            static void RemapRangeFlags(virt_addr_t vaddr, uint32_t size, uint32_t flags);

                // Flags similar to x86: present(1), rw(2), user(4), write-through(8), cache-disable(16), accessed(32)
                enum Flags { Present=1, RW=2, User=4, WriteThrough=8, CacheDisable=16, Accessed=32 }; 
        };      


        // A program's own memory: a page directory sharing the kernel's
        // mappings, with private pages for the program region
        // (0x01000000-0x02000000) and its own API page (0x7F000).
        // Directories are named by their physical address; 0 is the kernel's.
        class AddressSpace {
            public:
                static constexpr uint32_t kProgramBase = 0x01000000u;
                static constexpr uint32_t kProgramEnd = 0x02000000u;
                // New space with one reference and a copy of the current API page; 0 if out of memory
                static uint32_t Create();
                // Build an inactive user directory with no legacy API page.
                // Its first reference belongs to the kernel caller. Do not
                // assign it to a thread before its initial context is validated.
                static uint32_t CreateUser();
                // Lock in an initial user context: the space can no longer
                // be edited by staging APIs or attached to a second task.
                static bool ClaimUserStart(uint32_t pd, virt_addr_t ip, virt_addr_t top);
                // Allocate zeroed, owned pages, or leave the space unchanged.
                // The caller must exclusively own an inactive staging space.
                static bool MapUserPages(uint32_t pd, virt_addr_t first,
                                         uint32_t count, bool writable);
                // Present/User/RW as effective across BOTH levels of the walk.
                static uint32_t EffectiveFlags(uint32_t pd, virt_addr_t address);
                // Checked, bounded initializer for a private staging space.
                // Writes through a supervisor window onto the frame, not via a user VA.
                static bool InitializeUserPage(uint32_t pd, virt_addr_t page,
                                               const void* src, uint32_t bytes,
                                               uint32_t offset = 0);
#if defined(KOS_RING3_PAGING_TEST) || defined(KOS_RING3_ELF_TEST)
                static void TestFailAllocAfter(int32_t successful);
                static phys_addr_t TestPhysicalAddress(uint32_t pd, virt_addr_t address);
                // The first bytes of a mapped page, read through the kernel's window
                static bool TestReadUserPage(uint32_t pd, virt_addr_t page, void* out, uint32_t bytes);
#endif
                static void Retain(uint32_t pd);
                // Drops a reference; the last one frees the program's memory
                static void Release(uint32_t pd);
                // The thread running the space's program holds one reference
                // to it and one to `parent`, the space it left; if that thread
                // is ended, ReleaseOwnedBy drops both.
                static void SetOwner(uint32_t pd, uint32_t tid, uint32_t parent);
                static void ReleaseOwnedBy(uint32_t tid);
                // Load `pd` (0 = kernel) on this CPU
                static void Activate(uint32_t pd);
                static uint32_t KernelDirectory();
                static uint32_t Count();
                static uint32_t ProgramPages(uint32_t pd);
        };
    }
}

#endif