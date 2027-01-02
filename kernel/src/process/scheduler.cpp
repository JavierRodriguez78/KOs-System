#include <process/affinity.hpp>
#include <process/placement.hpp>
#include <kos/user_ipinfo.h>
#include <arch/x86/hardware/interrupts/interrupt_frame.hpp>
#include <arch/x86/memory/tss.hpp>
#include <common/panic.hpp>
#include <process/scheduler.hpp>
#include <process/message_queue.hpp>
#include <kos/graphics_control.h>
#include <process/task_id.hpp>
#include <process/cpu_telemetry.hpp>
#include <kos/cpu_sample.h>
#include <kos/sched_stats.h>
#include <kos/cpuload_command.h>
#include <lib/user_exec_request.hpp>
#include <kos/web_renderer.h>
#include <lib/libc/keys.h>
#include <audio/audio_kernel.hpp>
#include <ui/app_gfx.hpp>
#include <drivers/gpu/gfx3d_device.hpp>
#include <memory/paging.hpp>
#include <net/netstack.hpp>
#ifdef KOS_RING3_TCP_TEST
#include <net/tcp_ipv4.hpp>
#endif
#include <kos/user_net.h>
#include <process/thread.h>
#include <process/thread_manager.hpp>
#include <memory/heap.hpp>
#include <lib/string.hpp>
#include <console/logger.hpp>
#include <arch/x86/hardware/interrupts/interrupt_manager.hpp>
#include <process/timer.hpp>

using namespace kos::process;
using namespace kos::memory;
using namespace kos::console;
namespace smp = kos::arch::x86::smp;
namespace tss = kos::arch::x86::tss;
namespace intr = kos::arch::x86::hardware::interrupts;

namespace {
    // Save EFLAGS and disable interrupts; restore with irq_restore().
    inline uint32_t irq_save() {
        uint32_t flags;
        asm volatile("pushfl; popl %0; cli" : "=r"(flags) :: "memory");
        return flags;
    }
    inline void irq_restore(uint32_t flags) {
        asm volatile("pushl %0; popfl" :: "r"(flags) : "memory", "cc");
    }

    // Smallest stack we hand out: kernel commands and ELF apps run on it.
    constexpr uint32_t kMinStackSize = 16 * 1024;

    constexpr uint32_t kInitialUserFlags = 0x202u; // IF and reserved bit 1
    constexpr uint32_t kUserStatusFlags = 0xCD5u;  // OF, DF, SF, ZF, AF, PF, CF
    bool user_context(const Thread* t) { return (t->context.cs & 3u) == 3u; }
}

// Global scheduler instance
Scheduler* kos::process::g_scheduler = nullptr;

// Called by the interrupt stub once it is running on the stack it returns to.
extern "C" void kos_int_finish() {
    if (g_scheduler && smp::This().release) g_scheduler->FinishSwitch();
}

// TimerHandler implementation
TimerHandler::TimerHandler(Scheduler* sched, uint32_t quantum) 
    : scheduler(sched), quantum_ticks(quantum) {
}

void TimerHandler::HandleTimerInterrupt(uint32_t esp) {
    if (scheduler && scheduler->IsSchedulingEnabled()) {
        scheduler->OnTimerTick(esp);
    }
}

Scheduler::Scheduler() 
    : sleeping_tasks(nullptr), all_tasks(nullptr), zombie_tasks(nullptr),
      next_task_id(1), current_tick(0), timer_handler(nullptr), scheduling_enabled(false) {
    for (uint32_t i = 0; i < smp::kMaxCpus; i++) current_task[i] = nullptr;
    for (int i = 0; i < 5; i++) {
        ready_queues[i] = nullptr;
        ready_queue_tails[i] = nullptr;
    }
    timer_handler = new TimerHandler(this, 10);
    Logger::Log("Advanced scheduler initialized");
}

Scheduler::~Scheduler() {
    Thread* t = all_tasks;
    while (t) {
        Thread* n = t->all_next;
        delete t;
        t = n;
    }
    if (timer_handler) delete timer_handler;
}

uint32_t Scheduler::Lock() { return smp::SpinLockIrqSave(lock); }
void Scheduler::Unlock(uint32_t flags) { smp::SpinUnlockIrqRestore(lock, flags); }
void Scheduler::UnlockKeepIrqOff() { asm volatile("" ::: "memory"); lock.value = 0; }

uint32_t Scheduler::AllocateTaskId() {
    uint32_t f = Lock();
    uint32_t id = AllocateFreshTaskId(next_task_id);
    Unlock(f);
    return id;
}

Thread* Scheduler::CreateTask(void* entry_point, uint32_t stack_size, ThreadPriority priority,
                              const char* name, void* user_arg, int32_t affinity, bool start) {
    if (stack_size < kMinStackSize) stack_size = kMinStackSize;
    Thread* new_task = ThreadFactory::CreateThread(AllocateTaskId(), entry_point, stack_size, priority, name);
    if (!new_task) {
        Logger::Log("Failed to create task");
        return nullptr;
    }
    new_task->user_arg = user_arg;
    new_task->cpu_affinity = (int8_t)affinity;

    uint32_t f = Lock();
    new_task->all_next = all_tasks;
    all_tasks = new_task;
    if (start) AddToReadyQueue(new_task);
    else new_task->state = TASK_SUSPENDED;
    Unlock(f);
    return new_task;
}

uint32_t Scheduler::CreateUserTask(uint32_t pd, uint32_t ip, uint32_t user_top,
                                  const char* name, bool grant_console, uint32_t cpu,
                                  const UserProcessContext* context) {
    const bool migrate = cpu == affinity::kMigrate;
    const bool place = migrate || cpu == affinity::kPlaceAtStart;
    if (!smp::g_percpu_ready || (!place && (cpu >= smp::OnlineCount() || !smp::g_cpus[cpu].online)) ||
        !Paging::WriteProtectionEnabled())
        return 0;
    UserProcessContext inherited{};
    if (context) {
        uint32_t length = 0;
        while (length < sizeof(context->cwd) && context->cwd[length]) ++length;
        if (!length || length == sizeof(context->cwd) || context->cwd[0] != '/' ||
            context->terminal < -1 || (context->terminal < 0 && context->terminal_window) ||
            (context->terminal >= 0 && !context->terminal_window)) return 0;
        uint32_t target_length = 0;
        while (target_length < sizeof(context->build_target) && context->build_target[target_length])
            ++target_length;
        if (target_length == sizeof(context->build_target) ||
            (target_length && (context->build_target[0] != '/' || context->uid == 0xFFFFFFFFu))) return 0;
        if (bool(context->control_pid) != bool(context->control_operation) ||
            (context->control_pid && (!(context->control_pid & kIsolatedPidBit) ||
             context->control_pid == kIsolatedPidBit || context->uid == 0xffffffffu ||
             context->control_operation > KOS_SC_CONTROL_RESUME))) return 0;
        if (context->grant_cpu_record && (context->uid != 0 || context->cpu_record_seconds > KOS_CPU_RECORD_MAX_S)) return 0;
        if (context->cpu_admin.op && (context->uid == 0xffffffffu || context->cpu_admin.op > CPU_ADMIN_LAST ||
            (kos_cpu_admin_mutates(context->cpu_admin.op) && context->uid != 0))) return 0;
        if (context->gpu_compute.mode && (context->uid == 0xffffffffu ||
            !kos_gpu_compute_valid(&context->gpu_compute) || context->web_document ||
            !context->stream_stdout || !context->grant_cancel)) return 0;
        if (context->cursor_change && (!kos_cursor_mutation(context->cursor_change) || context->uid != 0 ||
            context->terminal < 0 || !context->terminal_window || context->web_document)) return 0;
        inherited = *context;
        // Never expose unused bytes of the caller's context storage.
        for (uint32_t i = length; i < sizeof(inherited.cwd); ++i) inherited.cwd[i] = 0;
    }
    if (inherited.load_duration && (inherited.uid == 0xffffffffu || grant_console ||
        inherited.stream_stdout || inherited.terminal >= 0 || inherited.web_document ||
        inherited.load_duration > KOS_CPULOAD_MAX_SECONDS*KOS_CPULOAD_HZ ||
        inherited.load_burst > KOS_CPULOAD_MAX_BURST*KOS_CPULOAD_HZ)) return 0;
    if ((inherited.web_ipc && !inherited.web_document) ||
        (inherited.grant_web_renderer && (inherited.web_document || inherited.uid == 0xffffffffu))) return 0;
    if ((!inherited.web_document != !inherited.web_origin) ||
        (inherited.web_document && (grant_console || inherited.stream_stdout || inherited.terminal >= 0))) return 0;
    auto* task = new Thread();
    if (!task) return 0;
    task->reclaim_storage = true;
    if (!task->PrepareEntryStack()) {
        ThreadFactory::DestroyThread(task);
        return 0;
    }
    task->task_id = AllocateTaskId();
    if (!task->task_id || (task->task_id & kIsolatedPidBit)) {
        ThreadFactory::DestroyThread(task);
        return 0;
    }
    task->SetName(name);
    if (!place) task->cpu_affinity = static_cast<int8_t>(cpu);
    task->migratable = migrate;
    auto& c = task->context;
    c.eip = ip;
    c.esp = user_top;
    c.cs = tss::kUserCode;
    c.ss = c.ds = c.es = c.fs = c.gs = tss::kUserData;
    c.eflags = kInitialUserFlags;
    // Publish only after selectors, address space and privileged stack exist.
    const auto flags = Lock();
    Thread* parent = GetCurrentTask();
    UserCompletion* slot = nullptr;
    for (auto& item : user_completions) if (!item.child) { slot = &item; break; }
    bool valid_cancel = !inherited.cancel_pid;
    if (inherited.uid == 0 && parent && !user_context(parent) &&
        (inherited.cancel_pid & kIsolatedPidBit)) {
        const auto target = inherited.cancel_pid & ~kIsolatedPidBit;
        for (const auto& item : user_completions)
            if (item.child == target && target && item.parent == parent->task_id &&
                !item.reaped && FindTask(target)) {
                valid_cancel = true;
                break;
            }
    }
    unsigned loads=0;
    if (inherited.load_duration) for (const auto& item : user_completions)
        if (item.child && item.context.load_duration) ++loads;
    if (!parent || !slot || !valid_cancel || (inherited.load_duration &&
        (user_context(parent) || loads>=KOS_CPULOAD_MAX_WORKERS)) || !AddressSpace::ClaimUserStart(pd, ip, user_top)) {
        Unlock(flags);
        ThreadFactory::DestroyThread(task);
        return 0;
    }
    task->page_dir = pd;
    task->background = inherited.load_duration && inherited.load_background;
    // Placement at start (#322): pinned for life to the CPU chosen now; the
    // parent creating it is not counted as load
    if (place) {
        const int32_t chosen = PlaceLocked(task, parent, PlaceFor::kLife);
        cpu = chosen < 0 ? 0u : (uint32_t)chosen;
        task->cpu_affinity = static_cast<int8_t>(cpu);
        ++cpu_counters[cpu].placed;
    }
    slot->parent = parent->task_id;
    slot->child = task->task_id;
    slot->console = grant_console;
    inherited.grant_stdin = inherited.grant_stdin && grant_console && inherited.uid != 0xFFFFFFFFu;
    slot->context = inherited;
    task->all_next = all_tasks;
    all_tasks = task;
    const auto id = task->task_id;
    AddToReadyQueue(task);
    Unlock(flags);
    // A remote CPU can already retire the child. Never return a raw TCB.
    smp::SendWake(cpu);
    return id;
}

void Scheduler::AdoptCurrentContext(Thread* boot_thread, uint32_t cpu) {
    if (!boot_thread || cpu >= smp::kMaxCpus) return;
    uint32_t f = Lock();
    // The boot path keeps running on its own stack; the thread's context is
    // filled in the first time it is switched out.
    boot_thread->state = TASK_RUNNING;
    boot_thread->next = nullptr;
    boot_thread->on_cpu = 1;
    boot_thread->has_run = true;
    boot_thread->last_cpu = (uint8_t)cpu;
    boot_thread->all_next = all_tasks;
    all_tasks = boot_thread;
    SetSliceFor(boot_thread);
    current_task[cpu] = boot_thread;
    smp::SetEntryThread(boot_thread);
    Unlock(f);
}

void Scheduler::AddToReadyQueue(Thread* task) {
    if (!task) return;
    const auto was = task->state;
    // A wake-up (not a preempted thread going back): count it on the CPU
    // that makes it, as local or as one another CPU must take (#320)
    if (was != TASK_RUNNING && was != TASK_READY && smp::g_percpu_ready) {
        const uint32_t cpu = smp::CurrentCpu();
        if (CanRunOn(task, cpu)) ++cpu_counters[cpu].wake_local;
        else ++cpu_counters[cpu].wake_remote;
    }
    // Placement (#322). A free thread that is created or wakes up gets the
    // CPU process/placement.hpp chooses; a preempted one going back has no
    // place, so any CPU takes it as before (rebalancing is #323).
    task->placed_cpu = -1;
    // One that waited (blocked, slept, created, resumed) starts a whole new
    // slice; only a preempted one keeps the rest of its own (#326)
    if (was != TASK_RUNNING && was != TASK_READY) {
        task->time_slice = 0;
        task->slice_spent = false;
    }
    int32_t target = -1;
    if (was != TASK_RUNNING && smp::g_percpu_ready && smp::OnlineCount() > 1) {
        if (task->cpu_affinity < 0) {
            target = PlaceLocked(task, nullptr, PlaceFor::kWake);
            task->placed_cpu = (int8_t)target;
            if (target >= 0) ++cpu_counters[target].placed;
        } else target = task->cpu_affinity;
    }
    task->state = TASK_READY;
    task->next = nullptr;
    int priority = (int)task->priority;
    if (priority < 0 || priority >= 5) priority = PRIORITY_NORMAL;
    if (!ready_queues[priority]) {
        ready_queues[priority] = ready_queue_tails[priority] = task;
    } else {
        ready_queue_tails[priority]->next = task;
        ready_queue_tails[priority] = task;
    }
    // Tell that CPU now if it will take the thread, instead of leaving it to
    // its next tick (a wake-up made by CPU 0's tick, a thread created
    // elsewhere). SendWake skips this CPU; the IPI waits for the lock.
    if (target >= 0 && WouldTake((uint32_t)target, task)) smp::SendWake((uint32_t)target);
}

bool Scheduler::WouldTake(uint32_t cpu, const Thread* t) const {
    if (cpu >= smp::OnlineCount() || !smp::g_cpus[cpu].online) return false;
    const Thread* cur = current_task[cpu];
    return !cur || cur == smp::g_cpus[cpu].idle || (int)t->priority < (int)cur->priority;
}

