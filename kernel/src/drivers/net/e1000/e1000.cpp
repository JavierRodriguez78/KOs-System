#include <drivers/net/e1000/e1000.hpp>
#include <drivers/net/e1000/e1000_consts.hpp>
#include <console/logger.hpp>
#include <arch/x86/hardware/pci/peripheral_component_intercontroller.hpp>
#include <arch/x86/hardware/pci/peripheral_component_inter_connect_device_descriptor.hpp>
#include "include/net/nic.hpp"
#include <memory/paging.hpp>
#include <memory/heap.hpp>
#include <lib/stdio.hpp>
#include <lib/string.hpp>

using namespace kos::console;
using namespace kos::arch::x86::hardware::pci;
using namespace kos::drivers::net::e1000; // bring constants into scope
using namespace kos::memory;
using namespace kos::lib;

// Forward declaration of the driver instance (set during Activate)
static E1000Driver* g_e1000_instance = nullptr;

// Forward declare RX submission function
extern "C" void e1000_submit_rx_frame(const kos::common::uint8_t* frame, kos::common::uint32_t len);

E1000Driver::E1000Driver() {}

bool E1000Driver::enable_pci_bus_mastering() {
    PeripheralComponentIntercontroller pci;
    const uint32_t PCI_COMMAND_OFFSET = 0x04;
    const uint32_t PCI_COMMAND_IO = 0x1;
    const uint32_t PCI_COMMAND_MEMORY = 0x2;
    const uint32_t PCI_COMMAND_BUS_MASTER = 0x4;

    uint32_t cmd = pci.Read(bus_, dev_, fn_, PCI_COMMAND_OFFSET);
    cmd |= (PCI_COMMAND_IO | PCI_COMMAND_MEMORY | PCI_COMMAND_BUS_MASTER);
    pci.Write(bus_, dev_, fn_, PCI_COMMAND_OFFSET, cmd);

    const uint32_t verify = pci.Read(bus_, dev_, fn_, PCI_COMMAND_OFFSET);
    return (verify & PCI_COMMAND_BUS_MASTER) != 0;
}

uint32_t E1000Driver::mmio_read32(uint32_t reg) {
    if (!mmio_base_) return 0;
    volatile uint32_t* addr = reinterpret_cast<volatile uint32_t*>(mmio_base_ + reg);
    return *addr;
}

void E1000Driver::mmio_write32(uint32_t reg, uint32_t val) {
    if (!mmio_base_) return;
    volatile uint32_t* addr = reinterpret_cast<volatile uint32_t*>(mmio_base_ + reg);
    *addr = val;
}

void E1000Driver::read_mac_address(uint8_t mac[6]) {
    Logger::Log("e1000: Reading MAC address from hardware...");
    
    uint32_t ral = mmio_read32(REG_RAL0);
    uint32_t rah = mmio_read32(REG_RAH0);
    
    char buf[32];
    kos::sys::snprintf(buf, sizeof(buf), "0x%08X", ral);
    Logger::LogKV("e1000.RAL0", buf);
    kos::sys::snprintf(buf, sizeof(buf), "0x%08X", rah);
    Logger::LogKV("e1000.RAH0", buf);
    
    mac[0] = (uint8_t)(ral & 0xFF);
    mac[1] = (uint8_t)((ral >> 8) & 0xFF);
    mac[2] = (uint8_t)((ral >> 16) & 0xFF);
    mac[3] = (uint8_t)((ral >> 24) & 0xFF);
    mac[4] = (uint8_t)(rah & 0xFF);
    mac[5] = (uint8_t)((rah >> 8) & 0xFF);
    
    char mac_str[18];
    kos_nic_format_mac(mac, mac_str);
    Logger::LogKV("e1000.mac", mac_str);
}

