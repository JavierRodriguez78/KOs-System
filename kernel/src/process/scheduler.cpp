#include <process/scheduler.hpp>
#include <process/thread.h>
#include <process/thread_manager.hpp>
#include <memory/heap.hpp>
#include <lib/string.hpp>
#include <console/logger.hpp>
#include <arch/x86/hardware/interrupts/interrupt_manager.hpp>

using namespace kos::process;
using namespace kos::memory;
using namespace kos::console;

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
    struct IrqSave {
        uint32_t flags;
        IrqSave() : flags(irq_save()) {}
        ~IrqSave() { irq_restore(flags); }
    };

    // Smallest stack we hand out: kernel commands and ELF apps run on it.
    constexpr uint32_t kMinStackSize = 16 * 1024;
}

// Global scheduler instance
Scheduler* kos::process::g_scheduler = nullptr;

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
    : current_task(nullptr), sleeping_tasks(nullptr), all_tasks(nullptr), zombie_tasks(nullptr),
      next_task_id(1), current_tick(0), timer_handler(nullptr), scheduling_enabled(false) {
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
        ThreadFactory::DestroyThread(t);
        t = n;
    }
    if (timer_handler) delete timer_handler;
}

uint32_t Scheduler::AllocateTaskId() {
    IrqSave g;
    return next_task_id++;
}

Thread* Scheduler::CreateTask(void* entry_point, uint32_t stack_size, ThreadPriority priority,
                              const char* name, void* user_arg) {
    if (stack_size < kMinStackSize) stack_size = kMinStackSize;
    Thread* new_task = ThreadFactory::CreateThread(AllocateTaskId(), entry_point, stack_size, priority, name);
    if (!new_task) {
        Logger::Log("Failed to create task");
        return nullptr;
    }
    new_task->user_arg = user_arg;

    IrqSave g;
    new_task->all_next = all_tasks;
    all_tasks = new_task;
    AddToReadyQueue(new_task);
    return new_task;
}

void Scheduler::AdoptCurrentContext(Thread* boot_thread) {
    if (!boot_thread) return;
    IrqSave g;
    // The boot path keeps running on its own stack; the thread's context is
    // filled in the first time it is switched out.
    boot_thread->state = TASK_RUNNING;
    boot_thread->next = nullptr;
    boot_thread->all_next = all_tasks;
    all_tasks = boot_thread;
    SetSliceFor(boot_thread);
    current_task = boot_thread;
}

void Scheduler::AddToReadyQueue(Thread* task) {
    if (!task) return;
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
}

Thread* Scheduler::RemoveFromReadyQueue() {
    return GetHighestPriorityTask();
}

Thread* Scheduler::GetHighestPriorityTask() {
    for (int priority = 0; priority < 5; priority++) {
        if (ready_queues[priority]) {
            Thread* task = ready_queues[priority];
            ready_queues[priority] = task->next;
            if (!ready_queues[priority]) ready_queue_tails[priority] = nullptr;
            task->next = nullptr;
            return task;
        }
    }
    return nullptr;
}

Thread* Scheduler::PeekHighestPriorityTask(Thread* exclude) const {
    for (int priority = 0; priority < 5; priority++) {
        for (Thread* t = ready_queues[priority]; t; t = t->next) {
            if (t != exclude) return t;
        }
    }
    return nullptr;
}