bool Scheduler::LeaveForPlacedCpu(const Thread* t, uint32_t cpu) const {
    return t->cpu_affinity < 0 && t->placed_cpu >= 0 && (uint32_t)t->placed_cpu != cpu &&
           WouldTake((uint32_t)t->placed_cpu, t);
}

int32_t Scheduler::PlaceLocked(const Thread* t, const Thread* creator, PlaceFor why) const {
    uint32_t load[placement::kMaxCpus] = {};
    uint32_t online = 0;
    const uint32_t n = smp::OnlineCount();
    for (uint32_t cpu = 0; cpu < n && cpu < placement::kMaxCpus; ++cpu)
        if (smp::g_cpus[cpu].online) online |= 1u << cpu;
    if (why == PlaceFor::kLife) {
        // A Ring 3 program keeps the CPU for its whole life: what runs or
        // waits this instant says little (a CPU 0 service that is ready for
        // a millisecond). Count the live Ring 3 threads pinned to each CPU.
        for (const Thread* r = all_tasks; r; r = r->all_next)
            if (r != t && r != creator && r->state != TASK_TERMINATED && user_context(r) &&
                r->cpu_affinity >= 0 && (uint32_t)r->cpu_affinity < placement::kMaxCpus)
                ++load[r->cpu_affinity];
        return placement::ChooseCpu(load, online, placement::kNoLastCpu);
    }
    for (uint32_t cpu = 0; cpu < n && cpu < placement::kMaxCpus; ++cpu) {
        if (!smp::g_cpus[cpu].online) continue;
        const Thread* cur = current_task[cpu];
        if (cur && cur != smp::g_cpus[cpu].idle && cur != creator && cur != t) load[cpu] = 1;
    }
    for (int priority = 0; priority < 5; priority++)
        for (const Thread* r = ready_queues[priority]; r; r = r->next) {
            if (r == t || r == creator || r->priority == PRIORITY_IDLE) continue;
            const int32_t home = r->cpu_affinity >= 0 ? r->cpu_affinity : r->placed_cpu;
            if (home >= 0 && (uint32_t)home < placement::kMaxCpus) ++load[home];
        }
    const int32_t last = t->has_run ? (int32_t)t->last_cpu : placement::kNoLastCpu;
    return why == PlaceFor::kRequeue ? placement::ChooseCpuToRequeue(load, online, last)
                                     : placement::ChooseCpu(load, online, last);
}

// Best queued task this CPU may run now (FIFO within a priority). A thread
// whose slice was spent comes last, whatever its priority (#326).
Thread* Scheduler::PeekHighestPriorityTask(Thread* exclude, uint32_t cpu) const {
    // Background tasks only while the quota's budget has room (#78). The
    // current task is leaving if it is the one excluded: its CPU is free.
    uint32_t running = RunningBackground();
    if (exclude && exclude->background && current_task[cpu] == exclude && running) --running;
    const bool throttled = !bg_budget.AllowsMore(smp::OnlineCount(), running);
    Thread* spent = nullptr;
    for (int priority = 0; priority < 5; priority++) {
        // Within a priority, this CPU's own threads first (pinned to it,
        // placed on it, or placed nowhere), FIFO; a free thread placed on a
        // busy CPU only if there is none: taking it then is the rebalancing
        // of ready threads (#323). A running thread is never taken.
        Thread* other = nullptr;
        for (Thread* t = ready_queues[priority]; t; t = t->next) {
            if (t->background && throttled) continue;          // background budget spent (#78)
            if (t == exclude || t->on_cpu || !CanRunOn(t, cpu) || LeaveForOtherCpu(t, cpu) ||
                LeaveForPlacedCpu(t, cpu)) continue;
            if (t->slice_spent) {                               // behind every other ready thread (#326)
                if (!spent) spent = t;
                continue;
            }
            if (t == smp::g_cpus[cpu].idle && spent) return spent;   // even a spent thread before idling
            if (t->cpu_affinity >= 0 || t->placed_cpu < 0 || (uint32_t)t->placed_cpu == cpu) return t;
            if (!other) other = t;
        }
        if (other) return other;
    }
    return spent;
}

int32_t Scheduler::IdleOtherCpu(uint32_t cpu) const {
    const uint32_t n = smp::OnlineCount();
    for (uint32_t i = 0; i < n; ++i) {
        if (i == cpu || !smp::g_cpus[i].online) continue;
        const Thread* t = current_task[i];
        if (!t || t == smp::g_cpus[i].idle) return (int32_t)i;
    }
    return -1;
}

void Scheduler::SampleReadyLocked(uint32_t cpu) {
    const Thread* cur = current_task[cpu];
    if (!cur || cpu >= smp::kMaxCpus) return;
    const bool idle = cur == smp::g_cpus[cpu].idle;
    auto& k = cpu_counters[cpu];
    ++k.ready_samples;
    for (int priority = 0; priority < 5; priority++)
        for (const Thread* t = ready_queues[priority]; t; t = t->next) {
            if (t->on_cpu) continue;               // still leaving another CPU
            if (CanRunOn(t, cpu)) {
                ++k.ready_eligible;
                if (t->cpu_affinity >= 0) ++k.ready_pinned;
            } else if (idle) ++k.stranded;         // waits for another CPU while this one idles
        }
}

void Scheduler::ReadSchedStats(kos_sched_stats& out) {
    out = {};
    out.size = sizeof(out);
    out.version = KOS_SCHED_STATS_VERSION;
    out.detected = smp::DetectedCount();
    out.online = smp::OnlineCount();
    const auto flags = Lock();
    out.tick = current_tick;
    const uint64_t tsc = smp::ReadTsc();
    out.tsc_lo = (uint32_t)tsc;
    out.tsc_hi = (uint32_t)(tsc >> 32);
    for (uint32_t cpu = 0; cpu < KOS_SCHED_STATS_SLOTS && cpu < smp::kMaxCpus; ++cpu) {
        auto& o = out.core[cpu];
        const auto& c = smp::g_cpus[cpu];
        if (!c.online) {
            o.state = cpu < out.detected ? KOS_SCHED_CPU_DETECTED : KOS_SCHED_CPU_ABSENT;
            continue;
        }
        out.online_mask |= 1u << cpu;
        o.state = KOS_SCHED_CPU_ONLINE;
        o.busy_ticks = c.busy_ticks;
        o.idle_ticks = c.idle_ticks;
        const uint64_t halted = smp::HaltedCycles(cpu);
        o.halted_lo = (uint32_t)halted;
        o.halted_hi = (uint32_t)(halted >> 32);
        const auto& k = cpu_counters[cpu];
        o.switches = k.switches; o.runs = k.runs; o.migrations_in = k.migrations_in;
        o.ready_samples = k.ready_samples; o.ready_eligible = k.ready_eligible;
        o.ready_pinned = k.ready_pinned; o.stranded = k.stranded;
        o.wake_local = k.wake_local; o.wake_remote = k.wake_remote;
        o.ipi_sent = smp::g_idle_clock[cpu].ipi_sent; o.ipi_received = k.ipi_received;
        o.affinity_moves = k.affinity_moves; o.handovers = k.handovers;
        o.placed = k.placed;
        const Thread* t = current_task[cpu];
        if (!t || t == c.idle) o.running = KOS_SCHED_RUN_IDLE;
        else if (t->cpu_affinity >= 0)
            o.running = t->page_dir ? KOS_SCHED_RUN_PINNED_PROGRAM : KOS_SCHED_RUN_PINNED_KERNEL;
        else o.running = t->page_dir ? KOS_SCHED_RUN_FREE_PROGRAM : KOS_SCHED_RUN_FREE_KERNEL;
    }
    for (const Thread* t = all_tasks; t; t = t->all_next) {
        if (t->state == TASK_TERMINATED) continue;
        ++out.threads;
        bool idle = false;
        for (uint32_t cpu = 0; cpu < smp::kMaxCpus; ++cpu) idle = idle || t == smp::g_cpus[cpu].idle;
        if (idle) continue;
        if (t->cpu_affinity < 0) ++(t->page_dir ? out.free_program : out.free_kernel);
        else if ((uint32_t)t->cpu_affinity < KOS_SCHED_STATS_SLOTS)
            ++(t->page_dir ? out.core[t->cpu_affinity].pinned_program : out.core[t->cpu_affinity].pinned_kernel);
    }
    for (int priority = 0; priority < 5; priority++)
        for (const Thread* t = ready_queues[priority]; t; t = t->next) ++out.ready_now;
    Unlock(flags);
}

bool Scheduler::HasOtherReadyTask() {
    const auto flags = Lock();
    const uint32_t cpu = smp::CurrentCpu();
    const bool ready = PeekHighestPriorityTask(current_task[cpu], cpu) != nullptr;
    Unlock(flags);
    return ready;
}

bool Scheduler::RemoveFromReadyQueues(Thread* task) {
    for (int priority = 0; priority < 5; priority++) {
        Thread* prev = nullptr;
        for (Thread* t = ready_queues[priority]; t; prev = t, t = t->next) {
            if (t != task) continue;
            if (prev) prev->next = t->next; else ready_queues[priority] = t->next;
            if (ready_queue_tails[priority] == t) ready_queue_tails[priority] = prev;
            t->next = nullptr;
            return true;
        }
    }
    return false;
}

bool Scheduler::RemoveFromSleeping(Thread* task) {
    for (Thread** pp = &sleeping_tasks; *pp; pp = &(*pp)->next) {
        if (*pp == task) {
            *pp = task->next;
            task->next = nullptr;
            return true;
        }
    }
    return false;
}

void Scheduler::UnlinkFromAll(Thread* task) {
    for (Thread** pp = &all_tasks; *pp; pp = &(*pp)->all_next) {
        if (*pp == task) {
            *pp = task->all_next;
            task->all_next = nullptr;
            return;
        }
    }
}

void Scheduler::ProcessSleepingTasks() {
    // Threads due at the same tick are placed in two rounds (#323): first
    // those that go back to their own CPU, then the others. Placed one by
    // one in list order, the second of two threads sharing a CPU would take
    // a CPU whose own thread wakes later in the list, and that one would
    // move in turn: every thread migrating at every wake-up.
    Thread* later = nullptr;
    Thread** later_tail = &later;
    Thread** cur = &sleeping_tasks;
    while (*cur) {
        Thread* task = *cur;
        if ((int32_t)(current_tick - task->sleep_until) >= 0) {
            *cur = task->next;
            if (task->cpu_affinity < 0 && task->has_run && smp::g_percpu_ready && smp::OnlineCount() > 1 &&
                PlaceLocked(task, nullptr, PlaceFor::kWake) != (int32_t)task->last_cpu) {
                task->next = nullptr;
                *later_tail = task;
                later_tail = &task->next;
            } else AddToReadyQueue(task);
        } else {
            cur = &task->next;
        }
    }
    while (later) {
        Thread* task = later;
        later = task->next;
        AddToReadyQueue(task);
    }
}

void Scheduler::SetSliceFor(Thread* task) {
    switch (task->priority) {
        case PRIORITY_CRITICAL: task->time_slice = 20; break;
        case PRIORITY_HIGH:     task->time_slice = 15; break;
        case PRIORITY_NORMAL:   task->time_slice = 10; break;
        case PRIORITY_LOW:      task->time_slice = 5;  break;
        default:                task->time_slice = 3;  break;
    }
}

void Scheduler::TakeTurnLocked(Thread* next, uint32_t cpu) {
    // Refilled only when spent: refilled at every resume, a busy thread
    // that CPU 0's services preempt hundreds of times a second never
    // reached the end of its slice, and less important threads on that CPU
    // never ran (found by the regression matrix, #326).
    if (next->time_slice == 0) SetSliceFor(next);
    if (!next->slice_spent && next != smp::g_cpus[cpu].idle)
        for (int priority = 0; priority < (int)next->priority && priority < 5; priority++)
            for (Thread* t = ready_queues[priority]; t; t = t->next)
                if (t->slice_spent && t->last_cpu == cpu) t->slice_spent = false;
    next->slice_spent = false;
}

// The address space of `t` is loaded by the interrupt stub once it leaves the
// current thread's stack (see PerCpu::pending_cr3).
static void PrepareSpace(uint32_t cpu, Thread* t) {
    const uint32_t want = t->page_dir ? t->page_dir : kos::memory::AddressSpace::KernelDirectory();
    uint32_t cur;
    asm volatile("mov %%cr3, %0" : "=r"(cur));
    cur &= 0xFFFFF000u;
    if (!smp::g_percpu_ready) { kos::memory::AddressSpace::Activate(t->page_dir); return; }
    smp::g_cpus[cpu].pending_cr3 = (cur != want) ? want : 0;
}

// x87 FPU state, saved and restored at every switch. Programs may compute in
// floating point; the kernel itself never uses the FPU (it is built without
// float code), so the state on the CPU is always the interrupted thread's.
// FNSAVE/FRSTOR work on every x86 CPU and need no alignment or CR4 setup.
static inline void SaveFpu(Thread* t) {
    asm volatile("fnsave %0" : "=m"(t->fpu_state) :: "memory");   // also re-initialises the FPU
    t->fpu_saved = 1;
}

static inline void LoadFpu(Thread* t) {
    if (t->fpu_saved) asm volatile("frstor %0" :: "m"(t->fpu_state) : "memory");
    else asm volatile("fninit" ::: "memory");                       // a new thread
}