bool E1000Driver::set_mac_address(const uint8_t mac[6]) {
    if (!mmio_base_) return false;
    constexpr uint32_t valid = 1u << 31;
    const uint32_t old_low = mmio_read32(REG_RAL0), old_high = mmio_read32(REG_RAH0);
    const uint32_t low = uint32_t(mac[0]) | (uint32_t(mac[1]) << 8) |
                         (uint32_t(mac[2]) << 16) | (uint32_t(mac[3]) << 24);
    const uint32_t high = (old_high & 0x7FFF0000u) | valid |
                          uint32_t(mac[4]) | (uint32_t(mac[5]) << 8);
    mmio_write32(REG_RAH0, old_high & ~valid);
    mmio_write32(REG_RAL0, low);
    mmio_write32(REG_RAH0, high);
    if (mmio_read32(REG_RAL0) == low && mmio_read32(REG_RAH0) == high) return true;
    mmio_write32(REG_RAH0, high & ~valid);
    mmio_write32(REG_RAL0, old_low);
    mmio_write32(REG_RAH0, old_high);
    return false;
}

bool E1000Driver::init_hardware() {
    if (!mmio_base_) {
        Logger::Log("e1000: MMIO base not mapped, cannot initialize");
        return false;
    }
    
    // Global reset
    mmio_write32(REG_CTRL, mmio_read32(REG_CTRL) | 0x04000000); // Set RST bit
    for (volatile int i = 0; i < 100000; ++i); // Wait for reset
    
    // Disable interrupts
    mmio_write32(REG_IMC, 0xFFFFFFFF);
    
    // Set up device control - enable link, full duplex
    uint32_t ctrl = mmio_read32(REG_CTRL);
    ctrl |= (1 << 6);  // SLU (Set Link Up)
    ctrl &= ~(1 << 11); // Clear LRST
    mmio_write32(REG_CTRL, ctrl);
    
    // Initialize TX ring
    if (!init_tx_ring()) {
        Logger::Log("e1000: TX ring initialization failed");
        return false;
    }
    
    // Initialize RX ring
    if (!init_rx_ring()) {
        // TX was configured but not enabled, so the DMA pages are still ours.
        free_unstarted_tx_ring();
        Logger::Log("e1000: RX ring initialization failed");
        return false;
    }
    
    mmio_write32(REG_TIPG, 0x00702008); // copper inter-packet gap
    mmio_write32(REG_TCTL, TCTL_EN | TCTL_PSP | (15 << TCTL_CT_SHIFT) | (64 << TCTL_COLD_SHIFT));
    Logger::Log("e1000: hardware initialization complete");
    return true;
}

void E1000Driver::free_unstarted_tx_ring() {
    for (auto& buffer : tx_buffers_) {
        if (buffer) Heap::Free(buffer);
        buffer = nullptr;
    }
    if (tx_descs_) Heap::Free(tx_descs_);
    tx_descs_ = nullptr;
}

bool E1000Driver::init_tx_ring() {
    // A page-aligned object that fits one page has a contiguous DMA range
    // even when the kernel heap's neighboring pages are not contiguous.
    constexpr uint32_t page_size = 4096;
    constexpr uint32_t ring_bytes = sizeof(TxDesc) * TX_DESC_COUNT;
    static_assert(sizeof(TxDesc) == 16 && ring_bytes % 128 == 0 && ring_bytes <= page_size);
    static_assert(TX_DESC_COUNT >= 2 && TX_BUFFER_SIZE <= page_size);

    tx_descs_ = static_cast<TxDesc*>(Heap::Alloc(ring_bytes, page_size));
    if (!tx_descs_) return false;
    const phys_addr_t tx_desc_phys = Paging::GetPhys((virt_addr_t)(uintptr_t)tx_descs_);
    if (!tx_desc_phys) {
        free_unstarted_tx_ring();
        return false;
    }

    for (uint32_t i = 0; i < TX_DESC_COUNT; ++i) {
        tx_buffers_[i] = static_cast<uint8_t*>(Heap::Alloc(TX_BUFFER_SIZE, page_size));
        const auto phys = tx_buffers_[i] ? Paging::GetPhys((virt_addr_t)(uintptr_t)tx_buffers_[i]) : 0;
        if (!phys) {
            free_unstarted_tx_ring();
            return false;
        }
        tx_descs_[i] = TxDesc{};
        tx_descs_[i].addr = static_cast<uint64_t>(phys);
    }
    tx_head_ = tx_tail_ = 0;
    tx_stats_ = TxStats{};
    __atomic_thread_fence(__ATOMIC_RELEASE);

    // Configure TX registers
    mmio_write32(REG_TDBAL, (uint32_t)tx_desc_phys);
    mmio_write32(REG_TDBAH, 0);
    mmio_write32(REG_TDLEN, TX_DESC_COUNT * sizeof(TxDesc));
    mmio_write32(REG_TDH, 0);
    mmio_write32(REG_TDT, 0);
    
    Logger::Log("e1000: TX ring initialized");
    return true;
}