bool Scheduler::HasOtherReadyTask() const {
    return PeekHighestPriorityTask(current_task) != nullptr;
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
    Thread** cur = &sleeping_tasks;
    while (*cur) {
        Thread* task = *cur;
        if ((int32_t)(current_tick - task->sleep_until) >= 0) {
            *cur = task->next;
            AddToReadyQueue(task);
        } else {
            cur = &task->next;
        }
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

// Switch from current_task (interrupted at `esp`) to `next`. The caller has
// already set current_task->state: RUNNING means "put back in the ready queue".
uint32_t Scheduler::SwitchTo(Thread* next, uint32_t esp) {
    Thread* prev = current_task;
    if (next == prev) {
        prev->state = TASK_RUNNING;
        SetSliceFor(prev);
        return esp;
    }
    if (prev) {
        SaveContextFromInterrupt(&prev->context, esp);
        if (prev->state == TASK_RUNNING) {
            AddToReadyQueue(prev);
        } else if (prev->state == TASK_TERMINATED) {
            prev->next = zombie_tasks;
            zombie_tasks = prev;
        }
    }
    current_task = next;
    next->state = TASK_RUNNING;
    SetSliceFor(next);
    return RestoreContextToInterrupt(&next->context);
}

bool Scheduler::CanSwitchNow() const {
    using namespace kos::arch::x86::hardware::interrupts;
    return scheduling_enabled && current_task && g_hw_irq_depth == 0;
}

void Scheduler::RaiseSwitch() {
    asm volatile("int %0" :: "i"(kos::arch::x86::hardware::interrupts::kYieldVector) : "memory");
}

uint32_t Scheduler::OnTimerTick(uint32_t esp) {
    current_tick++;
    if (!scheduling_enabled || !current_task) return esp;

    current_task->total_runtime++;
    if (current_task->time_slice > 0) current_task->time_slice--;

    ProcessSleepingTasks();

    // Only switch when the timer is the sole interrupt in progress; a nested
    // IRQ frame cannot be resumed from another thread.
    using namespace kos::arch::x86::hardware::interrupts;
    if (g_hw_irq_depth > 1) return esp;

    Thread* candidate = PeekHighestPriorityTask(current_task);
    if (!candidate) return esp;

    const bool higher = (int)candidate->priority < (int)current_task->priority;
    if (!higher && current_task->time_slice > 0) return esp;

    // Slice expired (or a more important task woke up): hand the CPU to the
    // best task other than the current one so lower priorities never starve.
    RemoveFromReadyQueues(candidate);
    return SwitchTo(candidate, esp);
}

uint32_t Scheduler::OnYieldInterrupt(uint32_t esp) {
    if (!current_task) return esp;
    ProcessSleepingTasks();

    Thread* next = PeekHighestPriorityTask(current_task);
    if (next) {
        RemoveFromReadyQueues(next);
        return SwitchTo(next, esp);
    }

    // Nobody else can run. A task that wanted to wait just keeps going;
    // its caller loops on its condition anyway.
    switch (current_task->state) {
        case TASK_SLEEPING:  RemoveFromSleeping(current_task); break;
        case TASK_TERMINATED: {
            // Nothing else can run: retire this task and wait for a wake-up.
            // With current_task == nullptr the timer only advances the tick.
            Thread* z = current_task;
            z->next = zombie_tasks;
            zombie_tasks = z;
            current_task = nullptr;
            for (;;) {
                asm volatile("sti; hlt; cli" ::: "memory");
                ProcessSleepingTasks();
                Thread* n = GetHighestPriorityTask();
                if (n) {
                    current_task = n;
                    n->state = TASK_RUNNING;
                    SetSliceFor(n);
                    return RestoreContextToInterrupt(&n->context);
                }
            }
        }
        default: break;
    }
    current_task->state = TASK_RUNNING;
    return esp;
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
    if (!current_task) return;
    if (!CanSwitchNow()) {
        // Cannot switch from here; park forever.
        for (;;) asm volatile("hlt");
    }
    irq_save();
    current_task->state = TASK_TERMINATED;
    RaiseSwitch();
    for (;;) asm volatile("hlt");   // not reached
}

void Scheduler::BlockCurrentTask() {
    if (!CanSwitchNow()) return;
    uint32_t f = irq_save();
    current_task->state = TASK_BLOCKED;
    RaiseSwitch();
    irq_restore(f);
}

void Scheduler::UnblockTask(uint32_t task_id) {
    IrqSave g;
    Thread* task = FindTask(task_id);
    if (task && task->state == TASK_BLOCKED) {
        AddToReadyQueue(task);
    }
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

bool Scheduler::SuspendTask(uint32_t task_id) {
    uint32_t f = irq_save();
    Thread* task = FindTask(task_id);
    if (!task) { irq_restore(f); return false; }
    if (task == current_task) {
        if (!CanSwitchNow()) { irq_restore(f); return false; }
        task->state = TASK_SUSPENDED;
        RaiseSwitch();
    } else {
        RemoveFromReadyQueues(task);
        RemoveFromSleeping(task);
        task->state = TASK_SUSPENDED;
    }
    irq_restore(f);
    return true;
}

bool Scheduler::ResumeTask(uint32_t task_id) {
    IrqSave g;
    Thread* task = FindTask(task_id);
    if (!task || task->state != TASK_SUSPENDED) return false;
    AddToReadyQueue(task);
    return true;
}

bool Scheduler::KillTask(uint32_t task_id) {
    uint32_t f = irq_save();
    Thread* task = FindTask(task_id);
    if (!task) { irq_restore(f); return false; }
    if (task == current_task) {
        irq_restore(f);
        TerminateCurrentTask();
        return true;
    }
    RemoveFromReadyQueues(task);
    RemoveFromSleeping(task);
    task->state = TASK_TERMINATED;
    task->next = zombie_tasks;
    zombie_tasks = task;
    irq_restore(f);
    return true;
}

bool Scheduler::SleepTask(uint32_t task_id, uint32_t milliseconds) {
    uint32_t ticks = (milliseconds * 100) / 1000;   // 100 Hz timer
    if (ticks == 0) ticks = 1;

    uint32_t f = irq_save();
    Thread* task = FindTask(task_id);
    if (!task) { irq_restore(f); return false; }
    if (task == current_task && !CanSwitchNow()) {
        irq_restore(f);
        // Cannot block here (inside an IRQ handler or before multitasking):
        // wait for the ticks to pass instead.
        uint32_t until = current_tick + ticks;
        if (scheduling_enabled && (f & 0x200)) {
            while ((int32_t)(current_tick - until) < 0) asm volatile("hlt");
        }
        return true;
    }
    if (task != current_task) {
        RemoveFromReadyQueues(task);
    }
    task->state = TASK_SLEEPING;
    task->sleep_until = current_tick + ticks;
    task->next = sleeping_tasks;
    sleeping_tasks = task;
    if (task == current_task) {
        RaiseSwitch();
    }
    irq_restore(f);
    return true;
}

bool Scheduler::SetTaskPriority(uint32_t task_id, ThreadPriority new_priority) {
    IrqSave g;
    Thread* task = FindTask(task_id);
    if (!task) return false;
    const bool queued = (task->state == TASK_READY) && RemoveFromReadyQueues(task);
    task->priority = new_priority;
    if (queued) AddToReadyQueue(task);
    return true;
}

void Scheduler::ReapZombies() {
    for (;;) {
        Thread* z;
        {
            IrqSave g;
            z = zombie_tasks;
            if (!z) return;
            zombie_tasks = z->next;
            UnlinkFromAll(z);
        }
        if (g_thread_manager) g_thread_manager->OnThreadTerminated(z->task_id);
        ThreadFactory::DestroyThread(z);
    }
}

void Scheduler::PrintTaskList() const {
    TTY::Write("=== Task List ===\n");
    
    if (current_task) {
        TTY::Write("RUNNING: ID=");
        TTY::WriteHex(current_task->task_id);
        TTY::Write(" Priority=");
        TTY::WriteHex(current_task->priority);
        TTY::Write(" Runtime=");
        TTY::WriteHex(current_task->total_runtime);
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

// Helper functions for interrupt-based context switching
void Scheduler::SaveContextFromInterrupt(CPUContext* context, uint32_t esp) {
    // The interrupt stack frame looks like this (from top to bottom):
    // [gs][fs][es][ds] (pushed by our interrupt stub)
    // [edi][esi][ebp][esp_orig][ebx][edx][ecx][eax] (pusha)
    // [eip][cs][eflags] (pushed by CPU during interrupt)
    // OR [eip][cs][eflags][esp][ss] (if privilege level change)
    
    uint32_t* stack = (uint32_t*)esp;
    
    // Restore segment registers (top of our stack frame)
    context->gs = stack[0];
    context->fs = stack[1]; 
    context->es = stack[2];
    context->ds = stack[3];
    
    // Restore general purpose registers (pusha order)
    context->edi = stack[4];
    context->esi = stack[5];
    context->ebp = stack[6];
    context->esp_dump = stack[7]; // Original ESP
    context->ebx = stack[8];
    context->edx = stack[9];
    context->ecx = stack[10];
    context->eax = stack[11];
    
    // Restore CPU-saved registers
    context->eip = stack[12];
    context->cs = stack[13];
    context->eflags = stack[14];
    
    // For kernel tasks, we don't have ESP/SS on stack
    // Set them to current kernel values
    context->esp = esp + 15 * sizeof(uint32_t); // Point after interrupt frame
    context->ss = context->ds; // Kernel data segment
}

uint32_t Scheduler::RestoreContextToInterrupt(CPUContext* context) {
    // Allocate space for interrupt stack frame
    uint32_t new_esp = context->esp - 15 * sizeof(uint32_t);
    uint32_t* stack = (uint32_t*)new_esp;
    
    // Set up segment registers (will be popped by interrupt return stub)
    stack[0] = context->gs;
    stack[1] = context->fs;
    stack[2] = context->es;
    stack[3] = context->ds;
    
    // Set up general purpose registers (will be popped by popa)
    stack[4] = context->edi;
    stack[5] = context->esi;
    stack[6] = context->ebp;
    stack[7] = context->esp_dump;
    stack[8] = context->ebx;
    stack[9] = context->edx;
    stack[10] = context->ecx;
    stack[11] = context->eax;
    
    // Set up CPU registers (will be popped by iret)
    stack[12] = context->eip;
    stack[13] = context->cs;
    stack[14] = context->eflags;
    
    return new_esp;
}

// Scheduler API implementation (process namespace)
namespace kos::process::SchedulerAPI {
    uint32_t CreateThread(void* entry_point, uint32_t stack_size, ThreadPriority priority, const char* name) {
        if (!g_scheduler) return 0;
        
        Thread* task = g_scheduler->CreateTask(entry_point, stack_size, priority, name);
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