// Switch this CPU from its current task (interrupted at `esp`) to `next`
// (already removed from the ready queue). The caller holds the lock and has
// set the current task's state: RUNNING means "put back in the ready queue".
uint32_t Scheduler::SwitchTo(Thread* next, uint32_t esp, uint32_t cpu) {
    Thread* prev = current_task[cpu];
    if (next == prev) {
        prev->state = TASK_RUNNING;
        SetSliceFor(prev);
        return esp;
    }
    if (prev) {
        if (prev->state != TASK_TERMINATED) {
            SaveContextFromInterrupt(prev, esp);
            SaveFpu(prev);
            // A migratable Ring 3 thread (#324) switched out in user mode
            // has all its state here and in its directory: any CPU may
            // resume it. Inside a syscall (a kernel frame on its entry
            // stack, kernel code that may hold this CPU's data) it stays.
            // One that asked for a CPU 0 service waits for CPU 0.
            if (prev->migratable)
                prev->cpu_affinity = prev->wants_cpu0 ? (int8_t)0 : user_context(prev) ? (int8_t)-1 : (int8_t)cpu;
        }
        // Still on prev's stack until the stub switches: FinishSwitch() lets
        // other CPUs have it (and reaps or stops it) once we are off it.
        if (prev->state == TASK_RUNNING && !prev->kill_pending && !prev->suspend_pending) {
            // Its slice is spent: the turn goes to less important threads
            // once, even if a more important one (a CPU 0 service woken by
            // the tick) takes the CPU first (#326)
            prev->slice_spent = prev->time_slice == 0 && prev != smp::g_cpus[cpu].idle;
            AddToReadyQueue(prev);
        }
        smp::g_cpus[cpu].release = prev;
    }
    auto& counters = cpu_counters[cpu];
    ++counters.switches;
    if (next != smp::g_cpus[cpu].idle) {
        ++counters.runs;
        if (next->last_cpu != cpu) ++counters.migrations_in;
    }
    current_task[cpu] = next;
    NoteRunLocked(next, cpu);
    smp::SetEntryThread(next);
    next->state = TASK_RUNNING;
    next->on_cpu = 1;
    TakeTurnLocked(next, cpu);
    smp::SyncTlb(smp::g_cpus[cpu]);
    PrepareSpace(cpu, next);
    LoadFpu(next);
    return RestoreContextToInterrupt(next);
}

void Scheduler::NoteRunLocked(Thread* t, uint32_t cpu) {
    // #324's invariant: a migratable thread resumed inside a syscall (a
    // kernel context) is on the CPU it was switched out on
    KASSERT(!t->migratable || user_context(t) || !t->has_run || t->last_cpu == cpu);
    if (t->has_run && t->last_cpu != cpu && t->migrations != 0xFFFFu) ++t->migrations;
    if (cpu < 16) t->cpu_mask |= (uint16_t)(1u << cpu);
    t->has_run = true;
    t->last_cpu = (uint8_t)cpu;
    // Pinned while it runs: uaccess, the syscall frame checks and the
    // entry stack in this CPU's TSS all expect the CPU it is on
    if (t->migratable) t->cpu_affinity = (int8_t)cpu;
    if (cpu == 0) t->wants_cpu0 = false;
}

bool Scheduler::StartReaper() {
    // Bootstrap before exposing any user task to the shell.
    if (reaper_tid) return true;
    // Frees stacks and address spaces; FinishSwitch on any CPU queues them.
    // Stays on CPU 0 (checked in #322): a program's teardown calls the
    // window manager, audio and the network stack (ping, DNS, TCP
    // mailboxes), all CPU 0 services.
    auto* task = CreateTask((void*)&Scheduler::ReaperEntry, 16384, PRIORITY_HIGH,
                            "process-reaper", nullptr, affinity::kCpu0, false);
    if (!task) return false;
    bool wake = false;
    const auto flags = Lock();
    reaper_tid = task->task_id;
    AddToReadyQueue(task);
    wake = smp::CurrentCpu() != 0;
    Unlock(flags);
    if (wake) smp::SendWake(0);
    return true;
}

void Scheduler::ReaperEntry() { g_scheduler->RunReaper(); }

void Scheduler::RunReaper() {
    for (;;) {
        ReapZombies();
        const auto flags = Lock();
        if (zombie_tasks) { Unlock(flags); continue; }
        // Checking the queue and arming sleep are one locked operation.
        GetCurrentTask()->state = TASK_BLOCKED;
        UnlockKeepIrqOff();
        RaiseSwitch();
        irq_restore(flags);
    }
}

bool Scheduler::QueueZombie(Thread* task) {
    // Scheduler lock is held, and the task is no longer on its own stack.
    task->next = zombie_tasks;
    zombie_tasks = task;
    auto* reaper = reaper_tid ? FindTask(reaper_tid) : nullptr;
    if (!reaper || reaper->state != TASK_BLOCKED) return false;
    AddToReadyQueue(reaper);
    return true;
}

void Scheduler::FinishSwitch() {
    smp::PerCpu& c = smp::This();
    Thread* t = c.release;
    if (!t) return;
    c.release = nullptr;
    uint32_t f = Lock();
    if (t->kill_pending && t->state != TASK_TERMINATED) {
        RemoveFromReadyQueues(t);
        RemoveFromSleeping(t);
        t->state = TASK_TERMINATED;
        NoteEndLocked(t);
    } else if (t->suspend_pending) {
        t->suspend_pending = 0;
        if (t->state != TASK_TERMINATED) {
            if (user_context(t)) {
                // A request made while running must not detach a kernel
                // wait dependency established before the CPU switched.
                if (t->state != TASK_BLOCKED) StopUserLocked(t);
            } else {
                RemoveFromReadyQueues(t);
                RemoveFromSleeping(t);
                t->state = TASK_SUSPENDED;
            }
        }
    }
    const bool wake_reaper = t->state == TASK_TERMINATED && QueueZombie(t);
    t->on_cpu = 0;
    // Now that others may take it: tell the CPU that should, so it does not
    // wait for its next tick (a thread moving to CPU 0 for a kernel service,
    // or a free thread placed on another CPU).
    int32_t wake = -1;
    if (t->state == TASK_READY) {
        const uint32_t cpu = c.index;
        if (t->cpu_affinity >= 0 && (uint32_t)t->cpu_affinity != cpu) {
            wake = t->cpu_affinity;
            ++cpu_counters[cpu].affinity_moves;
        } else if (t->cpu_affinity < 0 && smp::OnlineCount() > 1) {
            // Preempted at the end of its slice (no place yet): it stays
            // here unless another CPU is less loaded (#323). One woken while
            // still on this stack was placed then, but its CPU could not
            // take it yet: tell it again.
            if (t->placed_cpu < 0) {
                t->placed_cpu = (int8_t)PlaceLocked(t, nullptr, PlaceFor::kRequeue);
                if (t->placed_cpu >= 0 && (uint32_t)t->placed_cpu != cpu) {
                    ++cpu_counters[cpu].handovers;
                    ++cpu_counters[t->placed_cpu].placed;
                }
            }
            if (t->placed_cpu >= 0 && (uint32_t)t->placed_cpu != cpu && WouldTake((uint32_t)t->placed_cpu, t))
                wake = t->placed_cpu;
        }
    }
    Unlock(f);
    if (wake >= 0) smp::SendWake((uint32_t)wake);
    if (wake_reaper && wake != 0) smp::SendWake(0);
}

bool Scheduler::CanSwitchNow() const {
    const uint32_t cpu = smp::CurrentCpu();
    return scheduling_enabled && current_task[cpu] && smp::g_cpus[cpu].irq_depth == 0;
}

void Scheduler::RaiseSwitch() {
    asm volatile("int %0" :: "i"(kos::arch::x86::hardware::interrupts::kYieldVector) : "memory");
}

// Timer tick on `cpu` (lock held): account the time and preempt if due.
uint32_t Scheduler::Preempt(uint32_t cpu, uint32_t esp) {
    Thread* cur = current_task[cpu];
    if (!cur) return esp;
    smp::PerCpu& c = smp::g_cpus[cpu];

    cur->total_runtime++;
    if (cur->time_slice > 0) cur->time_slice--;
    if (cur == c.idle) c.idle_ticks++; else c.busy_ticks++;
    if (cur->background) c.background_ticks++;
    bg_budget.OnTick(current_tick, cur->background);
    smp::SyncTlb(c);

    // Only switch when the timer is the sole interrupt in progress; a nested
    // IRQ frame cannot be resumed from another thread.
    if (c.irq_depth > 1) return esp;

    Thread* candidate = PeekHighestPriorityTask(cur, cpu);
    if (!candidate) return esp;

    const bool must_leave = cur->kill_pending || cur->suspend_pending || !CanRunOn(cur, cpu) ||
                            LeaveForOtherCpu(cur, cpu) ||
                            (cur->background && bg_budget.Over(smp::OnlineCount(), RunningBackground()));
    const bool higher = (int)candidate->priority < (int)cur->priority;
    if (!must_leave && !higher && cur->time_slice > 0) return esp;

    // Slice expired (or a more important task woke up): hand the CPU to the
    // best task other than the current one so lower priorities never starve.
    RemoveFromReadyQueues(candidate);
    return SwitchTo(candidate, esp, cpu);
}

uint32_t Scheduler::OnTimerTick(uint32_t esp) {
    current_tick++;
    if (!scheduling_enabled) return esp;
    uint32_t f = Lock();
    // Before this tick's wake-ups: threads due now are not yet waiting
    SampleReadyLocked(smp::CurrentCpu());
    ProcessSleepingTasks();
    esp = Preempt(smp::CurrentCpu(), esp);
    Unlock(f);
    return esp;
}

uint32_t Scheduler::OnCpuTimerTick(uint32_t esp) {
    if (!scheduling_enabled) return esp;
    uint32_t f = Lock();
    SampleReadyLocked(smp::CurrentCpu());
    esp = Preempt(smp::CurrentCpu(), esp);
    Unlock(f);
    return esp;
}

// Another CPU asked this one to look at the ready queues: switch now if the
// thread it runs is the idle thread, must leave, or is less important than
// the waiting one. Equal priorities wait for the end of the slice.
uint32_t Scheduler::OnWakeIpi(uint32_t esp) {
    if (!scheduling_enabled) return esp;
    const uint32_t cpu = smp::CurrentCpu();
    uint32_t f = Lock();
    Thread* cur = current_task[cpu];
    smp::PerCpu& c = smp::g_cpus[cpu];
    ++cpu_counters[cpu].ipi_received;
    if (cur && c.irq_depth <= 1) {
        Thread* next = PeekHighestPriorityTask(cur, cpu);
        if (next && (cur == c.idle || cur->kill_pending || cur->suspend_pending || (int)next->priority < (int)cur->priority ||
                     (cur->background && bg_budget.Over(smp::OnlineCount(), RunningBackground())) ||
                     !CanRunOn(cur, cpu) || LeaveForOtherCpu(cur, cpu))) {
            RemoveFromReadyQueues(next);
            esp = SwitchTo(next, esp, cpu);
        }
    }
    Unlock(f);
    return esp;
}

uint32_t Scheduler::OnYieldInterrupt(uint32_t esp) {
    const uint32_t cpu = smp::CurrentCpu();
    uint32_t f = Lock();
    Thread* cur = current_task[cpu];
    if (!cur) { Unlock(f); return esp; }
    ProcessSleepingTasks();

    Thread* next = PeekHighestPriorityTask(cur, cpu);
    if (next) {
        RemoveFromReadyQueues(next);
        esp = SwitchTo(next, esp, cpu);
        Unlock(f);
        return esp;
    }

    // Nobody else can run. A task that wanted to wait just keeps going;
    // its caller loops on its condition anyway.
    switch (cur->state) {
        case TASK_SLEEPING: RemoveFromSleeping(cur); break;
        case TASK_READY:    RemoveFromReadyQueues(cur); break;   // woken up already
        case TASK_TERMINATED: {
            // Nothing else can run: wait here (on the dead task's stack) for
            // a wake-up. With no current task the timer only keeps time.
            current_task[cpu] = nullptr;
            smp::SetEntryThread(nullptr);
            // Off its program's memory: that may be freed once it is reaped
            kos::memory::AddressSpace::Activate(0);
            for (;;) {
                UnlockKeepIrqOff();
                asm volatile("sti; hlt; cli" ::: "memory");
                Lock();
                ProcessSleepingTasks();
                Thread* n = PeekHighestPriorityTask(nullptr, cpu);
                if (n) {
                    RemoveFromReadyQueues(n);
                    current_task[cpu] = n;
                    NoteRunLocked(n, cpu);
                    smp::SetEntryThread(n);
                    n->state = TASK_RUNNING;
                    n->on_cpu = 1;
                    TakeTurnLocked(n, cpu);
                    smp::SyncTlb(smp::g_cpus[cpu]);
                    PrepareSpace(cpu, n);
                    LoadFpu(n);
                    smp::g_cpus[cpu].release = cur;    // reaped once off its stack
                    esp = RestoreContextToInterrupt(n);
                    Unlock(f);
                    return esp;
                }
            }
        }
        default: break;
    }
    cur->state = TASK_RUNNING;
    Unlock(f);
    return esp;
}

bool Scheduler::IsCurrentUserFrame(uint32_t esp) const {
    // Both entry paths use interrupt gates and must still have IRQs off.
    uint32_t flags, cr3;
    asm volatile("pushfl; popl %0; mov %%cr3, %1" : "=r"(flags), "=r"(cr3) :: "memory");
    if ((flags & 0x200u) || !smp::g_percpu_ready ||
        !scheduling_enabled || smp::This().irq_depth != 0) return false;
    const auto cpu = smp::CurrentCpu();
    const auto* task = current_task[cpu];
    if (!task || task->cpu_affinity != (int32_t)cpu || task->state != TASK_RUNNING || !task->page_dir ||
        task->page_dir != (cr3 & 0xFFFFF000u) || !user_context(task) ||
        !task->EntryStackTop() || esp != task->EntryStackTop() - sizeof(intr::UserInterruptFrame))
        return false;
    const auto& frame = *reinterpret_cast<const intr::UserInterruptFrame*>(esp);
    return (frame.base.cs & 0xFFFFu) == tss::kUserCode && (frame.ss & 0xFFFFu) == tss::kUserData;
}

uint32_t Scheduler::OnUserFault(uint32_t esp, uint32_t vector, uint32_t error, uint32_t address) {
    if (!IsCurrentUserFrame(esp)) return 0;
    const auto& frame = *reinterpret_cast<const intr::InterruptFrame*>(esp);
    Lock();
    Thread* task = GetCurrentTask();
    for (auto& item : user_completions) {
        if (item.child != task->task_id) continue;
        item.fault = {vector, error, frame.eip, address};
        item.faulted = true;
        break;
    }
    task->state = TASK_TERMINATED;
    NoteEndLocked(task);
    // Keep IRQs masked until the current frame has been replaced. The
    // normal switch defers retirement until execution is on the new stack.
    UnlockKeepIrqOff();
    return OnYieldInterrupt(esp);
}

uint32_t Scheduler::OnUserCpu0Syscall(uint32_t esp) {
    const auto cpu = smp::CurrentCpu();
    if (cpu == 0 || !IsCurrentUserFrame(esp)) return 0;
    const auto flags = Lock();
    Thread* cur = current_task[cpu];
    // Another CPU always has its idle thread to run meanwhile
    Thread* next = cur && cur->migratable ? PeekHighestPriorityTask(cur, cpu) : nullptr;
    if (!next) { Unlock(flags); return 0; }
    cur->wants_cpu0 = true;
    RemoveFromReadyQueues(next);
    // Still RUNNING: SwitchTo queues it pinned to CPU 0 (user context, all
    // its state in the frame), FinishSwitch wakes CPU 0 and counts it in
    // affinity_moves
    const auto resume = SwitchTo(next, esp, cpu);
    Unlock(flags);
    return resume;
}