bool E1000Driver::init_rx_ring() {
    // Allocate RX descriptors (must be 16-byte aligned)
    rx_descs_ = (RxDesc*)Heap::Alloc(sizeof(RxDesc) * RX_DESC_COUNT, 16);
    if (!rx_descs_) return false;
    
    // Allocate RX buffers
    rx_buffers_ = (uint8_t**)Heap::Alloc(sizeof(uint8_t*) * RX_DESC_COUNT);
    if (!rx_buffers_) {
        Heap::Free(rx_descs_);
        return false;
    }
    
    // Initialize RX descriptors
    for (uint32_t i = 0; i < RX_DESC_COUNT; ++i) {
        rx_buffers_[i] = (uint8_t*)Heap::Alloc(RX_BUFFER_SIZE, 16);
        if (!rx_buffers_[i]) {
            // Cleanup on failure
            for (uint32_t j = 0; j < i; ++j) {
                Heap::Free(rx_buffers_[j]);
            }
            Heap::Free(rx_buffers_);
            Heap::Free(rx_descs_);
            return false;
        }
        
        const phys_addr_t rx_buf_phys = Paging::GetPhys((virt_addr_t)(uintptr_t)rx_buffers_[i]);
        if (!rx_buf_phys) {
            for (uint32_t j = 0; j <= i; ++j) {
                if (rx_buffers_[j]) Heap::Free(rx_buffers_[j]);
            }
            Heap::Free(rx_buffers_);
            Heap::Free(rx_descs_);
            return false;
        }

        rx_descs_[i].addr = (uint64_t)(uint32_t)rx_buf_phys;
        rx_descs_[i].length = 0;
        rx_descs_[i].checksum = 0;
        rx_descs_[i].status = 0;
        rx_descs_[i].errors = 0;
        rx_descs_[i].special = 0;
    }
    
    rx_head_ = 0;
    rx_tail_ = RX_DESC_COUNT - 1;

    const phys_addr_t rx_desc_phys = Paging::GetPhys((virt_addr_t)(uintptr_t)rx_descs_);
    if (!rx_desc_phys) {
        return false;
    }
    
    // Configure RX registers
    mmio_write32(REG_RDBAL, (uint32_t)rx_desc_phys);
    mmio_write32(REG_RDBAH, 0);
    mmio_write32(REG_RDLEN, RX_DESC_COUNT * sizeof(RxDesc));
    mmio_write32(REG_RDH, 0);
    mmio_write32(REG_RDT, RX_DESC_COUNT - 1);
    
    // Enable RX
    mmio_write32(REG_RCTL, RCTL_EN | RCTL_BAM | (1u << 26));  // Enable RX, broadcast accept, strip CRC
    
    Logger::Log("e1000: RX ring initialized");
    return true;
}

namespace {
constexpr uint8_t tx_done = 1u << 0;
constexpr uint8_t tx_errors = (1u << 1) | (1u << 2) | (1u << 3); // EC, LC and TU
constexpr uint8_t tx_command = (1u << 0) | (1u << 1) | (1u << 3); // EOP, IFCS and RS

class TxGuard {
    kos::arch::x86::smp::SpinLock& lock_;
    uint32_t flags_;
public:
    explicit TxGuard(kos::arch::x86::smp::SpinLock& lock)
        : lock_(lock), flags_(kos::arch::x86::smp::SpinLockIrqSave(lock)) {}
    ~TxGuard() { kos::arch::x86::smp::SpinUnlockIrqRestore(lock_, flags_); }
};
}

void E1000Driver::tx_reclaim_locked() {
    if (!tx_descs_) return;
    // The device completes in order. Never use TDH as proof of completion.
    while (tx_head_ != tx_tail_) {
        const auto status = __atomic_load_n(&tx_descs_[tx_head_].status, __ATOMIC_ACQUIRE);
        if (!(status & tx_done)) break;
        // On coherent x86, acquire pairs the observed device write-back
        // with subsequent CPU reuse of this descriptor and its buffer.
        if (status & tx_errors) ++tx_stats_.errors;
        ++tx_stats_.reclaimed;
        --tx_stats_.pending;
        tx_head_ = (tx_head_ + 1) % TX_DESC_COUNT;
    }
}

