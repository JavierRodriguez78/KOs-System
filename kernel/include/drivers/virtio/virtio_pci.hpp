#ifndef KOS_DRIVERS_VIRTIO_VIRTIO_PCI_HPP
#define KOS_DRIVERS_VIRTIO_VIRTIO_PCI_HPP

// VirtIO 1.0 over PCI ("modern" transport) and split virtqueues (#45).
//
// This part knows only registers, memory and time, like the HDA driver's
// core: the kernel glue (virtio_gpu.cpp) gives it the PCI configuration
// space, the mapped BAR regions, DMA memory and a microsecond clock; the host
// tests (kernel/tests/virtio) give it a simulated device. Every wait is
// bounded: a device that does not answer makes the call fail after its
// timeout, never hang. No interrupts: completions are polled.
//
// Specification: Virtual I/O Device (VIRTIO) Version 1.0+, sections 2
// (basic facilities), 3.1 (initialization) and 4.1 (PCI). See
// kernel/docs/virtio_gpu.md.

#include <common/types.hpp>

namespace kos { namespace drivers { namespace virtio {

using kos::common::uint8_t;
using kos::common::uint16_t;
using kos::common::uint32_t;
using kos::common::uint64_t;

constexpr uint16_t kPciVendorVirtio = 0x1AF4;
// Modern device IDs are 0x1040 + the virtio device type
constexpr uint16_t kPciDeviceModernBase = 0x1040;

// ---- PCI capabilities (4.1.4) ------------------------------------------

constexpr uint8_t kPciCapVendor = 0x09;          // capability ID of virtio structures
enum class CapType : uint8_t {
    Common = 1, Notify = 2, Isr = 3, Device = 4, PciCfg = 5,
};

// Where one structure lives: a BAR and a range inside it
struct Region {
    bool     present;
    uint8_t  bar;            // 0..5
    uint32_t offset;
    uint32_t length;
};

struct Caps {
    Region   common, notify, isr, device;
    uint32_t notify_multiplier;   // queue_notify_off * this = offset in the notify region
};

// Reads PCI configuration space (32-bit aligned) of the device
class ConfigSpace {
public:
    virtual uint32_t Read32(uint32_t offset) = 0;
protected:
    ~ConfigSpace() {}
};

enum class CapResult {
    Ok,
    NoCapList,          // the status register says there is no capability list
    BadList,            // a pointer outside 0x40..0xFC, unaligned, or a loop
    Missing,            // common, notify or ISR configuration is absent
    BadRegion,          // a structure in a BAR that does not exist or is too short
};

// Walk the capability list. A structure type that appears twice keeps the
// first (the spec's preferred order). The device region is optional.
CapResult ParseCaps(ConfigSpace& cfg, Caps* out);
const char* CapResultName(CapResult r);

// ---- Registers ---------------------------------------------------------

enum class Area : uint8_t { Common, Notify, Isr, Device };

// Access to the mapped structures, and to time
class RegisterIo {
public:
    virtual uint8_t  Read8(Area a, uint32_t offset) = 0;
    virtual uint16_t Read16(Area a, uint32_t offset) = 0;
    virtual uint32_t Read32(Area a, uint32_t offset) = 0;
    virtual void     Write8(Area a, uint32_t offset, uint8_t value) = 0;
    virtual void     Write16(Area a, uint32_t offset, uint16_t value) = 0;
    virtual void     Write32(Area a, uint32_t offset, uint32_t value) = 0;
    // Monotonic microseconds (wraps after 71 minutes: only differences count)
    virtual uint32_t NowUs() = 0;
    // Called while polling: lets the CPU rest (pause), or the host test's
    // simulated device run
    virtual void     Relax() = 0;
protected:
    ~RegisterIo() {}
};

// virtio_pci_common_cfg (4.1.4.3)
namespace common {
constexpr uint32_t DEVICE_FEATURE_SELECT = 0x00;  // 32
constexpr uint32_t DEVICE_FEATURE        = 0x04;  // 32, read-only
constexpr uint32_t DRIVER_FEATURE_SELECT = 0x08;  // 32
constexpr uint32_t DRIVER_FEATURE        = 0x0C;  // 32
constexpr uint32_t MSIX_CONFIG           = 0x10;  // 16
constexpr uint32_t NUM_QUEUES            = 0x12;  // 16, read-only
constexpr uint32_t DEVICE_STATUS         = 0x14;  // 8
constexpr uint32_t CONFIG_GENERATION     = 0x15;  // 8, read-only
constexpr uint32_t QUEUE_SELECT          = 0x16;  // 16
constexpr uint32_t QUEUE_SIZE            = 0x18;  // 16
constexpr uint32_t QUEUE_MSIX_VECTOR     = 0x1A;  // 16
constexpr uint32_t QUEUE_ENABLE          = 0x1C;  // 16
constexpr uint32_t QUEUE_NOTIFY_OFF      = 0x1E;  // 16, read-only
constexpr uint32_t QUEUE_DESC            = 0x20;  // 64 (two 32-bit halves)
constexpr uint32_t QUEUE_DRIVER          = 0x28;  // 64: the available ring
constexpr uint32_t QUEUE_DEVICE          = 0x30;  // 64: the used ring
constexpr uint32_t SIZE                  = 0x38;  // bytes a common structure needs
}

// device_status bits (2.1)
namespace status {
constexpr uint8_t ACKNOWLEDGE        = 1;
constexpr uint8_t DRIVER             = 2;
constexpr uint8_t DRIVER_OK          = 4;
constexpr uint8_t FEATURES_OK        = 8;
constexpr uint8_t DEVICE_NEEDS_RESET = 64;
constexpr uint8_t FAILED             = 128;
}

constexpr uint64_t kFeatureVersion1 = 1ull << 32;   // VIRTIO_F_VERSION_1: modern device
constexpr uint16_t kNoVector = 0xFFFF;              // no MSI-X vector

// ---- Split virtqueue (2.4) ---------------------------------------------

// Physically contiguous memory the device reads and writes (DMA)
struct DmaBuffer {
    void*    virt;
    uint64_t phys;
    uint32_t size;
};

namespace desc_flags {
constexpr uint16_t NEXT  = 1;
constexpr uint16_t WRITE = 2;   // the device writes this buffer
}

// One buffer of a chain
struct Segment {
    uint64_t phys;
    uint32_t length;
    bool     device_writes;
};

enum class QueueResult {
    Ok,
    NoSuchQueue,        // queue size reads 0
    AlreadyEnabled,
    TooSmall,           // the memory cannot hold even 2 entries
    Full,               // no free descriptors for the chain
    BadChain,           // empty chain or a zero length segment
    Timeout,            // the device did not return the chain in time
    BadUsed,            // the device returned an id it was not given, or len too large
    DeviceFailed,       // the device asked for a reset
    Pending,            // Poll: not returned yet
};
const char* QueueResultName(QueueResult r);

// Bytes a split queue of `entries` needs in one DMA buffer (descriptors, then
// the available ring, then the used ring at a 4-byte boundary)
uint32_t QueueBytes(uint16_t entries);

class Device;

class Virtqueue {
public:
    constexpr Virtqueue()
        : dev_(nullptr), index_(0), size_(0), notify_off_(0), mem_{nullptr, 0, 0},
          desc_(nullptr), avail_(nullptr), used_(nullptr), free_head_(0), free_count_(0),
          avail_idx_(0), last_used_(0), next_(), pending_(), done_len_() {}