uint32_t Scheduler::OnUserSleep(uint32_t esp, uint32_t ticks) {
    if (!ticks || ticks > KOS_USER_SLEEP_MAX || !IsCurrentUserFrame(esp)) return 0;
    const auto cpu = smp::CurrentCpu();
    const auto flags = Lock();
    Thread* cur = current_task[cpu];
    ProcessSleepingTasks();
    Thread* next = cur ? PeekHighestPriorityTask(cur, cpu) : nullptr;
    if (!next) { Unlock(flags); return 0; }
    cur->state = TASK_SLEEPING;
    cur->sleep_until = current_tick + ticks;
    cur->next = sleeping_tasks;
    sleeping_tasks = cur;
    RemoveFromReadyQueues(next);
    const auto resume = SwitchTo(next, esp, cpu);
    Unlock(flags);
    return resume;
}

uint32_t Scheduler::OnUserExit(uint32_t esp, uint8_t code) {
    if (!IsCurrentUserFrame(esp)) return 0;
    Lock();
    Thread* task = GetCurrentTask();
    for (auto& item : user_completions) {
        if (item.child != task->task_id) continue;
        item.exit_code = code;
        item.exit_cpu = static_cast<uint8_t>(smp::CurrentCpu());
        item.exit_ticks = task->GetTotalRuntime();
        item.exit_migrations = task->migrations;
        item.exit_cpu_mask = task->cpu_mask;
        item.exited = true;
        break;
    }
    task->state = TASK_TERMINATED;
    NoteEndLocked(task);
    UnlockKeepIrqOff();
    return OnYieldInterrupt(esp);
}

bool Scheduler::TakeUserExit(uint32_t child, uint8_t& code, char* output,
                            uint32_t capacity, uint32_t& written, uint8_t* cpu, uint32_t* ticks,
                            uint32_t* migrations, uint32_t* cpu_mask) {
    if (!child) return false;
    const auto flags = Lock();
    const auto* parent = GetCurrentTask();
    bool found = false;
    for (auto& item : user_completions) {
        if (!parent || item.child != child || item.parent != parent->task_id ||
            !item.exited || !item.reaped || item.cancelled) continue;
        if (item.output_size > capacity || (item.output_size && !output)) break;
        code = item.exit_code;
        if (cpu) *cpu = item.exit_cpu;
        if (ticks) *ticks = item.exit_ticks;
        if (migrations) *migrations = item.exit_migrations;
        if (cpu_mask) *cpu_mask = item.exit_cpu_mask;
        written = item.output_size;
        for (uint32_t i = 0; i < written; ++i) output[i] = item.output[i];
        kos_account_wipe(&item.account_request,sizeof(item.account_request)); kos_account_wipe(item.input,sizeof(item.input)); item = {};
        found = true;
        break;
    }
    Unlock(flags);
    return found;
}

ChildWait Scheduler::WaitUser(uint32_t child, uint32_t timeout_ticks, char* output,
                             uint32_t capacity, ChildStatus& status, UserOutputSink sink, void* sink_ctx,
                             kos_user_exec_request_t* exec_request,
                             void (*compute)(Scheduler&, uint32_t),
                             kos_account_request_t* account_request) {
    if (!child || timeout_ticks > 0x7FFFFFFFu || !CanSwitchNow())
        return ChildWait::InvalidContext;
    const auto deadline = GetCurrentTick() + timeout_ticks;
    for (;;) {
        const auto flags = Lock();
        auto* parent = GetCurrentTask();
        if (!parent || user_context(parent)) { Unlock(flags); return ChildWait::InvalidContext; }
        parent->wait_user_child = 0;
        UserCompletion* found = nullptr;
        for (auto& item : user_completions)
            if (item.child == child && item.parent == parent->task_id) { found = &item; break; }
        if (!found) { Unlock(flags); return ChildWait::NotChild; }
        if (found->context.stream_stdout != bool(sink)) {
            Unlock(flags);
            return ChildWait::InvalidContext;
        }
        if (!found->reaped && (int32_t)(current_tick - deadline) >= 0) {
            Unlock(flags);
            return ChildWait::TimedOut;
        }
        if (sink && found->output_size) {
            // Copy at most one fixed-size batch, then let the parent render it
            // outside the scheduler lock. The child may refill the queue.
            char chunk[kUserConsoleCapacity];
            const uint32_t n = found->output_size;
            for (uint32_t i = 0; i < n; ++i) chunk[i] = found->output[i];
            found->output_size = 0;
            Unlock(flags);
            if (!sink(sink_ctx, chunk, n)) return ChildWait::OutputClosed;
            continue;
        }
        if (compute && (found->gpu_compute_state == 1 || found->web_render_request) && !found->reaped &&
            !found->cancelled && !found->faulted && !found->exited) {
            // Keep the terminal cancellation route bound to the exact child
            // while its parent runs the bounded broker outside the lock.
            parent->wait_user_child = child;
            Unlock(flags);
            compute(*this, child);
            continue;
        }
        if (found->reaped) {
            ChildStatus answer{};
            answer.end_tick = found->end_tick;
            ChildWait result;
            if (found->cancelled) {
                result = ChildWait::Cancelled;
            } else if (found->faulted) {
                result = ChildWait::Faulted;
                answer.code = found->fault.vector;
            } else {
                if (found->output_size > capacity || (found->output_size && !output)) {
                    Unlock(flags);
                    return ChildWait::BufferTooSmall;
                }
                result = ChildWait::Exited;
                answer.code = found->exit_code;
                answer.cpu_admin_requested = found->cpu_admin_requested && answer.code == 0;
                answer.cpu = found->exit_cpu;
                answer.written = found->output_size;
                for (uint32_t i = 0; i < answer.written; ++i) output[i] = found->output[i];
            }
            if (exec_request) {
                *exec_request = {};
                if (result == ChildWait::Exited && answer.code == 0 &&
                    found->context.grant_exec_request)
                    *exec_request = found->exec_request;
            }
            if (account_request && result == ChildWait::Exited && answer.code == 0 &&
                found->context.account_admin_op && found->account_requested)
                *account_request = found->account_request;
            kos_account_wipe(&found->account_request,sizeof(found->account_request));
            kos_account_wipe(found->input,sizeof(found->input));
            *found = {};
            status = answer;
            Unlock(flags);
            return result;
        }
        parent->wait_user_child = child;
        parent->state = TASK_SLEEPING;
        // For a stream poll on the next tick to avoid scheduling or
        // rendering work in the child syscall/interrupt path.
        parent->sleep_until = sink ? current_tick + 1u : deadline;
        parent->next = sleeping_tasks;
        sleeping_tasks = parent;
        UnlockKeepIrqOff();
        RaiseSwitch();
        irq_restore(flags);
    }
}

// Mailbox stored in the scheduler-owned completion record. Only the exact
// verified invocation can submit once; no guest pointer crosses this boundary.
// The parent takes a stable value and runs the device operation outside both
// the scheduler lock and the syscall. Cancellation/reaping discards results.
int32_t Scheduler::SubmitGpuCompute(const kos_gpu_compute_request_t& req) {
    const auto flags=Lock();
    const auto* actor=GetCurrentTask();
    int32_t result=KOS_SC_E_ACCESS;
    if(actor&&user_context(actor)) for(auto& item:user_completions) {
        if(item.child!=actor->task_id || item.reaped || item.exited || item.faulted || item.cancelled)continue;
        if(kos_gpu_compute_matches(&item.context.gpu_compute,&req)) {
            if(item.gpu_compute_state==0){item.gpu_compute_state=1;result=KOS_SC_OK;}
            else result=KOS_SC_E_ACCESS;
        }
        break;
    }
    Unlock(flags);return result;
}
int32_t Scheduler::PollGpuCompute(kos_gpu_compute_reply_t& reply) {
    const auto flags=Lock();const auto* actor=GetCurrentTask();
    int32_t result=KOS_SC_E_ACCESS;
    if(actor&&user_context(actor))for(auto& item:user_completions) {
        if(item.child!=actor->task_id||item.reaped||item.exited||item.faulted||item.cancelled)continue;
        if(kos_gpu_compute_valid(&item.context.gpu_compute)) {
            if(item.gpu_compute_state==1||item.gpu_compute_state==2)result=KOS_SC_E_AGAIN;
            else if(item.gpu_compute_state==3){reply=item.gpu_compute_reply;item.gpu_compute_state=4;result=KOS_SC_OK;}
        }
        break;
    }
    Unlock(flags);return result;
}
bool Scheduler::TakeGpuCompute(uint32_t child,kos_gpu_compute_request_t& req) {
    const auto flags=Lock();const auto* parent=GetCurrentTask();bool ok=false;
    if(parent&&!user_context(parent))for(auto& item:user_completions) {
        if(item.child!=child||item.parent!=parent->task_id||item.reaped||item.exited||
           item.faulted||item.cancelled||item.gpu_compute_state!=1)continue;
        if(kos_gpu_compute_valid(&item.context.gpu_compute)){req=item.context.gpu_compute;item.gpu_compute_state=2;ok=true;}
        break;
    }
    Unlock(flags);return ok;
}
bool Scheduler::GpuComputeAlive(uint32_t child) {
    const auto flags=Lock();const auto* parent=GetCurrentTask();bool ok=false;
    if(parent&&!user_context(parent))for(auto& item:user_completions)
        if(item.child==child&&item.parent==parent->task_id&&item.gpu_compute_state==2&&
           !item.reaped&&!item.exited&&!item.faulted&&!item.cancelled){ok=true;break;}
    Unlock(flags);return ok;
}
void Scheduler::CompleteGpuCompute(uint32_t child,const kos_gpu_compute_reply_t& reply) {
    const auto flags=Lock();const auto* parent=GetCurrentTask();
    if(parent&&!user_context(parent))for(auto& item:user_completions)
        if(item.child==child&&item.parent==parent->task_id&&item.gpu_compute_state==2&&
           !item.reaped&&!item.exited&&!item.faulted&&!item.cancelled) {
            item.gpu_compute_reply=reply;item.gpu_compute_state=3;break;
        }
    Unlock(flags);
}

bool Scheduler::ConsumeCpuRecordGrant(uint32_t seconds) {
    const auto flags = Lock();
    const auto* actor = GetCurrentTask();
    bool allowed = false;
    if (actor && user_context(actor)) {
        for (auto& item : user_completions) {
            if (item.child != actor->task_id || item.reaped || item.exited || item.faulted || item.cancelled) continue;
            if (item.context.uid == 0 && item.context.grant_cpu_record && item.context.cpu_record_seconds == seconds) {
                allowed = true;
                item.context.grant_cpu_record = false;
            }
            break;
        }
    }
    Unlock(flags);
    return allowed;
}

bool Scheduler::ConsumeCursorGrant(uint32_t operation) {
    const auto flags=Lock();
    const auto* actor=GetCurrentTask();
    bool allowed=false;
    if (actor && user_context(actor) && kos_cursor_mutation(operation)) {
        for (auto& item:user_completions) {
            if (item.child!=actor->task_id || item.reaped || item.exited || item.faulted || item.cancelled) continue;
            if (item.context.uid==0 && item.context.cursor_change==operation &&
                item.context.terminal>=0 && item.context.terminal_window && !item.context.web_document) {
                item.context.cursor_change=0;
                allowed=true;
            }
            break;
        }
    }
    Unlock(flags);
    return allowed;
}
uint32_t Scheduler::ConsumeMouseGrant(kos_mouse_request_t request) {
    const auto flags=Lock();
    const auto* actor=GetCurrentTask();
    uint32_t epoch=0;
    if (actor && user_context(actor) && kos_mouse_mutation(request)) {
        for (auto& item:user_completions) {
            if (item.child!=actor->task_id || item.reaped || item.exited || item.faulted || item.cancelled) continue;
            auto& c=item.context;
            if (c.uid==0 && c.mouse_epoch && c.terminal>=0 && c.terminal_window && !c.web_document &&
                c.mouse_request.op==request.op && c.mouse_request.w==request.w && c.mouse_request.h==request.h) {
                epoch=c.mouse_epoch;c.mouse_epoch=0;c.mouse_request={};
            }
            break;
        }
    }
    Unlock(flags);
    return epoch;
}
bool Scheduler::SubmitCpuAdminGrant() {
    const auto flags=Lock();
    const auto* actor=GetCurrentTask();
    bool allowed=false;
    if (actor && user_context(actor)) for (auto& item:user_completions) {
        if (item.child!=actor->task_id || item.reaped || item.exited || item.faulted || item.cancelled) continue;
        const auto& c=item.context;
        if (c.cpu_admin.op && c.uid!=0xffffffffu && !item.cpu_admin_requested &&
            (!kos_cpu_admin_mutates(c.cpu_admin.op) || c.uid==0)) {
            item.cpu_admin_requested=true;
            allowed=true;
        }
        break;
    }
    Unlock(flags);
    return allowed;
}

int32_t Scheduler::CpuLoadStep(uint32_t report) {
    if (report>1) return KOS_SC_E_ARGUMENT;
    const auto flags=Lock();
    const auto* actor=GetCurrentTask();
    int32_t result=KOS_SC_E_ACCESS;
    if (actor && user_context(actor)) for (auto& item:user_completions) {
        if (item.child!=actor->task_id || !item.context.load_duration || item.cancelled || item.faulted || item.exited) continue;
        const auto& c=item.context;
        if (report && c.load_background) telemetry::AddBackgroundWork(1);
        result=kos_cpuload_step(current_tick,c.load_start,c.load_duration,c.load_burst);
        break;
    }
    Unlock(flags);
    return result;
}

uint32_t Scheduler::RetireCpuLoads(bool expired_only,uint32_t uid) {
    uint32_t count=0,wake_mask=0;
    const auto flags=Lock();
    for (auto& item:user_completions) {
        const auto& c=item.context;
        if (!item.child || !c.load_duration || item.reaped || item.exited || item.faulted || item.cancelled) continue;
        if (expired_only ? (uint32_t)(current_tick-c.load_start)<c.load_duration : c.uid!=uid) continue;
        auto* task=FindTask(item.child);
        if (!task || !user_context(task) || task->state==TASK_TERMINATED) continue;
        item.cancelled=true;
        int32_t cpu=RetireOtherLocked(task);
        if (cpu>=0 && (uint32_t)cpu<smp::kMaxCpus) wake_mask|=1u<<cpu;
        ++count;
    }
    Unlock(flags);
    for (uint32_t cpu=0;cpu<smp::kMaxCpus;++cpu) if (wake_mask&(1u<<cpu)) smp::SendWake(cpu);
    return count;
}
uint32_t Scheduler::CancelCpuLoads(uint32_t uid) { return RetireCpuLoads(false,uid); }
void Scheduler::ExpireCpuLoads() { (void)RetireCpuLoads(true,0); }