bool E1000Driver::tx_enqueue_locked(const uint8_t* data, uint32_t len) {
    // Accept a complete L2 frame without FCS (the device pads/appends FCS).
    if (!tx_descs_ || !data || len < 14 || len > TX_BUFFER_SIZE) {
        ++tx_stats_.invalid;
        return false;
    }
    tx_reclaim_locked();
    const uint32_t next = (tx_tail_ + 1) % TX_DESC_COUNT;
    // Leave one descriptor unused: TDT == TDH is the hardware empty state.
    if (next == tx_head_) {
        ++tx_stats_.full;
        return false;
    }
    auto& desc = tx_descs_[tx_tail_];
    String::memmove(tx_buffers_[tx_tail_], data, len);
    desc.status = 0;
    desc.length = static_cast<uint16_t>(len);
    desc.cmd = tx_command;
    tx_tail_ = next;
    ++tx_stats_.queued;
    ++tx_stats_.pending;
    return true;
}

void E1000Driver::tx_publish_locked() {
    // Coherent write-back DMA memory on x86 is store-ordered before the
    // uncached MMIO doorbell. The release fence keeps compiler ordering.
    __atomic_thread_fence(__ATOMIC_RELEASE);
    mmio_write32(REG_TDT, tx_tail_);
}

bool E1000Driver::tx_send(const uint8_t* data, uint32_t len) {
    TxGuard guard(tx_lock_);
    if (!tx_enqueue_locked(data, len)) return false;
    tx_publish_locked();
    return true; // accepted by the ring, not an end-to-end acknowledgement
}

E1000Driver::TxStats E1000Driver::tx_stats() {
    TxGuard guard(tx_lock_);
    tx_reclaim_locked();
    return tx_stats_;
}

void E1000Driver::tx_poll() {
    TxGuard guard(tx_lock_);
    tx_reclaim_locked();
}

#ifdef KOS_E1000_TX_TEST
bool E1000Driver::probe_tx_ring(const uint8_t mac[6]) {
    uint8_t frame[1514];
    auto fill = [&](uint32_t seq) {
        const uint32_t len = seq % 2 ? sizeof(frame) : 60;
        for (uint32_t i = 0; i < len; ++i) frame[i] = static_cast<uint8_t>(seq + 31 * i);
        const uint8_t peer[6] = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
        String::memmove(frame, peer, 6);
        String::memmove(frame + 6, mac, 6);
        frame[12] = 0x88;
        frame[13] = 0xB5; // IEEE local experimental EtherType, private QEMU socket
        frame[14] = static_cast<uint8_t>(seq >> 8);
        frame[15] = static_cast<uint8_t>(seq);
        return len;
    };
    if (tx_send(nullptr, 60) || tx_send(frame, 13) || tx_send(frame, TX_BUFFER_SIZE + 1)) return false;
    auto drain = [&]() {
        for (uint32_t polls = 0; polls < 1000000; ++polls) {
            if (tx_stats().pending == 0) return true;
            asm volatile("pause");
        }
        return false;
    };

    constexpr uint32_t bursts = 12;
    uint32_t seq = 0;
    for (uint32_t batch = 0; batch < bursts; ++batch) {
        // Withhold the doorbell to force real backpressure deterministically,
        // then let the NIC DMA and reclaim DD before the next wrap.
        {
            TxGuard guard(tx_lock_);
            for (uint32_t i = 0; i < TX_DESC_COUNT - 1; ++i) {
                if (!tx_enqueue_locked(frame, fill(seq++))) return false;
            }
            if (tx_enqueue_locked(frame, fill(seq)) || tx_stats_.pending != TX_DESC_COUNT - 1)
                return false;
            tx_publish_locked();
        }
        if (!drain()) return false;
    }
    if (!tx_send(frame, fill(seq++)) || !drain()) return false;
    const auto stats = tx_stats();
    return stats.queued == seq && stats.reclaimed == seq && stats.pending == 0 &&
           stats.full == bursts && stats.invalid == 3 && stats.errors == 0;
}
#endif

