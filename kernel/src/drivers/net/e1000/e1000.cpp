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
#include <process/timer.hpp>
#include <hwinfo/pci_store.hpp>

using namespace kos::console;
using namespace kos::arch::x86::hardware::pci;
using namespace kos::drivers::net::e1000; // bring constants into scope
using namespace kos::memory;
using namespace kos::lib;

// Forward declaration of the driver instance (set during Activate)
static E1000Driver* g_e1000_instance = nullptr;

namespace {
class TxGuard {
    kos::arch::x86::smp::SpinLock& lock_;
    uint32_t flags_;
public:
    explicit TxGuard(kos::arch::x86::smp::SpinLock& lock)
        : lock_(lock), flags_(kos::arch::x86::smp::SpinLockIrqSave(lock)) {}
    ~TxGuard() { kos::arch::x86::smp::SpinUnlockIrqRestore(lock_, flags_); }
};

struct RxPollGuard {
    bool& busy;
    uint32_t flags;
    bool owns;
    explicit RxPollGuard(bool& b) : busy(b) {
        asm volatile("pushf; pop %0; cli" : "=r"(flags) :: "memory");
        owns = !__atomic_test_and_set(&busy, __ATOMIC_ACQUIRE);
    }
    ~RxPollGuard() {
        if (owns) __atomic_clear(&busy, __ATOMIC_RELEASE);
        if (flags & 0x200) asm volatile("sti" ::: "memory");
    }
};

uint32_t ticks() { return kos::process::PIT::TickCount(); }
}

E1000Driver::E1000Driver() {}

bool E1000Driver::enable_pci_bus_mastering(bool enable) {
    PeripheralComponentIntercontroller pci;
    const uint32_t PCI_COMMAND_OFFSET = 0x04;
    const uint32_t PCI_COMMAND_IO = 0x1;
    const uint32_t PCI_COMMAND_MEMORY = 0x2;
    const uint32_t PCI_COMMAND_BUS_MASTER = 0x4;

    uint32_t cmd = pci.Read(bus_, dev_, fn_, PCI_COMMAND_OFFSET);
    cmd &= 0xffffu; // Do not write ones back to PCI Status (W1C).
    cmd |= PCI_COMMAND_IO | PCI_COMMAND_MEMORY;
    if (enable) cmd |= PCI_COMMAND_BUS_MASTER;
    else cmd &= ~PCI_COMMAND_BUS_MASTER;
    pci.Write(bus_, dev_, fn_, PCI_COMMAND_OFFSET, cmd);

    const uint32_t verify = pci.Read(bus_, dev_, fn_, PCI_COMMAND_OFFSET);
    return ((verify & PCI_COMMAND_BUS_MASTER) != 0) == enable;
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
    TxGuard guard(tx_lock_);
    if (!mmio_base_ || phase_ != Phase::Running) return false;
    constexpr uint32_t valid = 1u << 31;
    const uint32_t old_low = mmio_read32(REG_RAL0), old_high = mmio_read32(REG_RAH0);
    const uint32_t low = uint32_t(mac[0]) | (uint32_t(mac[1]) << 8) |
                         (uint32_t(mac[2]) << 16) | (uint32_t(mac[3]) << 24);
    const uint32_t high = (old_high & 0x7FFF0000u) | valid |
                          uint32_t(mac[4]) | (uint32_t(mac[5]) << 8);
    mmio_write32(REG_RAH0, old_high & ~valid);
    mmio_write32(REG_RAL0, low);
    mmio_write32(REG_RAH0, high);
    if (mmio_read32(REG_RAL0) == low && mmio_read32(REG_RAH0) == high) {
        String::memmove(active_mac_, mac, 6);
        return true;
    }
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
    
    start_engines();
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
    tx_dma_ = static_cast<uint32_t>(tx_desc_phys);
    program_tx_ring();
    Logger::Log("e1000: TX ring initialized");
    return true;
}

void E1000Driver::free_unstarted_rx_ring() {
    for (auto& buffer : rx_buffers_) {
        if (buffer) Heap::Free(buffer);
        buffer = nullptr;
    }
    if (rx_descs_) Heap::Free(rx_descs_);
    rx_descs_ = nullptr;
}