bool Scheduler::CanRequestUserExec() {
    const auto flags = Lock();
    const auto* task = GetCurrentTask();
    bool allowed = false;
    for (const auto& item : user_completions)
        if (task && user_context(task) && item.child == task->task_id &&
            item.context.grant_exec_request && !item.exited && !item.cancelled) {
            allowed = true;
            break;
        }
    Unlock(flags);
    return allowed;
}

int32_t Scheduler::SubmitUserExec(const kos_user_exec_request_t& request) {
    const char* argv[KOS_SC_EXEC_MAX_ARGS];
    if (!kos::lib::user_exec::Decode(request, argv)) return KOS_SC_E_ARGUMENT;
    const auto flags = Lock();
    const auto* task = GetCurrentTask();
    int32_t result = KOS_SC_E_ACCESS;
    for (auto& item : user_completions) {
        if (!task || !user_context(task) || item.child != task->task_id ||
            !item.context.grant_exec_request || item.exited || item.cancelled) continue;
        // Only the creating kernel thread can collect the request when this
        // process exits successfully. Cancellation, faults and reaping discard it.
        if (item.exec_request.argc) result = KOS_SC_E_EXISTS;
        else { item.exec_request = request; result = KOS_SC_OK; }
        break;
    }
    Unlock(flags);
    return result;
}

bool Scheduler::RouteUserKey(int32_t terminal, uint32_t window, uint8_t key) {
    const auto flags = Lock();
    bool claimed = false;
    int32_t wake_cpu = -1;
    for (auto& item : user_completions) {
        if (!item.child || (!item.context.grant_stdin && !(key == 3 && item.context.grant_cancel)) ||
            item.exited || item.faulted ||
            item.cancelled || item.reaped || item.context.terminal != terminal ||
            item.context.terminal_window != window) continue;
        // Ambiguous foreground claims never deliver input to a second child.
        auto* parent = FindTask(item.parent);
        if (!parent || (parent->wait_user_child != item.child && !item.context.account_admin_op)) continue;
        if (key == 3) {                 // Ctrl+C in its terminal stops the program
            auto* task = FindTask(item.child);
            if (task && user_context(task) && task->state != TASK_TERMINATED) {
                item.cancelled = true;
                wake_cpu = RetireOtherLocked(task);
            }
            claimed = true;
            break;
        }
        if (key == '\r') key = '\n';
        const bool panel_key = item.context.grant_top_panel &&
            (key == KOS_KEY_ESC || (key >= uint8_t(KOS_KEY_F1) && key <= uint8_t(KOS_KEY_F10)) ||
             (key >= uint8_t(KOS_KEY_PAGEUP) && key <= uint8_t(KOS_KEY_END)));
        const bool mq_escape = (item.context.grant_mq_escape || item.context.account_admin_op) && key == KOS_KEY_ESC;
        if ((mq_escape || panel_key || key == '\n' || key == '\b' || key == '\t' || (key >= 32 && key <= 126)) &&
            item.input_size < sizeof(item.input)) {
            item.input[(item.input_head + item.input_size) % sizeof(item.input)] = key;
            ++item.input_size;
        }
        claimed = true;
        break;
    }
    Unlock(flags);
    if (wake_cpu >= 0) smp::SendWake(static_cast<uint32_t>(wake_cpu));
    return claimed;
}

int32_t Scheduler::ReadUserConsole() {
    const auto flags = Lock();
    const auto* task = GetCurrentTask();
    int32_t result = KOS_SC_E_HANDLE;
    for (auto& item : user_completions) {
        if (!task || !user_context(task) || item.child != task->task_id || !item.context.grant_stdin)
            continue;
        result = KOS_SC_E_AGAIN;
        if (item.input_size) {
            result = item.input[item.input_head];
            item.input[item.input_head] = 0;
            item.input_head = (item.input_head + 1u) % sizeof(item.input);
            --item.input_size;
        }
        break;
    }
    Unlock(flags);
    return result;
}

bool Scheduler::GetUserBuildTarget(char (&target)[KOS_SC_CWD_CAPACITY], uint32_t& uid) {
    const auto flags = Lock();
    const auto* task = GetCurrentTask();
    bool granted = false;
    for (const auto& item : user_completions) {
        if (!task || !user_context(task) || item.child != task->task_id || !item.context.build_target[0])
            continue;
        uid = item.context.uid;
        for (uint32_t i = 0; i < sizeof(target); ++i) {
            target[i] = item.context.build_target[i];
            if (!target[i]) break;
        }
        granted = true;
        break;
    }
    Unlock(flags);
    return granted;
}

#if defined(KOS_RING3_TCP_TEST) || defined(KOS_RING3_DNS_TEST)
UserNetworkGrant Scheduler::GetUserNetworkGrant(uint32_t operation) {
#ifdef KOS_USER_TCP_LOCAL
    constexpr auto profile = UserTcpProfile::LocalApplication;
#elif defined(KOS_USER_TCP_E1000)
    constexpr auto profile = UserTcpProfile::PrivateServerApplication;
#elif defined(KOS_USER_PORTCHECK)
    constexpr auto profile = UserTcpProfile::PortcheckApplication;
#elif defined(KOS_USER_NET_PRIVATE)
    constexpr auto profile = UserTcpProfile::PrivateCombinedApplication;
#elif defined(KOS_USER_TCP_CLIENT)
    constexpr auto profile = UserTcpProfile::PrivateClientApplication;
#elif defined(KOS_RING3_LOOPBACK_PAIR_TEST)
    constexpr auto profile = UserTcpProfile::LocalPair;
#elif defined(KOS_RING3_PASSIVE_TEST)
    constexpr auto profile = UserTcpProfile::PassiveFixture;
#elif defined(KOS_RING3_TCP_TEST)
    constexpr auto profile = UserTcpProfile::OutgoingFixture;
#else
    constexpr auto profile = UserTcpProfile::Disabled;
#endif
    const auto flags = Lock();
    const auto* task = GetCurrentTask();
    UserNetworkGrant grant{};
    if (task && user_context(task)) {
        for (const auto& item : user_completions) {
            if (item.child != task->task_id) continue;
#ifdef KOS_RING3_TCP_TEST
            const auto peer = item.context.tcp_fixture_peer;
#else
            constexpr uint8_t peer = 0xff;
#endif
#ifdef KOS_RING3_DNS_TEST
            const bool dns = item.context.grant_dns_fixture;
#else
            constexpr bool dns = false;
#endif
            const bool live = !item.cancelled && !item.faulted && !item.exited && !item.reaped;
            grant = AuthorizeUserNetworkOp(operation, task->task_id, item.context.uid,
                                          live, dns, profile, peer);
            if (grant.owner) {
                for (unsigned i = 0; i < 3; ++i) grant.servers[i] = item.context.ipinfo_servers[i];
            }
            break;
        }
    }
    Unlock(flags);
    return grant;
}
#endif

bool Scheduler::CanReadUserMacStatus() {
    const auto flags = Lock();
    const auto* task = GetCurrentTask();
    bool granted = false;
    if (task && user_context(task)) {
        for (const auto& item : user_completions) {
            if (item.child != task->task_id) continue;
            granted = item.context.grant_mac_status && !item.cancelled && !item.faulted;
            break;
        }
    }
    Unlock(flags);
    return granted;
}

bool Scheduler::ReadUserIpinfo(kos_ipinfo_t* out) {
    const auto flags = Lock();
    const auto* task = GetCurrentTask();
    bool granted = false;
    if (out && task && user_context(task)) {
        for (const auto& item : user_completions) {
            if (item.child != task->task_id) continue;
            granted = item.context.ipinfo && !item.cancelled && !item.faulted;
            if (granted) {
                const auto* from = reinterpret_cast<const uint8_t*>(item.context.ipinfo);
                auto* to = reinterpret_cast<uint8_t*>(out);
                for (uint32_t i = 0; i < sizeof(kos_ipinfo_t); ++i) to[i] = from[i];
            }
            break;
        }
    }
    Unlock(flags);
    return granted;
}

bool Scheduler::ReadUserGpuReport(kos_gpu_report_t* out) {
    const auto flags = Lock();
    const auto* task = GetCurrentTask();
    bool granted = false;
    if (out && task && user_context(task)) {
        for (const auto& item : user_completions) {
            if (item.child != task->task_id) continue;
            granted = item.context.gpu_report && !item.cancelled && !item.faulted && !item.reaped && !item.exited;
            if (granted) {
                const auto* from = reinterpret_cast<const uint8_t*>(item.context.gpu_report);
                auto* to = reinterpret_cast<uint8_t*>(out);
                for (uint32_t i = 0; i < sizeof(kos_gpu_report_t); ++i) to[i] = from[i];
            }
            break;
        }
    }
    Unlock(flags);
    return granted;
}

uint32_t Scheduler::ClaimUserEcho(bool start, bool trace, uint32_t destination, uint32_t method, uint8_t& ttl, uint32_t& map) {
    const auto flags = Lock();
    const auto* task = GetCurrentTask();
    uint32_t owner = 0;
    for (auto& item : user_completions) {
        if (!task || !user_context(task) || item.child != task->task_id ||
            item.context.uid == 0xFFFFFFFFu || !item.console || item.cancelled || item.faulted) continue;
        if (!start) {
            if (item.context.grant_ping || item.context.grant_trace) owner = item.child;
            if (item.context.grant_trace) {
                map = item.context.trace_map;
                ttl = item.echo_started;
            }
        } else if (trace && item.context.grant_trace && item.context.trace_ip == destination) {
            if (method == KOS_USER_TRACE_RETRY) {
                if (item.echo_started == 1 && !item.trace_retried) {
                    item.trace_retried = true;
                    ttl = 1;
                    owner = item.child;
                }
            } else if (item.echo_started < KOS_USER_TRACE_MAX) {
                ttl = ++item.echo_started;
                owner = item.child;
            }
        } else if (!trace && item.context.grant_ping && item.echo_started < KOS_USER_PING_MAX) {
            ++item.echo_started;
            ttl = 64;
            owner = item.child;
        }
        break;
    }
    Unlock(flags);
    return owner;
}

int32_t Scheduler::SubmitAccountAdmin(const kos_account_request_t& request) {
    if(!kos_account_request_valid(&request))return KOS_SC_E_ARGUMENT;
    const auto flags=Lock();
    const auto* actor=GetCurrentTask();
    int32_t result=KOS_SC_E_ACCESS;
    if(actor&&user_context(actor))for(auto& item:user_completions){
        if(item.child!=actor->task_id||item.exited||item.cancelled||item.reaped||item.faulted)continue;
        const auto& c=item.context;
        if(c.account_admin_op==request.op&&c.grant_stdin&&c.mq_epoch&&!c.web_document&&!item.account_requested){
            bool match=true;
            for(uint32_t i=0;i<sizeof(request.name);++i)if(c.account_admin_name[i]!=request.name[i])match=false;
            if(match&&(c.uid==0||request.op==KOS_ACCOUNT_SU||request.op==KOS_ACCOUNT_LOGOUT||(request.op==KOS_ACCOUNT_PASSWD&&request.current[0]))) {
                item.account_request=request;item.account_requested=true;result=KOS_SC_OK;
            }
        }
        break;
    }
    Unlock(flags);return result;
}
// Only the trusted launching shell can retire its own live children of
// the authenticated session. Never use UID (root included) alone.
void Scheduler::RetireSessionChildren(uint32_t uid, uint32_t epoch) {
    if(!epoch)return;
    uint32_t wake_mask=0;
    const auto flags=Lock();
    const auto* parent=GetCurrentTask();
    if(parent&&!user_context(parent))for(auto& item:user_completions) {
        if(item.parent!=parent->task_id || item.context.uid!=uid ||
           item.context.session_epoch!=epoch || item.reaped || item.exited ||
           item.faulted || item.cancelled)continue;
        auto* task=FindTask(item.child);
        if(!task||!user_context(task)||task->state==TASK_TERMINATED)continue;
        item.cancelled=true;
        const int32_t cpu=RetireOtherLocked(task);
        if(cpu>=0&&(uint32_t)cpu<smp::kMaxCpus)wake_mask|=1u<<cpu;
    }
    Unlock(flags);
    for(uint32_t cpu=0;cpu<smp::kMaxCpus;++cpu)if(wake_mask&(1u<<cpu))smp::SendWake(cpu);
}
bool Scheduler::CanAdminReadFiles() {
    const auto flags = Lock();
    const auto* task = GetCurrentTask();
    bool granted = false;
    if (task && user_context(task)) {
        for (const auto& item : user_completions) {
            if (item.child != task->task_id) continue;
            granted = item.context.uid == 0 && item.context.grant_admin_file_read &&
                      !item.cancelled && !item.faulted;
            break;
        }
    }
    Unlock(flags);
    return granted;
}

bool Scheduler::GetCertGrant(uint8_t& grant, char (&name)[20]) {
    const auto flags = Lock();
    const auto* task = GetCurrentTask();
    bool found = false;
    if (task && user_context(task)) {
        for (const auto& item : user_completions) {
            if (item.child != task->task_id) continue;
            if (!item.cancelled && !item.faulted && item.context.uid == 0 && item.context.cert_grant) {
                grant = item.context.cert_grant;
                for (uint32_t i = 0; i < sizeof name; ++i) name[i] = item.context.cert_name[i];
                found = true;
            }
            break;
        }
    }
    Unlock(flags);
    return found;
}

bool Scheduler::IsCurrentWebRenderer() {
    const auto flags = Lock();
    const auto* task = GetCurrentTask();
    bool result = false;
    for (const auto& item : user_completions)
        if (task && user_context(task) && item.child == task->task_id) {
            result = item.context.web_document != 0;
            break;
        }
    Unlock(flags);
    return result;
}