void E1000Driver::rx_poll() {
    if (!rx_descs_ || !rx_buffers_) return;
    
    // Check each descriptor from current position
    uint32_t head = rx_head_;
    
    while (true) {
        RxDesc* desc = &rx_descs_[head];
        
        // Check if descriptor has data (DD bit)
        if (!(desc->status & 1)) {
            break;
        }
        
        // Process only complete, error-free packets
        const bool complete = (desc->status & (1u << 1)) != 0; // EOP
        if (complete && desc->length > 0 && desc->errors == 0) {
            e1000_submit_rx_frame(rx_buffers_[head], desc->length);
        }
        
        // Reset descriptor for reuse
        desc->status = 0;
        desc->errors = 0;
        desc->length = 0;
        
        // Move to next descriptor
        head = (head + 1) % RX_DESC_COUNT;
        
        // Update tail to tell hardware this descriptor is available
        rx_tail_ = (head == 0) ? (RX_DESC_COUNT - 1) : (head - 1);
        mmio_write32(REG_RDT, rx_tail_);
    }
    
    rx_head_ = head;
}

void E1000Driver::snapshot_rx_registers() {
    const uint32_t rctl = mmio_read32(REG_RCTL);
    const uint32_t ims = mmio_read32(REG_IMS);
    const uint32_t icr = mmio_read32(REG_ICR); // read-to-clear
    const uint32_t rdh = mmio_read32(REG_RDH);
    const uint32_t rdt = mmio_read32(REG_RDT);

    char buf[32];
    Logger::Log("e1000: RX register snapshot");
    kos::sys::snprintf(buf, sizeof(buf), "0x%08X", rctl);
    Logger::LogKV("e1000.rx.rctl", buf);
    kos::sys::snprintf(buf, sizeof(buf), "0x%08X", ims);
    Logger::LogKV("e1000.rx.ims", buf);
    kos::sys::snprintf(buf, sizeof(buf), "0x%08X", icr);
    Logger::LogKV("e1000.rx.icr", buf);
    kos::sys::snprintf(buf, sizeof(buf), "0x%08X", rdh);
    Logger::LogKV("e1000.rx.rdh", buf);
    kos::sys::snprintf(buf, sizeof(buf), "0x%08X", rdt);
    Logger::LogKV("e1000.rx.rdt", buf);
}

// Preserve RX polling behavior for now. TX uses its separate SMP/IRQ lock.
namespace {
struct RingGuard {
    uint32_t flags;
    RingGuard() { asm volatile("pushf; pop %0; cli" : "=r"(flags) :: "memory"); }
    ~RingGuard() { if (flags & 0x200) asm volatile("sti" ::: "memory"); }
};
}

static bool e1000_tx_impl(const kos::common::uint8_t* frame, kos::common::uint32_t len) {
    if (!g_e1000_instance) return false;
    return g_e1000_instance->tx_send(frame, len);
}

// Provide a simple RX submission hook the low-level ISR/poll can call
extern "C" void e1000_submit_rx_frame(const kos::common::uint8_t* frame, kos::common::uint32_t len) {
    // Forward to NIC-neutral RX path
    kos_nic_driver_rx(frame, len);
}

// Global function to poll RX from external callers (e.g., timer or main loop)
extern "C" void e1000_rx_poll() {
    if (g_e1000_instance) {
        g_e1000_instance->tx_poll();
        RingGuard g;
        g_e1000_instance->rx_poll();
    }
}

extern "C" void e1000_rx_snapshot() {
    if (!g_e1000_instance) {
        Logger::Log("e1000: snapshot requested but driver is inactive");
        return;
    }
    g_e1000_instance->snapshot_rx_registers();
}