bool E1000Driver::init_rx_ring() {
    constexpr uint32_t page_size = 4096;
    constexpr uint32_t bytes = sizeof(RxDesc) * RX_DESC_COUNT;
    static_assert(sizeof(RxDesc) == 16 && bytes % 128 == 0 && bytes <= page_size);
    static_assert(RX_DESC_COUNT >= 2 && RX_BUFFER_SIZE == 2048);
    rx_descs_ = static_cast<RxDesc*>(Heap::Alloc(bytes, page_size));
    if (!rx_descs_) return false;
    const auto ring_phys = Paging::GetPhys((virt_addr_t)(uintptr_t)rx_descs_);
    if (!ring_phys) {
        free_unstarted_rx_ring();
        return false;
    }
    for (uint32_t i = 0; i < RX_DESC_COUNT; ++i) {
        // Each buffer fits within its own physical page.
        rx_buffers_[i] = static_cast<uint8_t*>(Heap::Alloc(RX_BUFFER_SIZE, page_size));
        const auto phys = rx_buffers_[i] ? Paging::GetPhys((virt_addr_t)(uintptr_t)rx_buffers_[i]) : 0;
        if (!phys) {
            free_unstarted_rx_ring();
            return false;
        }
        rx_descs_[i] = RxDesc{};
        rx_descs_[i].addr = static_cast<uint64_t>(phys);
    }

    rx_dma_ = static_cast<uint32_t>(ring_phys);
    program_rx_ring();

    Logger::Log("e1000: RX ring initialized");
    return true;
}

// Program existing allocations only at first setup or after reset completed
// with PCI bus mastering disabled. Counters survive a runtime reset.
void E1000Driver::program_tx_ring() {
    for (uint32_t i = 0; i < TX_DESC_COUNT; ++i) {
        const auto address = tx_descs_[i].addr;
        tx_descs_[i] = TxDesc{};
        tx_descs_[i].addr = address;
    }
    tx_head_ = tx_tail_ = tx_stats_.pending = 0;
    __atomic_thread_fence(__ATOMIC_RELEASE);
    mmio_write32(REG_TDBAL, tx_dma_);
    mmio_write32(REG_TDBAH, 0);
    mmio_write32(REG_TDLEN, sizeof(TxDesc) * TX_DESC_COUNT);
    mmio_write32(REG_TDH, 0);
    mmio_write32(REG_TDT, 0);
}
void E1000Driver::program_rx_ring() {
    for (uint32_t i = 0; i < RX_DESC_COUNT; ++i) {
        const auto address = rx_descs_[i].addr;
        rx_descs_[i] = RxDesc{};
        rx_descs_[i].addr = address;
    }
    rx_head_ = 0;
    rx_discard_chain_ = false;
    (void)mmio_read32(REG_MPC);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    mmio_write32(REG_RDBAL, rx_dma_);
    mmio_write32(REG_RDBAH, 0);
    mmio_write32(REG_RDLEN, sizeof(RxDesc) * RX_DESC_COUNT);
    mmio_write32(REG_RDH, 0);
    mmio_write32(REG_RDT, RX_DESC_COUNT - 1);
}
void E1000Driver::start_engines() {
    mmio_write32(REG_TIPG, 0x00702008);
    mmio_write32(REG_TCTL, TCTL_EN | TCTL_PSP | (15 << TCTL_CT_SHIFT) | (64 << TCTL_COLD_SHIFT));
    mmio_write32(REG_RCTL, RCTL_EN | RCTL_BAM | RCTL_SECRC);
    (void)mmio_read32(REG_STATUS);
}
void E1000Driver::write_mac_locked(const uint8_t mac[6]) {
    const uint32_t low = uint32_t(mac[0]) | (uint32_t(mac[1]) << 8) |
                         (uint32_t(mac[2]) << 16) | (uint32_t(mac[3]) << 24);
    const uint32_t high = (1u << 31) | uint32_t(mac[4]) | (uint32_t(mac[5]) << 8);
    mmio_write32(REG_RAL0, low);
    mmio_write32(REG_RAH0, high);
}

namespace {
constexpr uint8_t tx_done = 1u << 0;
constexpr uint8_t tx_errors = (1u << 1) | (1u << 2) | (1u << 3); // EC, LC and TU
constexpr uint8_t tx_command = (1u << 0) | (1u << 1) | (1u << 3); // EOP, IFCS and RS


}