int32_t Scheduler::SubmitWebRendererReply(const char* bytes, uint32_t count) {
    if (!bytes || count != KOS_WEB_RENDER_REPLY_BYTES) return KOS_SC_E_ARGUMENT;
    kos_web_render_reply_t reply{};
    auto* dst = reinterpret_cast<char*>(&reply);
    for (uint32_t i = 0; i < count; ++i) dst[i] = bytes[i];
    const auto flags = Lock();
    const auto* task = GetCurrentTask();
    int32_t result = KOS_SC_E_ACCESS;
    for (auto& item : user_completions) {
        if (!task || !user_context(task) || item.child != task->task_id ||
            !item.context.web_document || item.cancelled || item.faulted || item.reaped) continue;
        if (item.context.web_ipc) result = KOS_SC_E_ACCESS;   // the browser's renderers use the channel
        else if (item.output_size) result = KOS_SC_E_EXISTS;
        else if (!kos_web_render_reply_valid(&reply, item.context.web_document, item.context.web_origin))
            result = KOS_SC_E_ARGUMENT;
        else {
            for (uint32_t i = 0; i < count; ++i) item.output[i] = bytes[i];
            item.output_size = count;
            result = KOS_SC_OK;
        }
        break;
    }
    Unlock(flags);
    return result;
}

bool Scheduler::GetCurrentPipeSession(uint32_t& uid,uint32_t& epoch) {
    const auto flags=Lock();
    const auto* actor=GetCurrentTask();
    bool found=false;
    if(actor&&user_context(actor))for(const auto& item:user_completions){
        if(item.child!=actor->task_id||item.exited||item.cancelled||item.reaped||item.faulted)continue;
        uid=item.context.uid;epoch=item.context.pipe_epoch;found=epoch!=0;break;
    }
    Unlock(flags);return found;
}
bool Scheduler::GetCurrentMqSession(uint32_t& uid,uint32_t& epoch) {
    const auto flags=Lock();
    const auto* actor=GetCurrentTask();
    bool found=false;
    if(actor&&user_context(actor))for(const auto& item:user_completions){
        if(item.child!=actor->task_id||item.exited||item.cancelled||item.reaped||item.faulted)continue;
        uid=item.context.uid;epoch=item.context.mq_epoch;found=epoch!=0;break;
    }
    Unlock(flags);return found;
}
int32_t Scheduler::SendCurrentMq(const kos_mq_send_t& r) {
    if(!kos_mq_send_valid(&r))return KOS_SC_E_ARGUMENT;
    const auto flags=Lock();
    const auto* actor=GetCurrentTask();
    int32_t result=KOS_SC_E_ACCESS;
    if(actor&&user_context(actor))for(const auto& item:user_completions){
        if(item.child!=actor->task_id||item.exited||item.cancelled||item.reaped||item.faulted||!item.context.mq_epoch)continue;
        bool permitted=!r.receiver_pid;
        if(r.receiver_pid)for(const auto& peer:user_completions){
            if((peer.child|kIsolatedPidBit)!=r.receiver_pid||!peer.child||peer.exited||peer.cancelled||peer.reaped||peer.faulted)continue;
            const auto* target=FindTask(peer.child);
            permitted=target&&user_context(target)&&target->state!=TASK_TERMINATED&&
                peer.context.uid==item.context.uid&&peer.context.mq_epoch==item.context.mq_epoch;
            break;
        }
        // Keep the scheduler lock across recipient validation and enqueue:
        // the reaper cannot unlink the target until this operation commits.
        if(permitted)result=g_message_queue_manager?g_message_queue_manager->ProtectedSend(item.context.uid,item.context.mq_epoch,
            actor->task_id|kIsolatedPidBit,r):KOS_SC_E_UNAVAILABLE;
        break;
    }
    Unlock(flags);return result;
}
int32_t Scheduler::ReceiveCurrentMq(kos_mq_receive_t& r) {
    if(!kos_mq_receive_valid(&r))return KOS_SC_E_ARGUMENT;
    const auto flags=Lock();
    const auto* actor=GetCurrentTask();
    int32_t result=KOS_SC_E_ACCESS;
    if(actor&&user_context(actor))for(const auto& item:user_completions){
        if(item.child!=actor->task_id||item.exited||item.cancelled||item.reaped||item.faulted||!item.context.mq_epoch)continue;
        result=g_message_queue_manager?g_message_queue_manager->ProtectedReceive(item.context.uid,item.context.mq_epoch,
            actor->task_id|kIsolatedPidBit,r):KOS_SC_E_UNAVAILABLE;
        break;
    }
    Unlock(flags);return result;
}



WebIpcRole Scheduler::GetWebIpcRole(uint32_t& self, uint32_t& generation, uint32_t& channel) {
    const auto flags = Lock();
    const auto* task = GetCurrentTask();
    WebIpcRole role = WebIpcRole::None;
    if (task && user_context(task)) for (const auto& item : user_completions) {
        if (item.child != task->task_id) continue;
        if (!item.cancelled && !item.faulted && !item.reaped) {
            if (item.context.grant_web_renderer) role = WebIpcRole::Browser;
            else if (item.context.web_ipc && item.context.web_document && item.context.web_origin) {
                role = WebIpcRole::Renderer;
                generation = item.context.web_document;
                channel = item.context.web_origin - 1;
            }
            self = task->task_id;
        }
        break;
    }
    Unlock(flags);
    return role;
}

bool Scheduler::RequestWebRenderer() {
    const auto flags = Lock();
    const auto* task = GetCurrentTask();
    bool ok = false;
    if (task && user_context(task)) for (auto& item : user_completions) {
        if (item.child != task->task_id) continue;
        if (item.context.grant_web_renderer && !item.cancelled && !item.faulted && !item.reaped && !item.exited) {
            item.web_render_request = true;
            ok = true;
        }
        break;
    }
    Unlock(flags);
    return ok;
}

bool Scheduler::TakeWebRendererRequest(uint32_t child) {
    const auto flags = Lock();
    const auto* parent = GetCurrentTask();
    bool ok = false;
    if (parent && !user_context(parent)) for (auto& item : user_completions) {
        if (item.child != child || item.parent != parent->task_id) continue;
        ok = item.web_render_request;
        item.web_render_request = false;
        break;
    }
    Unlock(flags);
    return ok;
}

bool Scheduler::GetChildIdentity(uint32_t child, uint32_t& uid, uint32_t& gid) {
    const auto flags = Lock();
    const auto* parent = GetCurrentTask();
    bool ok = false;
    if (parent && !user_context(parent)) for (const auto& item : user_completions)
        if (child && item.child == child && item.parent == parent->task_id) {
            uid = item.context.uid;
            gid = item.context.gid;
            ok = true;
            break;
        }
    Unlock(flags);
    return ok;
}

bool Scheduler::WebRendererGone(uint32_t child) {
    const auto flags = Lock();
    bool gone = true;
    for (const auto& item : user_completions)
        if (child && item.child == child) {
            gone = item.faulted || item.exited || item.cancelled || item.reaped;
            break;
        }
    Unlock(flags);
    return gone;
}

bool Scheduler::GetCurrentUserIdentity(kos_user_identity_t& identity) {
    const auto flags = Lock();
    const auto* actor = GetCurrentTask();
    bool found = false;
    identity = {};
    if (actor && user_context(actor)) for (const auto& item : user_completions) {
        if (item.child != actor->task_id || item.exited || item.cancelled || item.reaped || item.faulted) continue;
        const auto& c = item.context;
        if (c.uid == 0xffffffffu || c.gid == 0xffffffffu || !c.user_name[0] ||
            c.user_name[sizeof(c.user_name)-1] || c.web_document) break;
        identity.size = sizeof(identity);
        identity.uid = c.uid; identity.gid = c.gid;
        for (uint32_t i=0;i<sizeof(identity.name);++i) identity.name[i]=c.user_name[i];
        found = true;
        break;
    }
    Unlock(flags);
    return found;
}

bool Scheduler::GetTaskUsage(uint32_t task_id, uint32_t& runtime_ticks, uint32_t& page_dir,
                             uint32_t* end_tick) {
    const auto flags = Lock();
    const Thread* t = task_id ? FindTask(task_id) : nullptr;
    bool known = t != nullptr;
    if (end_tick) *end_tick = 0;
    if (t) { runtime_ticks = t->total_runtime; page_dir = t->page_dir; }
    // A program that ended keeps its CPU time and end in its record
    if (task_id)
        for (const auto& item : user_completions) {
            if (item.child != task_id || !item.end_tick) continue;
            if (end_tick) *end_tick = item.end_tick;
            if (!t) { runtime_ticks = item.exit_ticks; page_dir = 0; known = true; }
            break;
        }
    Unlock(flags);
    return known;
}

bool Scheduler::GetCurrentUserProcessInfo(kos_user_process_info_t& info) {
    const auto flags = Lock();
    const auto* task = GetCurrentTask();
    bool found = false;
    for (const auto& item : user_completions) {
        if (!task || !user_context(task) || item.child != task->task_id) continue;
        info = {};
        info.size = sizeof(info);
        info.pid = task->task_id | kIsolatedPidBit;
        info.parent_thread = item.parent;
        info.uid = item.context.uid;
        info.gid = item.context.gid;
        for (uint32_t i = 0; i < sizeof(info.cwd); ++i) info.cwd[i] = item.context.cwd[i];
        found = true;
        break;
    }
    Unlock(flags);
    return found;
}

bool Scheduler::GetTopPanelTarget(int32_t& terminal, uint32_t& window, uint32_t& parent_id) {
    const auto flags = Lock();
    const auto* actor = GetCurrentTask();
    bool allowed = false;
    if (actor && user_context(actor)) {
        for (const auto& item : user_completions) {
            if (item.child != actor->task_id || !item.context.grant_top_panel ||
                !item.context.grant_stdin || item.cancelled || item.faulted || item.reaped) continue;
            const auto* parent = FindTask(item.parent);
            if (!parent || parent->state == TASK_TERMINATED) break;
            terminal = item.context.terminal;
            window = item.context.terminal_window;
            parent_id = item.parent;
            allowed = true;
            break;
        }
    }
    Unlock(flags);
    return allowed;
}

bool Scheduler::GetOwnedProcessSnapshot(kos_user_monitor_info_t& info) {
    const auto flags = Lock();
    const auto* actor = GetCurrentTask();
    const UserCompletion* owner = nullptr;
    if (actor && user_context(actor))
        for (const auto& item : user_completions)
            if (item.child == actor->task_id && !item.reaped) { owner = &item; break; }
    if (!owner || owner->context.uid == 0xFFFFFFFFu) { Unlock(flags); return false; }
    static_assert(kMaxUserCompletions <= KOS_USER_MONITOR_ROWS);
    info = {};
    info.size = sizeof(info);
    info.tick = current_tick;
    for (const auto& item : user_completions) {
        if (!item.child || item.reaped || item.exited || item.faulted || item.cancelled ||
            item.context.uid != owner->context.uid) continue;
        const auto* task = FindTask(item.child);
        if (!task || !user_context(task) || task->state == TASK_TERMINATED) continue;
        auto& row = info.rows[info.count++];
        row.pid = task->task_id | kIsolatedPidBit;
        row.runtime_ticks = task->GetTotalRuntime();
        row.cpu = task->last_cpu;
        // #325: a migratable thread is pinned while it runs; report it free
        if (task->migratable) {
            row.affinity = KOS_USER_AFFINITY_ANY;
            row.flags |= KOS_USER_ROW_MIGRATE;
        } else {
            row.affinity = task->cpu_affinity < 0 || task->cpu_affinity >= int8_t(KOS_TOP_CPUS)
                ? KOS_USER_AFFINITY_ANY : uint8_t(task->cpu_affinity);
        }
        if (!task->has_run) { row.flags |= KOS_USER_ROW_NEW; row.cpu = 0; }
        switch (task->state) {
            case TASK_RUNNING: row.state = KOS_USER_PROC_RUNNING; break;
            case TASK_READY: row.state = KOS_USER_PROC_READY; break;
            case TASK_SUSPENDED: row.state = KOS_USER_PROC_STOPPED; break;
            default: row.state = KOS_USER_PROC_WAITING; break;
        }
        for (uint32_t i = 0; i + 1 < sizeof(row.name) && task->name[i]; ++i) {
            const uint8_t ch = task->name[i];
            row.name[i] = ch >= 32 && ch <= 126 ? char(ch) : '?';
        }
    }
    Unlock(flags);
    return true;
}

uint32_t Scheduler::SnapshotUserProcesses(kos_proc_t* output, uint32_t capacity) {
    if (!output) return 0;
    const auto flags = Lock();
    uint32_t count = 0;
    for (const auto& item : user_completions) {
        if (count == capacity) break;
        if (!item.child || item.reaped) continue;
        const auto* task = FindTask(item.child);
        if (!task) continue;
        auto& row = output[count++];
        row = {};
        row.tid = task->task_id;
        row.pid = task->task_id | kIsolatedPidBit;
        row.parent = item.parent;
        row.runtime = task->GetTotalRuntime();
        row.stack_size = 64 * 1024; // isolated loader contractual stack
        row.state = static_cast<uint8_t>(task->state);
        row.priority = static_cast<uint8_t>(task->priority);
        row.type = THREAD_USER_PROCESS;
        row.cpu = task->last_cpu;
        row.affinity = task->cpu_affinity;
        for (uint32_t i = 0; i + 1 < sizeof(row.name) && task->name[i]; ++i)
            row.name[i] = task->name[i];
    }
    Unlock(flags);
    return count;
}

// Scheduler lock held throughout authorization and mutation; task IDs
// are never recycled during this boot. A foreign or kernel task is never
// passed to the generic legacy thread-control endpoints.
void Scheduler::StopUserLocked(Thread* task) {
    task->suspended_sleep = task->state == TASK_SLEEPING;
    RemoveFromReadyQueues(task);
    RemoveFromSleeping(task);
    task->state = TASK_SUSPENDED;
}
void Scheduler::ResumeUserLocked(Thread* task) {
    const uint32_t remaining = task->sleep_until - current_tick;
    if (task->suspended_sleep && remaining && remaining <= KOS_USER_SLEEP_MAX) {
        task->state = TASK_SLEEPING;
        task->next = sleeping_tasks;
        sleeping_tasks = task;
    } else AddToReadyQueue(task);
    task->suspended_sleep = false;
}