void E1000Driver::Activate() {
    Logger::Log("e1000: Activate() called");
    
    if (!probe_once()) {
        Logger::Log("e1000: no device found");
        return;
    }
    
    Logger::Log("e1000: device detected");
    log_device();

    if (!bar0_is_mmio_) {
        Logger::Log("e1000: BAR0 is I/O space, MMIO path not supported");
        return;
    }

    if (!enable_pci_bus_mastering()) {
        Logger::Log("e1000: failed to enable PCI bus mastering");
        return;
    }
    
    char buf[32];
    kos::sys::snprintf(buf, sizeof(buf), "0x%08X", io_base_);
    Logger::LogKV("e1000.io_base", buf);
    
    if (io_base_ != 0) {
        // Map MMIO region properly (with cache-disable flag)
        const uint32_t E1000_MMIO_SIZE = 128 * 1024; // 128KB MMIO region
        const uint32_t ID_MAP_END = 64 * 1024 * 1024; // 64MB identity-mapped
        
        if (io_base_ < ID_MAP_END) {
            // Already identity-mapped, use directly
            mmio_base_ = reinterpret_cast<volatile uint8_t*>(io_base_);
            Logger::LogKV("e1000.mmio_base", "identity_mapped");
        } else {
            // Map to virtual address (use address after framebuffer region)
            const uint32_t VIRT_E1000_BASE = 0x15000000u; // 336 MiB
            kos::memory::Paging::MapRange(
                (virt_addr_t)VIRT_E1000_BASE,
                (phys_addr_t)io_base_,
                E1000_MMIO_SIZE,
                kos::memory::Paging::Present | 
                kos::memory::Paging::RW | 
                kos::memory::Paging::CacheDisable
            );
            mmio_base_ = reinterpret_cast<volatile uint8_t*>(VIRT_E1000_BASE);
            Logger::LogKV("e1000.mmio_base", "mapped_virtual");
        }
        
        // Initialize hardware
        if (init_hardware()) {
            // Store instance pointer for TX callback
            g_e1000_instance = this;
            
            // Register TX function
            kos_nic_register_tx(e1000_tx_impl);
            uint8_t original[6];
            read_mac_address(original);
#ifdef KOS_E1000_TX_TEST
            Logger::Log(probe_tx_ring(original) ? "NET230 TX PROBE PASS" : "NET230 TX PROBE FAIL");
#endif
            kos_nic_register_mac(original, [](const uint8_t mac[6]) {
                return g_e1000_instance && g_e1000_instance->set_mac_address(mac);
            });
            Logger::Log("e1000: TX function registered successfully");
            Logger::Log("e1000: driver activated with TX/RX rings");
        } else {
            Logger::Log("e1000: hardware initialization failed");
            mmio_base_ = nullptr;
        }
    } else {
        Logger::Log("e1000: invalid BAR0 address");
    }
}

bool E1000Driver::probe_once() {
    PeripheralComponentIntercontroller pci;
    for (int bus = 0; bus < 256; ++bus) {
        for (int dev = 0; dev < 32; ++dev) {
            int functions = pci.DeviceHasFunctions(bus, dev) ? 8 : 1;
            for (int fn = 0; fn < functions; ++fn) {
                auto d = pci.GetDeviceDescriptor(bus, dev, fn);
                const bool is_supported =
                    (d.vendor_id == PCI_VENDOR_INTEL) &&
                    (d.device_id == PCI_DEVICE_82540EM ||
                     d.device_id == PCI_DEVICE_82545EM ||
                     d.device_id == PCI_DEVICE_82543GC);

                if (is_supported) {
                    vendor_ = d.vendor_id; device_ = d.device_id; irq_ = (uint8_t)d.interrupt;
                    bus_ = (uint16_t)bus;
                    dev_ = (uint16_t)dev;
                    fn_ = (uint16_t)fn;
                    uint32_t bar0 = pci.Read(bus, dev, fn, PCI_BAR0_OFFSET);
                    bar0_is_mmio_ = (bar0 & 0x1u) == 0;
                    io_base_ = (bar0 & PCI_BAR_ADDR_MASK); // handle I/O vs MMIO elsewhere later
                    found_ = true;
                    return true;
                }
            }
        }
    }
    return false;
}

void E1000Driver::log_device() {
    if (!found_) return;
    char vbuf[16];
    char dbuf[16];
    kos::sys::snprintf(vbuf, sizeof(vbuf), "0x%04X", vendor_);
    kos::sys::snprintf(dbuf, sizeof(dbuf), "0x%04X", device_);
    Logger::LogKV("e1000.vendor", vbuf);
    Logger::LogKV("e1000.device", dbuf);
}