    bool Ready() const { return size_ != 0; }
    uint16_t Size() const { return size_; }
    uint16_t Index() const { return index_; }
    uint16_t FreeDescriptors() const { return free_count_; }

    // Post a chain (readable segments first, then writable ones) and tell
    // the device. *head identifies it for Wait.
    QueueResult Submit(const Segment* segs, uint32_t count, uint16_t* head);
    // Wait until the device returns chain `head`; *written = bytes it wrote.
    // Chains returned meanwhile for other heads are kept for their own Wait.
    QueueResult Wait(uint16_t head, uint32_t timeout_us, uint32_t* written);
    // As Wait, without waiting: Pending if the chain is still with the device.
    // ask_status: look also whether it needs a reset. That reads a register,
    // and QEMU answers only when it is not busy; the rings are just memory
    QueueResult Poll(uint16_t head, uint32_t* written, bool ask_status = true);
    // Submit and Wait
    QueueResult Call(const Segment* segs, uint32_t count, uint32_t timeout_us, uint32_t* written);

    static constexpr uint16_t kMaxEntries = 128;

private:
    friend class Device;
    void FreeChain(uint16_t head);

    Device*  dev_;
    uint16_t index_;
    uint16_t size_;
    uint16_t notify_off_;
    DmaBuffer mem_;
    volatile uint8_t* desc_;
    volatile uint8_t* avail_;
    volatile uint8_t* used_;
    uint16_t free_head_;
    uint16_t free_count_;
    uint16_t avail_idx_;
    uint16_t last_used_;
    uint16_t next_[kMaxEntries];        // free list and chain links (our copy)
    uint8_t  pending_[kMaxEntries];     // 1: posted, 2: returned, not yet waited for
    uint32_t done_len_[kMaxEntries];
};

// ---- Device initialization (3.1.1) -------------------------------------

enum class InitResult {
    Ok,
    ResetTimeout,       // device_status did not read 0 after a reset
    NotModern,          // VIRTIO_F_VERSION_1 not offered
    MissingFeature,     // a feature the driver requires is not offered
    FeaturesRefused,    // FEATURES_OK did not stay set
    Failed,             // the device set DEVICE_NEEDS_RESET
};
const char* InitResultName(InitResult r);

struct Timeouts {
    uint32_t reset_us = 100000;      // device_status reads 0 after a reset
};

class Device {
public:
    constexpr Device() : io_(nullptr), notify_multiplier_(0), features_(0), offered_(0), num_queues_(0) {}

    // Reset, acknowledge, negotiate. `wanted` features are accepted when
    // offered; `required` ones (VERSION_1 always) must be offered.
    InitResult Init(RegisterIo& io, uint32_t notify_multiplier, uint64_t wanted, uint64_t required,
                    const Timeouts& t = Timeouts());
    // Set queue `index` up in `mem` with at most `max_entries` entries (a
    // power of two, no more than the device offers). Before DriverOk.
    QueueResult SetupQueue(uint16_t index, const DmaBuffer& mem, uint16_t max_entries, Virtqueue* q);
    // The driver is ready: the device may use the queues.
    void DriverOk();
    // Give up: FAILED, then a reset, so the device stops using our memory.
    void Fail();
    // Reset (bounded) and forget the queues: the device stops DMA.
    bool Reset(uint32_t timeout_us);

    uint64_t Features() const { return features_; }
    uint64_t Offered() const { return offered_; }
    uint16_t NumQueues() const { return num_queues_; }
    uint8_t  Status();
    RegisterIo* Io() { return io_; }

    // Read the device-specific structure consistently (config_generation
    // unchanged around the copy); false if it kept changing.
    bool ReadDeviceConfig(uint32_t offset, void* out, uint32_t bytes);

private:
    friend class Virtqueue;
    void Notify(const Virtqueue& q);
    RegisterIo* io_;
    uint32_t notify_multiplier_;
    uint64_t features_;
    uint64_t offered_;
    uint16_t num_queues_;
};

}}} // namespace kos::drivers::virtio

#endif