int32_t Scheduler::ControlUserLocked(uint32_t tid, uint32_t uid, uint32_t actor_tid,
                                      uint32_t operation, int32_t& wake_cpu) {
    if (!tid || uid == 0xffffffffu || tid == actor_tid || tid == reaper_tid) return KOS_SC_E_ACCESS;
    for (auto& item : user_completions) {
        if (item.child != tid || item.reaped || item.exited || item.faulted || item.cancelled) continue;
        auto* task = FindTask(tid);
        if (!task || !user_context(task) || task->state == TASK_TERMINATED || task->kill_pending)
            break;
        if (item.context.uid == 0xffffffffu || (uid != 0 && uid != item.context.uid))
            return KOS_SC_E_ACCESS;
        if (operation < KOS_SC_CONTROL_KILL || operation > KOS_SC_CONTROL_RESUME)
            return KOS_SC_E_ARGUMENT;
        if (operation == KOS_SC_CONTROL_KILL) {
            item.cancelled = true;
            wake_cpu = RetireOtherLocked(task);
            return KOS_SC_OK;
        }
        if (operation == KOS_SC_CONTROL_SUSPEND) {
            if (task->suspend_pending || task->state == TASK_SUSPENDED) return KOS_SC_E_AGAIN;
            // Do not change the state of a task with a kernel wait dependency.
            if (task->state != TASK_READY && task->state != TASK_RUNNING && task->state != TASK_SLEEPING)
                return KOS_SC_E_AGAIN;
            if (task->on_cpu) {
                task->suspend_pending = 1;
                wake_cpu = task->last_cpu;
            } else StopUserLocked(task);
            return KOS_SC_OK;
        }
        if (task->suspend_pending) {
            task->suspend_pending = 0; // cancel an outstanding stop
            // SwitchTo may already have skipped enqueueing this running
            // task. Restore that enqueue before FinishSwitch releases it.
            if (task->on_cpu && task->state == TASK_RUNNING &&
                current_task[task->last_cpu] != task) AddToReadyQueue(task);
        }
        else if (task->state == TASK_SUSPENDED && !task->on_cpu) {
            ResumeUserLocked(task);
            if (task->state == TASK_READY) wake_cpu = task->cpu_affinity;
        } else return KOS_SC_E_AGAIN;
        return KOS_SC_OK;
    }
    return KOS_SC_E_NOT_FOUND;
}

int32_t Scheduler::ControlUserProcess(uint32_t tid, bool has_credential, uint32_t uid, int32_t operation) {
    int32_t wake_cpu = -1;
    const auto flags = Lock();
    const auto* actor = GetCurrentTask();
    const auto result = ControlUserLocked(tid, has_credential ? uid : 0xffffffffu,
                                         actor ? actor->task_id : 0, operation, wake_cpu);
    Unlock(flags);
    if (wake_cpu >= 0) smp::SendWake(static_cast<uint32_t>(wake_cpu));
    return result == KOS_SC_OK ? 0 : (result == KOS_SC_E_NOT_FOUND ? -2 : -1);
}

int32_t Scheduler::ControlUserWithGrant(uint32_t pid, uint32_t operation) {
    if (!(pid & kIsolatedPidBit) || pid == kIsolatedPidBit) return KOS_SC_E_ARGUMENT;
    if (operation < KOS_SC_CONTROL_KILL || operation > KOS_SC_CONTROL_RESUME) return KOS_SC_E_ARGUMENT;
    int32_t wake_cpu = -1, result = KOS_SC_E_ACCESS;
    const auto flags = Lock();
    const auto* actor = GetCurrentTask();
    if (actor && user_context(actor)) {
        for (auto& item : user_completions) {
            if (item.child != actor->task_id || item.reaped || item.exited || item.faulted || item.cancelled)
                continue;
            if (item.context.control_pid != pid || item.context.control_operation != operation) break;
            // One attempted operation per verified frontend, even if denied.
            item.context.control_pid = 0;
            item.context.control_operation = 0;
            result = ControlUserLocked(pid & ~kIsolatedPidBit, item.context.uid,
                                       actor->task_id, operation, wake_cpu);
            break;
        }
    }
    Unlock(flags);
    if (wake_cpu >= 0) smp::SendWake(static_cast<uint32_t>(wake_cpu));
    return result;
}

int32_t Scheduler::CancelUserWithGrant(uint32_t pid) {
    if (!(pid & kIsolatedPidBit)) return KOS_SC_E_ACCESS;
    const auto target = pid & ~kIsolatedPidBit;
    const auto flags = Lock();
    const auto* actor = GetCurrentTask();
    bool allowed = false;
    int32_t wake_cpu = -1;
    int32_t result = KOS_SC_E_ACCESS;
    if (actor && user_context(actor) && actor->task_id != target && target)
        for (const auto& item : user_completions)
            if (item.child == actor->task_id && !item.reaped && item.context.uid == 0 &&
                item.context.cancel_pid == pid) { allowed = true; break; }
    if (allowed) {
        result = KOS_SC_E_NOT_FOUND;
        for (auto& item : user_completions) {
            if (item.child != target || item.reaped || item.exited || item.faulted || item.cancelled)
                continue;
            auto* task = FindTask(target);
            if (!task || !user_context(task) || task->state == TASK_TERMINATED) break;
            item.cancelled = true;
            wake_cpu = RetireOtherLocked(task);
            result = KOS_SC_OK;
            break;
        }
    }
    Unlock(flags);
    if (wake_cpu >= 0) smp::SendWake(static_cast<uint32_t>(wake_cpu));
    return result;
}

void Scheduler::AbandonUserCompletion(uint32_t child) {
    if (!child) return;
    const auto flags = Lock();
    const auto* parent = GetCurrentTask();
    for (auto& item : user_completions) {
        if (parent && item.child == child && item.parent == parent->task_id) {
            kos_account_wipe(&item.account_request,sizeof(item.account_request)); kos_account_wipe(item.input,sizeof(item.input)); item = {};
            break;
        }
    }
    Unlock(flags);
}

UserConsoleResult Scheduler::AppendUserConsole(const char* bytes, uint32_t count) {
    const auto flags = Lock();
    const auto* task = GetCurrentTask();
    auto result = UserConsoleResult::NoHandle;
    for (auto& item : user_completions) {
        if (!task || !user_context(task) || item.child != task->task_id || !item.console) continue;
        if (count > kUserConsoleCapacity - item.output_size) {
            result = item.context.stream_stdout ? UserConsoleResult::Again : UserConsoleResult::Full;
        } else {
            for (uint32_t i = 0; i < count; ++i) {
                const auto c = static_cast<uint8_t>(bytes[i]);
                // A captured stream cannot control the parent's terminal.
                item.output[item.output_size++] =
                    (c == '\n' || c == '\t' || (c >= 32 && c <= 126) ||
                     ((item.context.build_target[0] || item.context.stream_stdout) && c >= 128)) ? static_cast<char>(c) : '?';
            }
            result = UserConsoleResult::Ok;
        }
        break;
    }
    Unlock(flags);
    return result;
}

bool Scheduler::TakeUserFault(uint32_t child, UserFaultStatus& status) {
    if (!child) return false;
    const auto flags = Lock();
    const auto* parent = GetCurrentTask();
    bool found = false;
    for (auto& item : user_completions) {
        if (parent && item.child == child && item.parent == parent->task_id &&
            item.faulted && item.reaped && !item.cancelled) {
            status = item.fault;
            kos_account_wipe(&item.account_request,sizeof(item.account_request)); kos_account_wipe(item.input,sizeof(item.input)); item = {};
            found = true;
            break;
        }
    }
    Unlock(flags);
    return found;
}

void Scheduler::Schedule() {
    if (!CanSwitchNow()) return;
    RaiseSwitch();
}

void Scheduler::Yield() {
    if (!CanSwitchNow()) return;
    RaiseSwitch();
}

void Scheduler::TerminateCurrentTask() {
    if (!GetCurrentTask()) return;
    if (!CanSwitchNow()) {
        // Cannot switch from here; park forever.
        for (;;) asm volatile("hlt");
    }
    Lock();
    GetCurrentTask()->state = TASK_TERMINATED;
    UnlockKeepIrqOff();
    RaiseSwitch();
    for (;;) asm volatile("hlt");   // not reached
}

void Scheduler::BlockCurrentTask() {
    if (!CanSwitchNow()) return;
    uint32_t f = Lock();
    GetCurrentTask()->state = TASK_BLOCKED;
    UnlockKeepIrqOff();
    RaiseSwitch();
    irq_restore(f);
}

void Scheduler::BlockCurrentTaskUnless(const volatile uint32_t* word, uint32_t value) {
    if (!CanSwitchNow()) return;
    uint32_t f = Lock();
    if (*word == value) { Unlock(f); return; }
    GetCurrentTask()->state = TASK_BLOCKED;
    UnlockKeepIrqOff();
    RaiseSwitch();
    irq_restore(f);
}

void Scheduler::UnblockTask(uint32_t task_id) {
    uint32_t f = Lock();
    Thread* task = FindTask(task_id);
    if (task && task->state == TASK_BLOCKED) {
        AddToReadyQueue(task);
    }
    Unlock(f);
}

void Scheduler::EnablePreemption() {
    scheduling_enabled = true;
    Logger::Log("Preemptive scheduling enabled");
}

void Scheduler::DisablePreemption() {
    scheduling_enabled = false;
    Logger::Log("Preemptive scheduling disabled");
}

uint32_t Scheduler::GetTaskCount() const {
    uint32_t count = 0;
    for (Thread* t = all_tasks; t; t = t->all_next) {
        if (t->state != TASK_TERMINATED) count++;
    }
    return count;
}

uint32_t Scheduler::GetTaskCountByState(TaskState state) const {
    uint32_t count = 0;
    for (Thread* t = all_tasks; t; t = t->all_next) {
        if (t->state == state) count++;
    }
    return count;
}

Thread* Scheduler::FindTask(uint32_t task_id) {
    for (Thread* t = all_tasks; t; t = t->all_next) {
        if (t->task_id == task_id && t->state != TASK_TERMINATED) return t;
    }
    return nullptr;
}

bool Scheduler::IsAlive(uint32_t task_id) {
    uint32_t f = Lock();
    const bool alive = FindTask(task_id) != nullptr;
    Unlock(f);
    return alive;
}

bool Scheduler::SuspendTask(uint32_t task_id) {
    const uint32_t cpu = smp::CurrentCpu();
    uint32_t f = Lock();
    Thread* task = FindTask(task_id);
    if (!task || task_id == reaper_tid) { Unlock(f); return false; }
    if (task == current_task[cpu]) {
        if (!CanSwitchNow()) { Unlock(f); return false; }
        task->state = TASK_SUSPENDED;
        UnlockKeepIrqOff();
        RaiseSwitch();
        irq_restore(f);
        return true;
    }
    if (task->on_cpu) {
        // Running on another CPU (or just leaving one): it stops there.
        task->suspend_pending = 1;
    } else {
        RemoveFromReadyQueues(task);
        RemoveFromSleeping(task);
        task->state = TASK_SUSPENDED;
    }
    Unlock(f);
    return true;
}

uint32_t Scheduler::RunningBackground() const {
    uint32_t n = 0;
    for (uint32_t i = 0; i < smp::kMaxCpus; ++i)
        if (current_task[i] && current_task[i]->background) ++n;
    return n;
}

void Scheduler::SetBackgroundQuota(uint32_t permille, uint32_t lease_ticks) {
    if (permille < quota::kMin) permille = quota::kMin;      // the bounds hold here too
    if (permille > quota::kMax) permille = quota::kMax;
    uint32_t f = Lock();
    bg_budget.Set(permille, current_tick, lease_ticks);
    Unlock(f);
}

void Scheduler::GetBackgroundQuota(uint32_t& permille, uint32_t& ticks_left, uint32_t& expirations) {
    uint32_t f = Lock();
    // A lapsed quota is restored at the next tick; report it as restored now
    const bool lapsed = bg_budget.Limited() && (int32_t)(current_tick - bg_budget.expires_tick) >= 0;
    permille = lapsed ? quota::kNormal : bg_budget.quota;
    ticks_left = bg_budget.Limited() && !lapsed ? bg_budget.expires_tick - current_tick : 0;
    expirations = bg_budget.expirations + (lapsed ? 1 : 0);
    Unlock(f);
}

void Scheduler::ReadCpuTelemetryCounters(telemetry::Counters& out) {
    const auto flags = Lock();
    out.detected = smp::DetectedCount();
    out.cpus = out.online_mask = out.busy_ticks = out.idle_ticks = out.background_ticks = 0;
    static_assert(smp::kMaxCpus == telemetry::kCpuSlots);
    for (uint32_t i=0; i<smp::kMaxCpus; ++i) {
        const auto& p = smp::g_cpus[i];
        if (!p.online) continue;
        ++out.cpus;
        out.online_mask |= 1u<<i;
        auto& c = out.core[i];
        c.busy=p.busy_ticks; c.idle=p.idle_ticks; c.background=p.background_ticks;
        out.busy_ticks+=c.busy; out.idle_ticks+=c.idle; out.background_ticks+=c.background;
    }
    Unlock(flags);
}

uint32_t Scheduler::CountReadyTasks() {
    uint32_t f = Lock();
    uint32_t n = 0;
    for (int p = 0; p < 5; ++p)
        for (Thread* t = ready_queues[p]; t; t = t->next) {
            bool idle = false;
            for (uint32_t c = 0; c < smp::kMaxCpus && !idle; ++c) idle = smp::g_cpus[c].idle == t;
            if (!idle) ++n;
        }
    Unlock(f);
    return n;
}

bool Scheduler::ResumeTask(uint32_t task_id) {
    uint32_t f = Lock();
    Thread* task = FindTask(task_id);
    bool ok = false;
    if (task && task->suspend_pending) {
        task->suspend_pending = 0;                 // not stopped yet: cancel
        ok = true;
    } else if (task && task->state == TASK_SUSPENDED) {
        AddToReadyQueue(task);
        ok = true;
    }
    Unlock(f);
    return ok;
}

bool Scheduler::KillTask(uint32_t task_id) {
    const uint32_t cpu = smp::CurrentCpu();
    uint32_t f = Lock();
    Thread* task = FindTask(task_id);
    if (!task || task_id == reaper_tid) { Unlock(f); return false; }
    if (task == current_task[cpu]) {
        Unlock(f);
        TerminateCurrentTask();
        return true;
    }
    if (user_context(task))
        for (auto& item : user_completions) if (item.child == task_id) { item.cancelled = true; break; }
    const auto wake_cpu = RetireOtherLocked(task);
    Unlock(f);
    if (wake_cpu >= 0) smp::SendWake(static_cast<uint32_t>(wake_cpu));
    return true;
}

int32_t Scheduler::RetireOtherLocked(Thread* task) {
    if (task->on_cpu) {
        // Running elsewhere: retire after that CPU switches off the task.
        task->kill_pending = 1;
        return task->last_cpu;
    }
    RemoveFromReadyQueues(task);
    RemoveFromSleeping(task);
    task->state = TASK_TERMINATED;
    NoteEndLocked(task);
    return QueueZombie(task) ? 0 : -1;
}

