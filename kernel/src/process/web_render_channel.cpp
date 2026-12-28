// KOs Browser's channel to its isolated renderer (#171, phase 2).
// See process/web_render_channel.hpp and kernel/docs/browser-renderer-ipc.md.
#include <process/affinity.hpp>
#include <process/web_render_channel.hpp>
#include <process/scheduler.hpp>
#include <process/cpu0.hpp>
#include <arch/x86/hardware/cpu/smp.hpp>
#include <lib/user_elf.hpp>
#include <lib/stdio.hpp>
#include <lib/serial.hpp>
#include <memory/heap.hpp>
#include <memory/paging.hpp>
#include <process/timer.hpp>
#include <memory/uaccess.hpp>
#include <kos/web_render_ipc.h>
#include <kos/web_renderer.h>

extern "C" const uint8_t kos_webrender_user_begin[], kos_webrender_user_end[];

namespace kos::process::web_ipc {
namespace {
namespace smp = kos::arch::x86::smp;
namespace uaccess = kos::memory::uaccess;
using kos::memory::Heap;

constexpr uint32_t kMessage = KOS_WEB_IPC_MESSAGE;
constexpr uint32_t kFrameBytes = KOS_WEB_FRAME_MAX_W * KOS_WEB_FRAME_MAX_H * 4u;

// Two messages in flight each way, delivered in the order they were sent
struct Queue {
    uint8_t* data = nullptr;              // kSlots * kMessage bytes
    uint32_t bytes[KOS_WEB_IPC_SLOTS]{};  // 0: free
    uint32_t order[KOS_WEB_IPC_SLOTS]{};
    uint32_t next = 0;
    void clear() { for (auto& b : bytes) b = 0; }
    bool full() const {
        for (auto b : bytes) if (!b) return false;
        return true;
    }
};

enum class State : uint8_t { Idle, Requested, Running, Failed };

// One document's measurements (#173, kernel/docs/browser-maintenance.md),
// in PIT ticks: reported on the serial line when its renderer stops
struct Metrics {
    uint32_t generation = 0;
    uint32_t opened = 0;        // the browser's OPEN
    uint32_t first_frame = 0;   // the renderer's first frame
    uint32_t frame_cpu = 0;     // the renderer's CPU ticks at that frame
    uint32_t left = 0;          // the browser left it (next OPEN, or ended)
    uint32_t peak_kib = 0;      // the renderer's memory at its frames
    bool painted = false;
    bool started = false;       // Pump started its renderer
};

struct Channel {
    uint32_t owner = 0;        // the browser's task, 0: free
    uint32_t generation = 0;   // the current document
    uint32_t renderer = 0;     // its renderer's task, 0: none yet
    State state = State::Idle;
    Queue to_renderer, to_browser;
    uint32_t* frame = nullptr; // kFrameBytes, kept for the next browser
    uint32_t frame_w = 0, frame_h = 0, frame_seq = 0;
    bool frame_ready = false;
    Metrics metrics;           // the current document
    Metrics replaced;          // the previous one, until Pump collects its renderer
};

Channel channels[kChannels];
uint32_t last_generation = 0;
smp::SpinLock lock;
struct Guard {
    uint32_t flags = smp::SpinLockIrqSave(lock);
    ~Guard() { smp::SpinUnlockIrqRestore(lock, flags); }
};

Channel* owned_by(uint32_t browser) {
    for (auto& c : channels) if (browser && c.owner == browser) return &c;
    return nullptr;
}

void copy(void* dst, const void* src, uint32_t n) {
    auto* d = static_cast<uint8_t*>(dst);
    const auto* s = static_cast<const uint8_t*>(src);
    for (uint32_t i = 0; i < n; ++i) d[i] = s[i];
}

void reset(Channel& c) {
    c.to_renderer.clear();
    c.to_browser.clear();
    c.frame_ready = false;
    c.frame_w = c.frame_h = c.frame_seq = 0;
}

// Queue one message copied from the caller (header checked first)
int32_t push(Queue& q, uint32_t user, uint32_t bytes, bool from_renderer) {
    kos_web_ipc_header_t h{};
    if (bytes < sizeof(h) || bytes > kMessage) return KOS_SC_E_ARGUMENT;
    if (uaccess::CopyFromUser(&h, sizeof(h), user, sizeof(h)) != uaccess::Result::Ok) return KOS_SC_E_ADDRESS;
    if (!kos_web_ipc_valid(&h, bytes, from_renderer)) return KOS_SC_E_ARGUMENT;
    if (!q.data) return KOS_SC_E_UNAVAILABLE;
    if (q.full()) return KOS_SC_E_AGAIN;
    if (uaccess::CheckSpan(user, bytes, false) != uaccess::Result::Ok) return KOS_SC_E_ADDRESS;
    uint32_t slot = 0;
    while (q.bytes[slot]) ++slot;
    uint8_t* at = q.data + slot * kMessage;
    copy(at, reinterpret_cast<const void*>(user), bytes);
    // The checked header, not a second read of the caller's memory
    copy(at, &h, sizeof(h));
    q.bytes[slot] = bytes;
    q.order[slot] = ++q.next;
    return KOS_SC_OK;
}

// Deliver the oldest message, with the channel's generation in its header
int32_t pop(Queue& q, uint32_t user, uint32_t capacity, uint32_t generation) {
    int32_t slot = -1;
    for (uint32_t i = 0; i < KOS_WEB_IPC_SLOTS; ++i)
        if (q.bytes[i] && (slot < 0 || q.order[i] < q.order[slot])) slot = (int32_t)i;
    if (slot < 0) return KOS_SC_E_AGAIN;
    const uint32_t bytes = q.bytes[slot];
    if (capacity < bytes) return KOS_SC_E_ARGUMENT;
    if (uaccess::CheckSpan(user, bytes, true) != uaccess::Result::Ok) return KOS_SC_E_ADDRESS;
    uint8_t* at = q.data + (uint32_t)slot * kMessage;
    reinterpret_cast<kos_web_ipc_header_t*>(at)->generation = generation;
    copy(reinterpret_cast<void*>(user), at, bytes);
    q.bytes[slot] = 0;
    return (int32_t)bytes;
}

int32_t browser_call(Scheduler& scheduler, uint32_t self, uint32_t op, uint32_t a, uint32_t b, uint32_t c) {
    if (op == KOS_SC_WEB_IPC_OPEN) {
        if (a || b || c) return KOS_SC_E_ARGUMENT;
        uint32_t generation, old = 0;
        {
            Guard g;
            Channel* ch = owned_by(self);
            if (!ch) for (auto& free : channels) if (!free.owner) { ch = &free; break; }
            if (!ch) return KOS_SC_E_CAPACITY;
            ch->owner = self;
            // Positive and never zero: the syscall returns it
            if (++last_generation > 0x7fffffffu) last_generation = 1;
            ch->generation = generation = last_generation;
            ch->state = State::Requested;
            reset(*ch);
            // A document that never got a renderer has nothing to report
            if (ch->metrics.started) {
                ch->replaced = ch->metrics;
                ch->replaced.left = PIT::TickCount();
                old = ch->renderer;
            }
            ch->metrics = Metrics{};
            ch->metrics.generation = generation;
            ch->metrics.opened = PIT::TickCount();
        }
        // The page left stops now, on the browser's own time: its launcher,
        // which collects it and starts the next renderer (Pump), shares
        // CPU 0 with the desktop and may run only some ticks later
        if (old) (void)scheduler.StopWebRenderer(old);
        if (!scheduler.RequestWebRenderer()) return KOS_SC_E_ACCESS;
        return (int32_t)generation;
    }
    Guard g;
    Channel* ch = owned_by(self);
    if (!ch) return KOS_SC_E_HANDLE;
    const bool gone = ch->state == State::Failed ||
        (ch->state == State::Running && scheduler.WebRendererGone(ch->renderer));
    switch (op) {
    case KOS_SC_WEB_IPC_SEND:
        if (c) return KOS_SC_E_ARGUMENT;
        if (gone) return KOS_SC_E_UNAVAILABLE;
        return push(ch->to_renderer, a, b, false);
    case KOS_SC_WEB_IPC_RECV: {
        if (c) return KOS_SC_E_ARGUMENT;
        const int32_t r = pop(ch->to_browser, a, b, ch->generation);
        return r == KOS_SC_E_AGAIN && gone ? KOS_SC_E_UNAVAILABLE : r;
    }
    case KOS_SC_WEB_IPC_FRAME: {
        if (!ch->frame_ready) return KOS_SC_E_AGAIN;
        const uint32_t bytes = ch->frame_w * ch->frame_h * 4u;
        if (b < bytes) return KOS_SC_E_ARGUMENT;
        const kos_web_frame_info_t info{ch->frame_w, ch->frame_h, ch->frame_seq, ch->generation};
        if (uaccess::CheckSpan(a, bytes, true) != uaccess::Result::Ok ||
            uaccess::CopyToUser(c, &info, sizeof(info), sizeof(info)) != uaccess::Result::Ok)
            return KOS_SC_E_ADDRESS;
        copy(reinterpret_cast<void*>(a), ch->frame, bytes);
        ch->frame_ready = false;
        return KOS_SC_OK;
    }
    default: return KOS_SC_E_ACCESS;
    }
}

int32_t renderer_call(uint32_t generation, uint32_t index,
                      uint32_t op, uint32_t a, uint32_t b, uint32_t c) {
    if (index >= kChannels) return KOS_SC_E_ACCESS;
    Guard g;
    Channel& ch = channels[index];
    // The generation names the document's one renderer: the kernel gave it
    // when it created the process, before Pump records its task (it may
    // already run). A renderer of an older document has nothing to say.
    if (!ch.owner || ch.generation != generation ||
        (ch.state != State::Requested && ch.state != State::Running))
        return KOS_SC_E_CANCELLED;
    switch (op) {
    case KOS_SC_WEB_IPC_SEND:
        return c ? KOS_SC_E_ARGUMENT : push(ch.to_browser, a, b, true);
    case KOS_SC_WEB_IPC_RECV:
        return c ? KOS_SC_E_ARGUMENT : pop(ch.to_renderer, a, b, generation);
    case KOS_SC_WEB_IPC_FRAME: {
        // b: width << 16 | height; c: the frame's sequence number
        const uint32_t w = b >> 16, h = b & 0xffffu;
        if (!kos_web_frame_size_valid(w, h)) return KOS_SC_E_ARGUMENT;
        if (!ch.frame) return KOS_SC_E_UNAVAILABLE;
        if (ch.frame_ready) return KOS_SC_E_AGAIN;   // one pending frame
        if (uaccess::CheckSpan(a, w * h * 4u, false) != uaccess::Result::Ok) return KOS_SC_E_ADDRESS;
        copy(ch.frame, reinterpret_cast<const void*>(a), w * h * 4u);
        ch.frame_w = w; ch.frame_h = h; ch.frame_seq = c;
        ch.frame_ready = true;
        if (!ch.metrics.painted) {
            // The caller is the renderer's thread
            ch.metrics.painted = true;
            ch.metrics.first_frame = PIT::TickCount();
            auto* self = g_scheduler ? g_scheduler->GetCurrentTask() : nullptr;
            ch.metrics.frame_cpu = self ? self->total_runtime : 0;
        }
        return KOS_SC_OK;
    }
    default: return KOS_SC_E_ACCESS;
    }
}

// Stop a renderer and forget it, once it can run no more: until then its
// completion record keeps it confined (Scheduler::IsCurrentWebRenderer)
void stop(Scheduler& scheduler, uint32_t renderer) {
    if (!renderer) return;
    scheduler.KillTask(renderer);
    for (uint32_t i = 0; i < 500 && scheduler.IsAlive(renderer); ++i) scheduler.SleepTask(scheduler.GetCurrentTask()->task_id, 10);
    if (!scheduler.IsAlive(renderer)) scheduler.AbandonUserCompletion(renderer);
}

uint32_t ms(uint32_t ticks) {
    const uint32_t hz = PIT::GetFrequency();
    return hz ? (uint32_t)((uint64_t)ticks * 1000u / hz) : 0;
}

uint32_t kib(Scheduler& scheduler, uint32_t task, uint32_t* cpu = nullptr, uint32_t* end = nullptr) {
    uint32_t runtime = 0, pd = 0;
    if (!scheduler.GetTaskUsage(task, runtime, pd, end)) return 0;
    if (cpu) *cpu = runtime;
    return pd ? kos::memory::AddressSpace::ProgramPages(pd) * 4u : 0;
}

// Collect a document's renderer and log what it cost: time to its first
// frame, the private memory of the renderer (the most seen, at its frames
// or now) and of the browser (pages mapped in their program windows), the
// channel's kernel buffers, the renderer's CPU time before and after that
// frame, the time from the browser leaving the document to the renderer's
// end (0 if it had ended by itself before; the scheduler notes when, see
// Scheduler::NoteEndLocked) and how long the launcher took to get there.
// browser = 0 once the browser has ended.
void stop_measured(Scheduler& scheduler, uint32_t renderer, const Metrics& m, uint32_t browser) {
    if (!renderer) return;
    const uint32_t pumped = PIT::TickCount();
    uint32_t cpu = m.frame_cpu, end = 0;
    uint32_t renderer_kib = kib(scheduler, renderer, &cpu, &end);
    if (renderer_kib < m.peak_kib) renderer_kib = m.peak_kib;
    const uint32_t browser_kib = browser ? kib(scheduler, browser) : 0;
    const uint32_t channel_kib = (2u * KOS_WEB_IPC_SLOTS * kMessage + kFrameBytes) / 1024u;
    const uint32_t ended = m.left ? m.left : pumped;
    stop(scheduler, renderer);
    // Still running when the launcher came (it never should): until now
    if (!end) end = PIT::TickCount();
    const uint32_t stop_ticks = (int32_t)(end - ended) > 0 ? end - ended : 0u;
    const uint32_t launcher_ticks = (int32_t)(pumped - ended) > 0 ? pumped - ended : 0u;
    char first[16] = "none";
    if (m.painted) kos::sys::snprintf(first, sizeof(first), "%u", ms(m.first_frame - m.opened));
    const uint32_t after = m.painted && cpu >= m.frame_cpu ? cpu - m.frame_cpu : 0;
    char line[256];
    kos::sys::snprintf(line, sizeof(line),
        "web: metrics document %u: first frame %s ms, renderer %u KiB, browser %u KiB, channel %u KiB, "
        "cpu %u ms, after first frame %u of %u ms, stop %u ms (launcher %u ms)\n",
        m.generation, first, renderer_kib, browser_kib, channel_kib, ms(cpu),
        ms(after), m.painted && (int32_t)(ended - m.first_frame) > 0 ? ms(ended - m.first_frame) : 0u,
        ms(stop_ticks), ms(launcher_ticks));
    kos::lib::serial_write(line);
}

bool buffers(Channel& c) {
    if (!c.to_renderer.data) c.to_renderer.data = static_cast<uint8_t*>(Heap::Alloc(KOS_WEB_IPC_SLOTS * kMessage, 16));
    if (!c.to_browser.data) c.to_browser.data = static_cast<uint8_t*>(Heap::Alloc(KOS_WEB_IPC_SLOTS * kMessage, 16));
    if (!c.frame) c.frame = static_cast<uint32_t*>(Heap::Alloc(kFrameBytes, 16));
    return c.to_renderer.data && c.to_browser.data && c.frame;
}
} // namespace

int32_t Dispatch(uint32_t op, uint32_t a, uint32_t b, uint32_t c) {
    auto* scheduler = g_scheduler;
    if (!scheduler) return KOS_SC_E_CONTEXT;
    uint32_t self = 0, generation = 0, index = 0;
    switch (scheduler->GetWebIpcRole(self, generation, index)) {
    case WebIpcRole::Browser: return browser_call(*scheduler, self, op, a, b, c);
    case WebIpcRole::Renderer: {
        if (op == KOS_SC_WEB_IPC_OPEN) return KOS_SC_E_ACCESS;
        const int32_t r = renderer_call(generation, index, op, a, b, c);
        if (r == KOS_SC_OK && op == KOS_SC_WEB_IPC_FRAME) {
            // The renderer's memory as it presents: its peak for the metrics,
            // should it have ended by the time it is stopped
            auto* self = scheduler->GetCurrentTask();
            const uint32_t now_kib = self && self->page_dir
                ? kos::memory::AddressSpace::ProgramPages(self->page_dir) * 4u : 0;
            Guard g;
            Channel& ch = channels[index];
            if (ch.generation == generation && now_kib > ch.metrics.peak_kib) ch.metrics.peak_kib = now_kib;
        }
        return r;
    }
    default: return KOS_SC_E_ACCESS;
    }
}

void Pump(Scheduler& scheduler, uint32_t browser) {
    if (!scheduler.TakeWebRendererRequest(browser)) return;
    uint32_t old = 0, generation = 0, index = 0;
    Metrics replaced;
    Channel* ch = nullptr;
    {
        Guard g;
        ch = owned_by(browser);
        if (!ch) return;
        old = ch->renderer;
        ch->renderer = 0;
        generation = ch->generation;
        replaced = ch->replaced;
        ch->replaced = Metrics{};
        index = (uint32_t)(ch - channels);
    }
    stop_measured(scheduler, old, replaced, browser);
    uint32_t child = 0;
    if (buffers(*ch)) {
        Cpu0Scope cpu0;
        kos::lib::UserElf elf;
        const char* args[] = {"webrender"};
        UserProcessContext context{};
        // No UID, terminal, file, graphics or network grants: the document
        // generation and the channel, assigned here, are all it has
        context.web_document = generation;
        context.web_origin = index + 1;
        context.web_ipc = true;
        // The browser's user: it opens nothing with it (kos_web_renderer_allows),
        // but ps lists it and kill stops a page that hangs
        (void)scheduler.GetChildIdentity(browser, context.uid, context.gid);
        const auto size = (uint32_t)((uintptr_t)kos_webrender_user_end - (uintptr_t)kos_webrender_user_begin);
        if (elf.Prepare(kos_webrender_user_begin, size, 1, args) == kos::lib::UserElfResult::Ok)
            // Its syscalls are only this channel's IPC, sleep and uptime, all
            // safe on any CPU: placed at start on the least loaded CPU (#322)
            // and free to move at user-mode boundaries (#324)
            child = elf.Start("webrender", false, affinity::kMigrate, &context);
    }
    char line[96];
    kos::sys::snprintf(line, sizeof(line), "web: renderer 0x%x for document %u%s\n",
                       child ? child | kIsolatedPidBit : 0u, generation, child ? "" : " (could not start)");
    kos::lib::serial_write(line);
    bool orphan = false;
    {
        Guard g;
        if (ch->owner != browser) orphan = true;          // the browser ended meanwhile
        else {
            ch->renderer = child;
            // A newer document asked meanwhile: the next Pump replaces this one
            if (ch->generation == generation) {
                ch->state = child ? State::Running : State::Failed;
                ch->metrics.started = child != 0;
            }
        }
    }
    if (orphan) stop(scheduler, child);
}

void Close(Scheduler& scheduler, uint32_t browser, uint32_t ended) {
    uint32_t renderer = 0;
    Metrics metrics;
    {
        Guard g;
        Channel* ch = owned_by(browser);
        if (!ch) return;
        renderer = ch->renderer;
        metrics = ch->metrics;
        // Measured from the browser's end, not from its launcher's wake
        metrics.left = ended ? ended : PIT::TickCount();
        ch->owner = 0;
        ch->renderer = 0;
        ch->state = State::Idle;
        reset(*ch);
    }
    stop_measured(scheduler, renderer, metrics, 0);
}
} // namespace kos::process::web_ipc
