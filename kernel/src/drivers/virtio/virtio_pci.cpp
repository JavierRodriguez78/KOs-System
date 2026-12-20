// VirtIO 1.0 PCI transport and split virtqueues (#45). See
// include/drivers/virtio/virtio_pci.hpp and kernel/docs/virtio_gpu.md.

#include <drivers/virtio/virtio_pci.hpp>

namespace kos { namespace drivers { namespace virtio {

namespace {

// Stores to the rings must reach memory in program order before the device
// is told (x86 keeps stores in order; the compiler must too), and the
// notification must not pass them: a full fence there.
inline void CompilerBarrier() { __asm__ __volatile__("" ::: "memory"); }
inline void FullBarrier() { __sync_synchronize(); }

inline void Put16(volatile uint8_t* p, uint16_t v) { *(volatile uint16_t*)p = v; }
inline void Put32(volatile uint8_t* p, uint32_t v) { *(volatile uint32_t*)p = v; }
inline void Put64(volatile uint8_t* p, uint64_t v) {
    *(volatile uint32_t*)p = (uint32_t)v;
    *(volatile uint32_t*)(p + 4) = (uint32_t)(v >> 32);
}
inline uint16_t Get16(const volatile uint8_t* p) { return *(const volatile uint16_t*)p; }
inline uint32_t Get32(const volatile uint8_t* p) { return *(const volatile uint32_t*)p; }

constexpr uint16_t kAvailNoInterrupt = 1;    // VIRTQ_AVAIL_F_NO_INTERRUPT: we poll

uint32_t Align4(uint32_t v) { return (v + 3u) & ~3u; }
uint32_t AvailOffset(uint16_t n) { return 16u * n; }
uint32_t UsedOffset(uint16_t n) { return Align4(AvailOffset(n) + 6u + 2u * n); }

bool PowerOfTwo(uint32_t v) { return v && !(v & (v - 1u)); }

uint8_t CfgByte(ConfigSpace& cfg, uint32_t off) {
    return (uint8_t)(cfg.Read32(off & ~3u) >> (8u * (off & 3u)));
}
uint32_t CfgDword(ConfigSpace& cfg, uint32_t off) {     // off may be unaligned by the cap layout
    if (!(off & 3u)) return cfg.Read32(off);
    uint32_t v = 0;
    for (uint32_t i = 0; i < 4; ++i) v |= (uint32_t)CfgByte(cfg, off + i) << (8u * i);
    return v;
}

} // namespace

// ---------------------------------------------------------------- capabilities

CapResult ParseCaps(ConfigSpace& cfg, Caps* out) {
    Caps c = {};
    const uint32_t status = cfg.Read32(0x04) >> 16;
    if (!(status & 0x10u)) return CapResult::NoCapList;
    uint32_t ptr = CfgByte(cfg, 0x34) & 0xFCu;
    // A list of 4-byte-aligned capabilities in 0x40..0xFF holds at most 48
    for (uint32_t seen = 0; ptr; ++seen) {
        if (ptr < 0x40u || ptr > 0xFCu || seen >= 48) return CapResult::BadList;
        const uint8_t id = CfgByte(cfg, ptr);
        const uint8_t next = CfgByte(cfg, ptr + 1);
        if (id == kPciCapVendor) {
            const uint8_t len = CfgByte(cfg, ptr + 2);
            const uint8_t type = CfgByte(cfg, ptr + 3);
            Region* r = nullptr;
            switch ((CapType)type) {
                case CapType::Common: r = &c.common; break;
                case CapType::Notify: r = &c.notify; break;
                case CapType::Isr:    r = &c.isr; break;
                case CapType::Device: r = &c.device; break;
                default: break;                       // PCI cfg access, vendor types: not used
            }
            if (r && !r->present) {
                if (len < 16u || ptr + 16u > 0x100u) return CapResult::BadList;
                const uint8_t bar = CfgByte(cfg, ptr + 4);
                const uint32_t offset = CfgDword(cfg, ptr + 8);
                const uint32_t length = CfgDword(cfg, ptr + 12);
                if (bar > 5 || length == 0 || offset + length < offset) return CapResult::BadRegion;
                if ((CapType)type == CapType::Notify) {
                    if (len < 20u || ptr + 20u > 0x100u) return CapResult::BadList;
                    c.notify_multiplier = CfgDword(cfg, ptr + 16);
                    if (length < 2u) return CapResult::BadRegion;
                }
                if ((CapType)type == CapType::Common && length < common::SIZE) return CapResult::BadRegion;
                r->present = true;
                r->bar = bar;
                r->offset = offset;
                r->length = length;
            }
        }
        ptr = next & 0xFCu;
    }
    if (!c.common.present || !c.notify.present || !c.isr.present) return CapResult::Missing;
    *out = c;
    return CapResult::Ok;
}

const char* CapResultName(CapResult r) {
    switch (r) {
        case CapResult::Ok: return "ok";
        case CapResult::NoCapList: return "no PCI capability list";
        case CapResult::BadList: return "malformed PCI capability list";
        case CapResult::Missing: return "common, notify or ISR structure missing";
        case CapResult::BadRegion: return "a structure lies outside its BAR";
    }
    return "?";
}

// ---------------------------------------------------------------- device

uint8_t Device::Status() { return io_->Read8(Area::Common, common::DEVICE_STATUS); }

bool Device::Reset(uint32_t timeout_us) {
    io_->Write8(Area::Common, common::DEVICE_STATUS, 0);
    const uint32_t t0 = io_->NowUs();
    for (;;) {
        if (io_->Read8(Area::Common, common::DEVICE_STATUS) == 0) return true;
        if (io_->NowUs() - t0 >= timeout_us) return false;
        io_->Relax();
    }
}

void Device::Fail() {
    if (!io_) return;
    io_->Write8(Area::Common, common::DEVICE_STATUS, (uint8_t)(Status() | status::FAILED));
    Reset(Timeouts().reset_us);     // stop it using our memory, if it still listens
}

InitResult Device::Init(RegisterIo& io, uint32_t notify_multiplier, uint64_t wanted, uint64_t required,
                        const Timeouts& t) {
    io_ = &io;
    notify_multiplier_ = notify_multiplier;
    features_ = offered_ = 0;
    num_queues_ = 0;
    if (!Reset(t.reset_us)) return InitResult::ResetTimeout;
    io.Write8(Area::Common, common::DEVICE_STATUS, status::ACKNOWLEDGE);
    io.Write8(Area::Common, common::DEVICE_STATUS, status::ACKNOWLEDGE | status::DRIVER);

    io.Write32(Area::Common, common::DEVICE_FEATURE_SELECT, 0);
    uint64_t offered = io.Read32(Area::Common, common::DEVICE_FEATURE);
    io.Write32(Area::Common, common::DEVICE_FEATURE_SELECT, 1);
    offered |= (uint64_t)io.Read32(Area::Common, common::DEVICE_FEATURE) << 32;
    offered_ = offered;

    required |= kFeatureVersion1;
    if (!(offered & kFeatureVersion1)) { Fail(); return InitResult::NotModern; }
    if ((offered & required) != required) { Fail(); return InitResult::MissingFeature; }
    const uint64_t accept = offered & (wanted | required);
    io.Write32(Area::Common, common::DRIVER_FEATURE_SELECT, 0);
    io.Write32(Area::Common, common::DRIVER_FEATURE, (uint32_t)accept);
    io.Write32(Area::Common, common::DRIVER_FEATURE_SELECT, 1);
    io.Write32(Area::Common, common::DRIVER_FEATURE, (uint32_t)(accept >> 32));

    const uint8_t s = status::ACKNOWLEDGE | status::DRIVER | status::FEATURES_OK;
    io.Write8(Area::Common, common::DEVICE_STATUS, s);
    const uint8_t back = Status();
    if (back & status::DEVICE_NEEDS_RESET) { Fail(); return InitResult::Failed; }
    if (!(back & status::FEATURES_OK)) { Fail(); return InitResult::FeaturesRefused; }
    features_ = accept;
    io.Write16(Area::Common, common::MSIX_CONFIG, kNoVector);
    num_queues_ = io.Read16(Area::Common, common::NUM_QUEUES);
    return InitResult::Ok;
}

const char* InitResultName(InitResult r) {
    switch (r) {
        case InitResult::Ok: return "ok";
        case InitResult::ResetTimeout: return "reset did not complete";
        case InitResult::NotModern: return "not a VirtIO 1.0 device (no VERSION_1)";
        case InitResult::MissingFeature: return "a required feature is not offered";
        case InitResult::FeaturesRefused: return "the device refused the features (FEATURES_OK)";
        case InitResult::Failed: return "the device needs a reset";
    }
    return "?";
}

uint32_t QueueBytes(uint16_t n) { return UsedOffset(n) + 6u + 8u * n; }

QueueResult Device::SetupQueue(uint16_t index, const DmaBuffer& mem, uint16_t max_entries, Virtqueue* q) {
    if (index >= num_queues_) return QueueResult::NoSuchQueue;
    io_->Write16(Area::Common, common::QUEUE_SELECT, index);
    const uint16_t offered = io_->Read16(Area::Common, common::QUEUE_SIZE);
    if (offered == 0) return QueueResult::NoSuchQueue;
    if (io_->Read16(Area::Common, common::QUEUE_ENABLE)) return QueueResult::AlreadyEnabled;
    uint32_t n = offered;
    if (n > max_entries) n = max_entries;
    if (n > Virtqueue::kMaxEntries) n = Virtqueue::kMaxEntries;
    while (n && !PowerOfTwo(n)) n &= n - 1u;          // highest power of two below
    while (n >= 2 && QueueBytes((uint16_t)n) > mem.size) n /= 2;
    if (n < 2 || !mem.virt) return QueueResult::TooSmall;

    volatile uint8_t* base = (volatile uint8_t*)mem.virt;
    for (uint32_t i = 0; i < QueueBytes((uint16_t)n); ++i) base[i] = 0;
    q->dev_ = this;
    q->index_ = index;
    q->size_ = (uint16_t)n;
    q->mem_ = mem;
    q->desc_ = base;
    q->avail_ = base + AvailOffset((uint16_t)n);
    q->used_ = base + UsedOffset((uint16_t)n);
    for (uint32_t i = 0; i < n; ++i) {
        q->next_[i] = (uint16_t)(i + 1u);
        q->pending_[i] = 0;
        q->done_len_[i] = 0;
    }
    q->free_head_ = 0;
    q->free_count_ = (uint16_t)n;
    q->avail_idx_ = 0;
    q->last_used_ = 0;
    Put16(q->avail_, kAvailNoInterrupt);

    io_->Write16(Area::Common, common::QUEUE_SIZE, (uint16_t)n);
    io_->Write16(Area::Common, common::QUEUE_MSIX_VECTOR, kNoVector);
    const uint64_t d = mem.phys, a = mem.phys + AvailOffset((uint16_t)n), u = mem.phys + UsedOffset((uint16_t)n);
    io_->Write32(Area::Common, common::QUEUE_DESC, (uint32_t)d);
    io_->Write32(Area::Common, common::QUEUE_DESC + 4, (uint32_t)(d >> 32));
    io_->Write32(Area::Common, common::QUEUE_DRIVER, (uint32_t)a);
    io_->Write32(Area::Common, common::QUEUE_DRIVER + 4, (uint32_t)(a >> 32));
    io_->Write32(Area::Common, common::QUEUE_DEVICE, (uint32_t)u);
    io_->Write32(Area::Common, common::QUEUE_DEVICE + 4, (uint32_t)(u >> 32));
    q->notify_off_ = io_->Read16(Area::Common, common::QUEUE_NOTIFY_OFF);
    FullBarrier();
    io_->Write16(Area::Common, common::QUEUE_ENABLE, 1);
    return QueueResult::Ok;
}

void Device::DriverOk() {
    io_->Write8(Area::Common, common::DEVICE_STATUS,
                status::ACKNOWLEDGE | status::DRIVER | status::FEATURES_OK | status::DRIVER_OK);
}

void Device::Notify(const Virtqueue& q) {
    io_->Write16(Area::Notify, (uint32_t)q.notify_off_ * notify_multiplier_, q.index_);
}

bool Device::ReadDeviceConfig(uint32_t offset, void* out, uint32_t bytes) {
    uint8_t* dst = (uint8_t*)out;
    for (int tries = 0; tries < 4; ++tries) {
        const uint8_t g0 = io_->Read8(Area::Common, common::CONFIG_GENERATION);
        for (uint32_t i = 0; i < bytes; ++i) dst[i] = io_->Read8(Area::Device, offset + i);
        if (io_->Read8(Area::Common, common::CONFIG_GENERATION) == g0) return true;
    }
    return false;
}

// ---------------------------------------------------------------- virtqueue

const char* QueueResultName(QueueResult r) {
    switch (r) {
        case QueueResult::Ok: return "ok";
        case QueueResult::NoSuchQueue: return "no such queue";
        case QueueResult::AlreadyEnabled: return "queue already enabled";
        case QueueResult::TooSmall: return "queue memory too small";
        case QueueResult::Full: return "queue full";
        case QueueResult::BadChain: return "bad buffer chain";
        case QueueResult::Timeout: return "the device did not answer in time";
        case QueueResult::BadUsed: return "the device returned a buffer it was not given";
        case QueueResult::DeviceFailed: return "the device needs a reset";
        case QueueResult::Pending: return "not returned yet";
    }
    return "?";
}

void Virtqueue::FreeChain(uint16_t head) {
    uint16_t i = head, n = 1;
    while ((Get16(desc_ + 16u * i + 12) & desc_flags::NEXT) && n < size_) {   // bounded walk
        i = next_[i];
        ++n;
    }
    next_[i] = free_head_;
    free_head_ = head;
    free_count_ = (uint16_t)(free_count_ + n);
}

QueueResult Virtqueue::Submit(const Segment* segs, uint32_t count, uint16_t* head) {
    if (!size_) return QueueResult::NoSuchQueue;
    if (!segs || count == 0) return QueueResult::BadChain;
    uint32_t writable = 0;
    bool seen_writable = false;
    for (uint32_t k = 0; k < count; ++k) {
        if (segs[k].length == 0) return QueueResult::BadChain;
        if (seen_writable && !segs[k].device_writes) return QueueResult::BadChain;   // readable ones first
        if (segs[k].device_writes) {
            seen_writable = true;
            writable += segs[k].length;
        }
    }
    if (count > free_count_) return QueueResult::Full;

    const uint16_t first = free_head_;
    uint16_t i = first;
    for (uint32_t k = 0; k < count; ++k) {
        volatile uint8_t* d = desc_ + 16u * i;
        const uint16_t nxt = next_[i];
        uint16_t flags = segs[k].device_writes ? desc_flags::WRITE : 0;
        if (k + 1 < count) flags |= desc_flags::NEXT;
        Put64(d, segs[k].phys);
        Put32(d + 8, segs[k].length);
        Put16(d + 12, flags);
        Put16(d + 14, k + 1 < count ? nxt : 0);
        if (k + 1 < count) i = nxt;
        else free_head_ = nxt;
    }
    free_count_ = (uint16_t)(free_count_ - count);
    pending_[first] = 1;
    done_len_[first] = writable;            // what the device may write, checked on return

    Put16(avail_ + 4u + 2u * (avail_idx_ % size_), first);
    CompilerBarrier();
    avail_idx_ = (uint16_t)(avail_idx_ + 1u);
    Put16(avail_ + 2, avail_idx_);
    FullBarrier();
    dev_->Notify(*this);
    *head = first;
    return QueueResult::Ok;
}

QueueResult Virtqueue::Poll(uint16_t head, uint32_t* written, bool ask_status) {
    if (!size_) return QueueResult::NoSuchQueue;
    if (head >= size_ || !pending_[head]) return QueueResult::BadChain;
    // Collect what the device has returned so far
    for (;;) {
        const uint16_t used_idx = Get16(used_ + 2);
        if (used_idx == last_used_) break;
        CompilerBarrier();                   // read the element after the index
        const volatile uint8_t* e = used_ + 4u + 8u * (last_used_ % size_);
        const uint32_t id = Get32(e), len = Get32(e + 4);
        if (id >= size_ || pending_[id] != 1 || len > done_len_[id]) return QueueResult::BadUsed;
        pending_[id] = 2;
        done_len_[id] = len;
        last_used_ = (uint16_t)(last_used_ + 1u);
    }
    if (pending_[head] == 2) {
        if (written) *written = done_len_[head];
        pending_[head] = 0;
        FreeChain(head);
        return QueueResult::Ok;
    }
    return ask_status && (dev_->Status() & status::DEVICE_NEEDS_RESET) ? QueueResult::DeviceFailed : QueueResult::Pending;
}

QueueResult Virtqueue::Wait(uint16_t head, uint32_t timeout_us, uint32_t* written) {
    if (!size_) return QueueResult::NoSuchQueue;
    RegisterIo* io = dev_->io_;
    const uint32_t t0 = io->NowUs();
    for (;;) {
        const QueueResult r = Poll(head, written);
        if (r != QueueResult::Pending) return r;
        if (io->NowUs() - t0 >= timeout_us) return QueueResult::Timeout;
        io->Relax();
    }
}

QueueResult Virtqueue::Call(const Segment* segs, uint32_t count, uint32_t timeout_us, uint32_t* written) {
    uint16_t head;
    const QueueResult r = Submit(segs, count, &head);
    if (r != QueueResult::Ok) return r;
    return Wait(head, timeout_us, written);
}

}}} // namespace kos::drivers::virtio