void Scheduler::NoteEndLocked(const Thread* task) {
    if (!user_context(task)) return;
    uint32_t launcher = 0;
    for (auto& item : user_completions) {
        if (item.child != task->task_id) continue;
        if (!item.end_tick) {
            // Never 0, which means "can still run"
            item.end_tick = PIT::TickCount() ? PIT::TickCount() : 1u;
            if (!item.exited) item.exit_ticks = task->total_runtime;
        }
        if (item.context.grant_web_renderer) launcher = item.parent;
        break;
    }
    // A browser's pages stop with it, whoever ends it and however: its
    // launcher, which stops them otherwise, may wait for CPU 0 a while
    if (launcher) (void)RetireWebRenderersLocked(launcher);
}

uint32_t Scheduler::RetireWebRenderersLocked(uint32_t launcher) {
    uint32_t wake = 0;
    for (auto& item : user_completions) {
        if (item.parent != launcher || !item.child || !item.context.web_document ||
            item.reaped || item.exited || item.faulted || item.cancelled) continue;
        auto* task = FindTask(item.child);
        if (!task || !user_context(task) || task->state == TASK_TERMINATED) continue;
        item.cancelled = true;
        // On another CPU it leaves at that CPU's next tick at the latest
        const int32_t cpu = RetireOtherLocked(task);
        if (cpu >= 0 && cpu < 32) wake |= 1u << cpu;
    }
    return wake;
}

bool Scheduler::StopWebRenderer(uint32_t renderer) {
    if (!renderer) return false;
    uint32_t wake = 0;
    bool stopped = false;
    const auto flags = Lock();
    for (auto& item : user_completions) {
        if (item.child != renderer) continue;
        auto* task = FindTask(renderer);
        if (item.context.web_document && !item.reaped && !item.exited && !item.faulted && !item.cancelled &&
            task && user_context(task) && task->state != TASK_TERMINATED) {
            item.cancelled = true;
            const int32_t cpu = RetireOtherLocked(task);
            if (cpu >= 0 && cpu < 32) wake |= 1u << cpu;
            stopped = true;
        }
        break;
    }
    Unlock(flags);
    for (uint32_t cpu = 0; cpu < smp::kMaxCpus && cpu < 32; ++cpu)
        if (wake & (1u << cpu)) smp::SendWake(cpu);
    return stopped;
}

bool Scheduler::SleepTask(uint32_t task_id, uint32_t milliseconds) {
    uint32_t ticks = (milliseconds * 100) / 1000;   // 100 Hz timer
    if (ticks == 0) ticks = 1;

    const uint32_t cpu = smp::CurrentCpu();
    uint32_t f = Lock();
    Thread* task = FindTask(task_id);
    if (!task) { Unlock(f); return false; }
    if (task == current_task[cpu] && !CanSwitchNow()) {
        Unlock(f);
        // Cannot block here (inside an IRQ handler or before multitasking):
        // wait for the ticks to pass instead.
        uint32_t until = current_tick + ticks;
        if (scheduling_enabled && (f & 0x200)) {
            while ((int32_t)(current_tick - until) < 0) asm volatile("hlt");
        }
        return true;
    }
    if (task != current_task[cpu]) {
        if (task->on_cpu) { Unlock(f); return false; }   // running elsewhere
        RemoveFromReadyQueues(task);
    }
    task->state = TASK_SLEEPING;
    task->sleep_until = current_tick + ticks;
    task->next = sleeping_tasks;
    sleeping_tasks = task;
    if (task == current_task[cpu]) {
        UnlockKeepIrqOff();
        RaiseSwitch();
        irq_restore(f);
        return true;
    }
    Unlock(f);
    return true;
}

bool Scheduler::SetTaskPriority(uint32_t task_id, ThreadPriority new_priority) {
    uint32_t f = Lock();
    Thread* task = FindTask(task_id);
    if (!task) { Unlock(f); return false; }
    const bool queued = (task->state == TASK_READY) && RemoveFromReadyQueues(task);
    task->priority = new_priority;
    if (queued) AddToReadyQueue(task);
    Unlock(f);
    return true;
}

int32_t Scheduler::SetCurrentAffinity(int32_t cpu) {
    if (cpu < 0) cpu = -1;
    const uint32_t f = Lock();
    Thread* self = current_task[smp::CurrentCpu()];
    if (!self) { Unlock(f); return cpu; }
    const int32_t prev = self->cpu_affinity;
    if (user_context(self)) { Unlock(f); return prev; }
    self->cpu_affinity = (int8_t)cpu;
    Unlock(f);
    // Off a CPU it may not use: yield until another CPU takes it (the switch
    // wakes that CPU; see FinishSwitch). Not possible inside an interrupt.
    while (!CanRunOn(self, smp::CurrentCpu()) && CanSwitchNow()) Yield();
    return prev;
}

bool Scheduler::SetTaskAffinity(uint32_t task_id, int32_t cpu) {
    if (cpu >= (int32_t)smp::OnlineCount()) return false;
    uint32_t f = Lock();
    Thread* task = FindTask(task_id);
    if (task && task_id == reaper_tid) task = nullptr;
    if (task && user_context(task) && cpu != task->cpu_affinity) task = nullptr;
    if (task) task->cpu_affinity = (int8_t)(cpu < 0 ? -1 : cpu);
    Unlock(f);
    return task != nullptr;
}

void Scheduler::ReapZombies() {
    for (;;) {
        Thread* z;
        {
            uint32_t f = Lock();
            z = zombie_tasks;
            if (z) {
                zombie_tasks = z->next;
                UnlinkFromAll(z);
            }
            Unlock(f);
            if (!z) return;
        }
        if (g_thread_manager) g_thread_manager->OnThreadTerminated(z->task_id);
        // Its program's memory goes when no thread is left in it
        const uint32_t pd = z->page_dir;
        if (pd && user_context(z)) {
            if(g_message_queue_manager)g_message_queue_manager->DropProtectedReceiver(z->task_id|kIsolatedPidBit);
            kos::ui::appgfx::ProcessExit(pd);
            kos::drivers::gpu::gfx3d_device::ProcessExit(pd);
            kos::audio::ProcessExit(pd);
            kos::net::stack::CancelUserPing(z->task_id);
#ifdef KOS_RING3_TCP_TEST
            kos::net::tcp_ipv4::ReleaseMailboxOwner(z->task_id | kIsolatedPidBit);
#endif
#ifdef KOS_USER_DNS
            kos::net::stack::CancelUserDns(z->task_id | kIsolatedPidBit);
#endif
        }
        z->page_dir = 0;
        if (pd) kos::memory::AddressSpace::Release(pd);
        kos::memory::AddressSpace::ReleaseOwnedBy(z->task_id);
        const uint32_t tid = z->task_id;
        ThreadFactory::DestroyThread(z);
        // No result can be collected while the dead task still owns its
        // directory or privileged stack. Discard notifications to dead parents.
        uint32_t orphan[kMaxUserCompletions], orphans = 0;
        int32_t wake = -1;
        const auto flags = Lock();
        for (auto& item : user_completions) {
            if (item.parent == tid) {
                if (!item.reaped && FindTask(item.child)) orphan[orphans++] = item.child;
                kos_account_wipe(&item.account_request,sizeof(item.account_request)); kos_account_wipe(item.input,sizeof(item.input)); item = {};
            } else if (item.child == tid) {
                // Detached bounded load has no parent waiter; free its slot only after address-space reaping.
                if (item.context.load_duration) { kos_account_wipe(&item.account_request,sizeof(item.account_request)); kos_account_wipe(item.input,sizeof(item.input)); item = {}; continue; }
                auto* parent = FindTask(item.parent);
                if (parent && (item.faulted || item.exited || item.cancelled)) {
                    item.context.grant_stdin = false;
                    item.input_head = item.input_size = 0;
                    for (auto& key : item.input) key = 0;
                    item.reaped = true;
                    if (parent->wait_user_child == tid && parent->state == TASK_SLEEPING) {
                        RemoveFromSleeping(parent);
                        AddToReadyQueue(parent);
                        wake = parent->cpu_affinity;
                    }
                } else { kos_account_wipe(&item.account_request,sizeof(item.account_request)); kos_account_wipe(item.input,sizeof(item.input)); item = {}; }
            }
        }
        Unlock(flags);
        if (wake >= 0) smp::SendWake((uint32_t)wake);
        for (uint32_t i = 0; i < orphans; ++i) KillTask(orphan[i]);
    }
}

void Scheduler::PrintTaskList() const {
    TTY::Write("=== Task List ===\n");
    
    if (Thread* cur = GetCurrentTask()) {
        TTY::Write("RUNNING: ID=");
        TTY::WriteHex(cur->task_id);
        TTY::Write(" Priority=");
        TTY::WriteHex(cur->priority);
        TTY::Write(" Runtime=");
        TTY::WriteHex(cur->total_runtime);
        TTY::Write("\n");
    }
    
    // Show ready tasks by priority
    for (int priority = 0; priority < 5; priority++) {
        Thread* task = ready_queues[priority];
        while (task) {
            TTY::Write("READY: ID=");
            TTY::WriteHex(task->task_id);
            TTY::Write(" Priority=");
            TTY::WriteHex(task->priority);
            TTY::Write(" Runtime=");
            TTY::WriteHex(task->total_runtime);
            TTY::Write("\n");
            task = task->next;
        }
    }
    
    // Show sleeping tasks
    Thread* task = sleeping_tasks;
    while (task) {
        TTY::Write("SLEEPING: ID=");
        TTY::WriteHex(task->task_id);
        TTY::Write(" WakeAt=");
        TTY::WriteHex(task->sleep_until);
        TTY::Write("\n");
        task = task->next;
    }
}

// Capture only the base frame for an interrupt already in the kernel.
void Scheduler::SaveContextFromInterrupt(Thread* task, uint32_t esp) {
    auto* c = &task->context;
    const auto& f = *reinterpret_cast<const intr::InterruptFrame*>(esp);
    c->gs = f.gs & 0xFFFFu; c->fs = f.fs & 0xFFFFu;
    c->es = f.es & 0xFFFFu; c->ds = f.ds & 0xFFFFu;
    c->edi = f.edi; c->esi = f.esi; c->ebp = f.ebp; c->esp_dump = f.esp_dump;
    c->ebx = f.ebx; c->edx = f.edx; c->ecx = f.ecx; c->eax = f.eax;
    c->eip = f.eip; c->cs = f.cs & 0xFFFFu; c->eflags = f.eflags;
    if (f.FromUser()) {
        KASSERT(task->EntryStackTop() &&
                esp == task->EntryStackTop() - sizeof(intr::UserInterruptFrame));
        const auto& user = *reinterpret_cast<const intr::UserInterruptFrame*>(esp);
        c->esp = user.esp;
        c->ss = user.ss & 0xFFFFu;
    } else {
        c->esp = esp + sizeof(f);
        c->ss = c->ds;
    }
}

static intr::UserInterruptFrame s_frame_stage[smp::kMaxCpus];

uint32_t Scheduler::RestoreContextToInterrupt(Thread* task) {
    const auto& c = task->context;
    const bool user = user_context(task);
    if (user) {
        KASSERT(smp::g_percpu_ready && task->cpu_affinity == (int32_t)smp::CurrentCpu() &&
                task->page_dir && task->EntryStackTop() &&
                c.cs == tss::kUserCode && c.ss == tss::kUserData);
    }
    const uint32_t new_esp = user ? task->EntryStackTop() - sizeof(intr::UserInterruptFrame)
                                  : c.esp - sizeof(intr::InterruptFrame);
    auto* frame = reinterpret_cast<intr::InterruptFrame*>(new_esp);
    // Build on shared kernel memory until the next CR3 makes the stack valid.
    const uint32_t cpu = smp::CurrentCpu();
    if (smp::g_percpu_ready) {
        auto& staged = s_frame_stage[cpu];
        frame = &staged.base;
        if (user) { staged.esp = c.esp; staged.ss = c.ss; }
        smp::g_cpus[cpu].staged_frame = reinterpret_cast<uint32_t*>(frame);
    }
    const uint32_t gs = !user && smp::g_percpu_ready ? smp::GsSelector(cpu) : c.gs;
    const uint32_t flags = user ? (c.eflags & kUserStatusFlags) | kInitialUserFlags : c.eflags;
    *frame = {gs, c.fs, c.es, c.ds, c.edi, c.esi, c.ebp, c.esp_dump,
              c.ebx, c.edx, c.ecx, c.eax, 0, 0, c.eip, c.cs, flags};
    return new_esp;
}

// Scheduler API implementation (process namespace)
namespace kos::process::SchedulerAPI {
    uint32_t CreateThread(void* entry_point, uint32_t stack_size, ThreadPriority priority, const char* name) {
        if (!g_scheduler) return 0;
        
        // Kernel code of unknown needs: CPU 0, where the single-CPU services are
        Thread* task = g_scheduler->CreateTask(entry_point, stack_size, priority, name, nullptr, affinity::kCpu0);
        return task ? task->task_id : 0;
    }
    
    void YieldThread() {
        if (g_scheduler) {
            g_scheduler->Yield();
        }
    }
    
    void ExitThread() {
        if (g_scheduler) {
            g_scheduler->TerminateCurrentTask();
        }
    }
    
    void SleepThread(uint32_t milliseconds) {
        if (g_scheduler && g_scheduler->GetCurrentTask()) {
            g_scheduler->SleepTask(g_scheduler->GetCurrentTask()->task_id, milliseconds);
        }
    }
    
    bool SuspendThread(uint32_t thread_id) {
        if (!g_scheduler) return false;
        return g_scheduler->SuspendTask(thread_id);
    }
    
    bool ResumeThread(uint32_t thread_id) {
        if (!g_scheduler) return false;
        return g_scheduler->ResumeTask(thread_id);
    }
    
    bool KillThread(uint32_t thread_id) {
        if (!g_scheduler) return false;
        return g_scheduler->KillTask(thread_id);
    }
    
    bool SetThreadPriority(uint32_t thread_id, ThreadPriority priority) {
        if (!g_scheduler) return false;
        return g_scheduler->SetTaskPriority(thread_id, priority);
    }

    bool SetThreadAffinity(uint32_t thread_id, int32_t cpu) {
        if (!g_scheduler) return false;
        return g_scheduler->SetTaskAffinity(thread_id, cpu);
    }
    
    uint32_t GetCurrentThreadId() {
        if (g_scheduler && g_scheduler->GetCurrentTask()) {
            return g_scheduler->GetCurrentTask()->task_id;
        }
        return 0;
    }
    
    uint32_t GetThreadCount() {
        if (g_scheduler) {
            return g_scheduler->GetTaskCount();
        }
        return 0;
    }
}