void E1000Driver::tx_reclaim_locked() {
    if (!tx_descs_ || phase_ != Phase::Running) return;
    // The device completes in order. Never use TDH as proof of completion.
    while (tx_head_ != tx_tail_) {
        const auto status = __atomic_load_n(&tx_descs_[tx_head_].status, __ATOMIC_ACQUIRE);
        if (!(status & tx_done)) break;
        // On coherent x86, acquire pairs the observed device write-back
        // with subsequent CPU reuse of this descriptor and its buffer.
        if (status & tx_errors) ++tx_stats_.errors;
        ++tx_stats_.reclaimed;
        --tx_stats_.pending;
        last_progress_ = ticks();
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
    if (tx_stats_.pending++ == 0) last_progress_ = ticks();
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
    if (phase_ != Phase::Running || !health_.online) {
        ++health_.tx_unavailable;
        return false;
    }
    if (!tx_enqueue_locked(data, len)) return false;
#ifdef KOS_E1000_RECOVERY_TEST
    if (len >= 16 && data[12] == 0x88 && data[13] == 0xB7 &&
        data[14] == 0 && data[15] == 0x7f && !probe_stalled_) {
        probe_stalled_ = true;
        return true; // Controlled test: keep one descriptor pending without a doorbell.
    }
    if (probe_stalled_) return true;
#endif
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

namespace {
constexpr uint8_t rx_done = 1u << 0;
constexpr uint8_t rx_end = 1u << 1;
constexpr uint16_t rx_min_frame = 60; // Ethernet minimum without FCS
constexpr uint16_t rx_max_frame = 1518; // MTU 1500 plus Ethernet header and one VLAN tag
constexpr uint32_t rx_budget = 4;
static_assert(rx_budget < RX_DESC_COUNT - 1);

enum class RxAction { Deliver, BadLength, DescriptorError, StartDiscard, ContinueDiscard };

constexpr RxAction classify_rx(bool discarding, bool end, uint16_t len, uint8_t errors) {
    if (discarding) return RxAction::ContinueDiscard;
    if (!end) return RxAction::StartDiscard;
    if (errors) return RxAction::DescriptorError;
    if (len < rx_min_frame || len > rx_max_frame) return RxAction::BadLength;
    return RxAction::Deliver;
}
static_assert(rx_max_frame <= RX_BUFFER_SIZE);
static_assert(classify_rx(false, true, 60, 0) == RxAction::Deliver);
static_assert(classify_rx(false, true, 1514, 0) == RxAction::Deliver);
static_assert(classify_rx(false, true, 59, 0) == RxAction::BadLength);
static_assert(classify_rx(false, true, 1519, 0) == RxAction::BadLength);
static_assert(classify_rx(false, true, 60, 1) == RxAction::DescriptorError);
static_assert(classify_rx(false, false, 60, 0) == RxAction::StartDiscard);
static_assert(classify_rx(true, true, 60, 0) == RxAction::ContinueDiscard);

// Only the RX poll owner writes. Readers never modify these counters.
void rx_count(uint32_t& counter, uint32_t n = 1) {
    __atomic_store_n(&counter, __atomic_load_n(&counter, __ATOMIC_RELAXED) + n, __ATOMIC_RELAXED);
}


}

E1000Driver::RxStats E1000Driver::rx_stats() const {
    return {
        __atomic_load_n(&rx_stats_.delivered, __ATOMIC_RELAXED),
        __atomic_load_n(&rx_stats_.bad_length, __ATOMIC_RELAXED),
        __atomic_load_n(&rx_stats_.descriptor_error, __ATOMIC_RELAXED),
        __atomic_load_n(&rx_stats_.fragmented, __ATOMIC_RELAXED),
        __atomic_load_n(&rx_stats_.processed, __ATOMIC_RELAXED),
        __atomic_load_n(&rx_stats_.ring_pressure, __ATOMIC_RELAXED),
        __atomic_load_n(&rx_stats_.missed, __ATOMIC_RELAXED)
    };
}

#ifdef KOS_E1000_RX_TEST
bool E1000Driver::probe_rx_frame(const uint8_t* frame, uint16_t len) {
    if (frame[12] != 0x88 || frame[13] != 0xB6) return false;
    constexpr uint32_t count = 103;
    const uint32_t seq = (uint32_t(frame[14]) << 8) | frame[15];
    bool exact = seq == rx_probe_frames_ && seq < count &&
                 len == (seq % 2 ? 1514 : 60);
    for (uint32_t i = 16; exact && i < len; ++i)
        exact = frame[i] == static_cast<uint8_t>(seq + 31 * i);
    uint8_t reply[1514];
    if (exact) {
        String::memmove(reply, frame + 6, 6);
        String::memmove(reply + 6, frame, 6);
        String::memmove(reply + 12, frame + 12, len - 12);
        exact = tx_send(reply, len);
    }
    if (!exact) {
        Logger::Log("NET231 RX PROBE FAIL");
    } else if (++rx_probe_frames_ == count) {
        const auto stats = rx_stats();
        Logger::Log(stats.ring_pressure && !stats.bad_length && !stats.descriptor_error &&
                    !stats.fragmented && !stats.missed ? "NET231 RX PROBE PASS" : "NET231 RX PROBE FAIL");
    }
    return true;
}
#endif

void E1000Driver::rx_poll() {
    // The timer/network path and the desktop may poll on different CPUs.
    // Elect a single non-blocking owner, including during synchronous RX upcalls.
    // Preserve the network stack's local-IRQ convention. TX takes its own lock
    // and never acquires the RX token, so replying from RX cannot invert locks.
    RxPollGuard guard(rx_polling_);
    if (!guard.owns || !rx_descs_ || !__atomic_load_n(&io_running_, __ATOMIC_ACQUIRE)) return;

    const bool ready = __atomic_load_n(&rx_descs_[rx_head_].status, __ATOMIC_ACQUIRE) & rx_done;
    const bool pressure = ready && mmio_read32(REG_RDH) == mmio_read32(REG_RDT);
#ifdef KOS_E1000_RX_TEST
    // On the private QEMU link only, wait for the first burst to occupy all
    // usable slots, without blocking the GUI or spinning in the poll path.
    if (!rx_probe_pressure_) {
        if (!pressure) return;
        rx_probe_pressure_ = true;
    }
#endif
    if (pressure) rx_count(rx_stats_.ring_pressure);
    if (!ready) return;
    rx_count(rx_stats_.missed, mmio_read32(REG_MPC));

    uint32_t refilled = 0, tail = 0;
    for (; refilled < rx_budget; ++refilled) {
        auto& desc = rx_descs_[rx_head_];
        const uint8_t status = __atomic_load_n(&desc.status, __ATOMIC_ACQUIRE);
        if (!(status & rx_done)) break;
        // DD is device write-back. The synchronous callback borrows the
        // buffer only until it returns, before we transfer ownership via RDT.
        const bool end = (status & rx_end) != 0;
        const uint16_t len = desc.length;
        rx_count(rx_stats_.processed);
        switch (classify_rx(rx_discard_chain_, end, len, desc.errors)) {
        case RxAction::Deliver:
            rx_count(rx_stats_.delivered);
#ifdef KOS_E1000_RX_TEST
            if (probe_rx_frame(rx_buffers_[rx_head_], len)) break;
#endif
#ifdef KOS_E1000_RECOVERY_TEST
            if (rx_buffers_[rx_head_][12] == 0x88 && rx_buffers_[rx_head_][13] == 0xB7) {
                uint8_t reply[1518];
                const auto* input = rx_buffers_[rx_head_];
                String::memmove(reply, input + 6, 6);
                String::memmove(reply + 6, input, 6);
                String::memmove(reply + 12, input + 12, len - 12);
                (void)tx_send(reply, len);
                break;
            }
#endif
            kos_nic_driver_rx(rx_buffers_[rx_head_], len);
            break;
        case RxAction::BadLength: rx_count(rx_stats_.bad_length); break;
        case RxAction::DescriptorError: rx_count(rx_stats_.descriptor_error); break;
        case RxAction::StartDiscard: rx_count(rx_stats_.fragmented); break;
        case RxAction::ContinueDiscard: break;
        }
        // Never deliver the final fragment in isolation, even across a wrap
        // or a subsequent poll. Rearm every consumed descriptor on all paths.
        rx_discard_chain_ = !end;
        desc.length = 0;
        desc.checksum = 0;
        desc.errors = 0;
        desc.special = 0;
        desc.status = 0;
        tail = rx_head_;
        rx_head_ = (rx_head_ + 1) % RX_DESC_COUNT;
    }
    if (refilled) {
        __atomic_thread_fence(__ATOMIC_RELEASE);
        mmio_write32(REG_RDT, tail);
    }
}

E1000Driver::Health E1000Driver::health() {
    TxGuard guard(tx_lock_);
    return health_;
}

void E1000Driver::software_counters(Health& h, TxStats& tx, RxStats& rx) {
    TxGuard guard(tx_lock_);
    h = health_;
    tx = tx_stats_;
    rx = rx_stats(); // atomic software fields, no access to device or rings
}

void E1000Driver::set_online_locked(bool online) {
    if (health_.online == online) return;
    health_.online = online;
    ++health_.generation;
    if (online) ++health_.link_up; else ++health_.link_down;
}

bool E1000Driver::recover_locked() {
    const auto ctrl = mmio_read32(REG_CTRL);
    if (ctrl == 0xffffffffu || (ctrl & CTRL_RST) ||
        (mmio_read32(REG_TCTL) & TCTL_EN) || (mmio_read32(REG_RCTL) & RCTL_EN) ||
        !enable_pci_bus_mastering(false))
        return false;
    health_.tx_canceled += tx_stats_.pending;
    mmio_write32(REG_IMC, 0xffffffffu);
    mmio_write32(REG_CTRL, (ctrl | CTRL_SLU) & ~(1u << 11));
    write_mac_locked(active_mac_);
    program_tx_ring();
    program_rx_ring();
    if (!enable_pci_bus_mastering()) return false;
    start_engines();
    return true;
}

void E1000Driver::service() {
    enum class Event { None, Down, Up, Stall, Reset, Failed } event = Event::None;
    {
        // Use the same non-waiting RX token before TX lock, just as an RX
        // callback may take TX. Never wait for hardware while either is held.
        RxPollGuard rx(rx_polling_);
        if (!rx.owns) return;
        TxGuard tx(tx_lock_);
        const auto now = ticks();
        const auto hz = kos::process::PIT::GetFrequency();
        const uint32_t settle = hz / 50 + 1; // >= 20 ms between phases
        switch (phase_) {
        case Phase::Running: {
            const auto status = mmio_read32(REG_STATUS);
            const bool up = status != 0xffffffffu && (status & STATUS_LU);
            if (up != health_.online) {
                set_online_locked(up);
                event = up ? Event::Up : Event::Down;
            }
            tx_reclaim_locked();
            if (!tx_stats_.pending) break;
            if (now - last_progress_ < hz / 2 + 1) break; // 500 ms without DD
            ++health_.watchdog;
            set_online_locked(false);
            __atomic_store_n(&io_running_, false, __ATOMIC_RELEASE);
            mmio_write32(REG_IMC, 0xffffffffu);
            mmio_write32(REG_RCTL, mmio_read32(REG_RCTL) & ~RCTL_EN);
            mmio_write32(REG_TCTL, mmio_read32(REG_TCTL) & ~TCTL_EN);
            (void)mmio_read32(REG_STATUS); // drain posted MMIO writes
            phase_ = Phase::Quiescing;
            phase_tick_ = now;
            event = Event::Stall;
            break;
        }
        case Phase::Quiescing:
            if (now - phase_tick_ < settle) break;
            if (!enable_pci_bus_mastering(false)) {
                phase_ = Phase::Failed;
                ++health_.reset_failures;
                event = Event::Failed;
                break;
            }
            mmio_write32(REG_CTRL, mmio_read32(REG_CTRL) | CTRL_RST);
            (void)mmio_read32(REG_STATUS);
            phase_ = Phase::Resetting;
            phase_tick_ = now;
            break;
        case Phase::Resetting:
            if (now - phase_tick_ < settle) break;
            if (mmio_read32(REG_CTRL) & CTRL_RST && now - phase_tick_ < hz / 5 + 1) break;
            if (!recover_locked()) {
                (void)enable_pci_bus_mastering(false);
                phase_ = Phase::Failed; // Keep all DMA allocations pinned; never reuse on failure.
                ++health_.reset_failures;
                event = Event::Failed;
                break;
            }
            phase_ = Phase::Running;
#ifdef KOS_E1000_RECOVERY_TEST
            probe_stalled_ = false;
#endif
            ++health_.resets;
            ++health_.generation;
            __atomic_store_n(&io_running_, true, __ATOMIC_RELEASE);
            event = Event::Reset;
            break;
        case Phase::Failed: break;
        }
    }
    switch (event) {
    case Event::Down:
        Logger::Log("e1000: link down");
        kos::hwinfo::SetPciLink(uint8_t(bus_), uint8_t(dev_), uint8_t(fn_), false);
        break;
    case Event::Up:
        Logger::Log("e1000: link up");
        kos::hwinfo::SetPciLink(uint8_t(bus_), uint8_t(dev_), uint8_t(fn_), true);
        break;
    case Event::Stall: Logger::Log("e1000: TX watchdog quiescing DMA"); break;
    case Event::Reset: {
        const auto h = health();
        char report[90];
        kos::sys::snprintf(report, sizeof(report), "resets=%u canceled=%u",
                           h.resets, h.tx_canceled);
        Logger::LogKV("e1000: DMA recovery complete", report);
        break;
    }
    case Event::Failed:
        Logger::Log("e1000: DMA recovery failed, adapter disabled");
        kos::hwinfo::BindPciDriver(uint8_t(bus_), uint8_t(dev_), uint8_t(fn_), "e1000",
                                   kos::hwinfo::pci::DriverState::Failed);
        break;
    default: break;
    }
}

namespace kos::drivers::net::e1000 {
bool ReadHealth(E1000Driver::Health& out) {
    if (!g_e1000_instance) return false;
    out = g_e1000_instance->health();
    return true;
}
bool ReadCounters(E1000Driver::Health& h, E1000Driver::TxStats& tx, E1000Driver::RxStats& rx) {
    // The active instance is published at boot and remains pinned. Do not
    // invoke tx_stats(), which reclaims DMA descriptors as a side effect.
    if (!g_e1000_instance) return false;
    g_e1000_instance->software_counters(h, tx, rx);
    return true;
}
void Service() {
    if (g_e1000_instance) g_e1000_instance->service();
}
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

static bool e1000_tx_impl(const kos::common::uint8_t* frame, kos::common::uint32_t len) {
    if (!g_e1000_instance) return false;
    return g_e1000_instance->tx_send(frame, len);
}

// Global function to poll RX from external callers (e.g., timer or main loop)
extern "C" void e1000_rx_poll() {
    if (g_e1000_instance) {
        g_e1000_instance->tx_poll();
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
            uint8_t original[6];
            read_mac_address(original);
            String::memmove(active_mac_, original, 6);
            const auto initial_status = mmio_read32(REG_STATUS);
            health_.online = initial_status != 0xffffffffu && (initial_status & STATUS_LU);
            __atomic_store_n(&io_running_, true, __ATOMIC_RELEASE);
            g_e1000_instance = this;
            kos_nic_register_tx(e1000_tx_impl);
#ifdef KOS_E1000_TX_TEST
            Logger::Log(probe_tx_ring(original) ? "NET230 TX PROBE PASS" : "NET230 TX PROBE FAIL");
#endif
            kos_nic_register_mac(original, [](const uint8_t mac[6]) {
                return g_e1000_instance && g_e1000_instance->set_mac_address(mac);
            });
            Logger::Log("e1000: TX function registered successfully");
            Logger::Log("e1000: driver activated with TX/RX rings");
            kos::hwinfo::BindPciDriver(uint8_t(bus_), uint8_t(dev_), uint8_t(fn_), "e1000",
                                       kos::hwinfo::pci::DriverState::Active);
            kos::hwinfo::SetPciLink(uint8_t(bus_), uint8_t(dev_), uint8_t(fn_), health_.online);
        } else {
            Logger::Log("e1000: hardware initialization failed");
            kos::hwinfo::BindPciDriver(uint8_t(bus_), uint8_t(dev_), uint8_t(fn_), "e1000",
                                       kos::hwinfo::pci::DriverState::Failed);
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
