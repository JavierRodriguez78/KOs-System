#include <process/thread.h>
#include <arch/x86/memory/tss.hpp>
#include <process/scheduler.hpp>
#include <memory/heap.hpp>
#include <lib/string.hpp>
#include <console/logger.hpp>
#include <console/tty.hpp>

using namespace kos::process;
using namespace kos::memory;
using namespace kos::lib;
using namespace kos::console;

// Landing pad for thread entry functions that return.
static void thread_return_trampoline() {
    SchedulerAPI::ExitThread();
    for (;;) asm volatile("hlt");
}

// Thread implementation

Thread::Thread() 
    : task_id(0), state(TASK_READY), priority(PRIORITY_NORMAL), 
      stack_base(nullptr), stack_size(0), time_slice(0), sleep_until(0), 
      total_runtime(0), name("unnamed"), next(nullptr), all_next(nullptr), user_arg(nullptr),
      user_fn(nullptr), cpu_affinity(0), last_cpu(0), on_cpu(0), kill_pending(0), suspend_pending(0), page_dir(0), last_exit(-1), fpu_saved(0) {
    memset(&context, 0, sizeof(CPUContext));
    name_buf[0] = 0;
}

Thread::Thread(uint32_t id, void* entry_point, uint32_t stack_sz, 
               ThreadPriority prio, const char* thread_name) 
    : task_id(id), state(TASK_READY), priority(prio), stack_base(nullptr),
      stack_size(stack_sz), time_slice(0), sleep_until(0), total_runtime(0), 
      name(thread_name), next(nullptr), all_next(nullptr), user_arg(nullptr),
      user_fn(nullptr), cpu_affinity(0), last_cpu(0), on_cpu(0), kill_pending(0), suspend_pending(0), page_dir(0), last_exit(-1), fpu_saved(0) {
    
    memset(&context, 0, sizeof(CPUContext));
    name_buf[0] = 0;
    Initialize(id, entry_point, stack_sz, prio, thread_name);
}

Thread::~Thread() {
    Cleanup();
}

bool Thread::Initialize(uint32_t id, void* entry_point, uint32_t stack_sz, 
                       ThreadPriority prio, const char* thread_name) {
    task_id = id;
    priority = prio;
    stack_size = stack_sz;
    SetName(thread_name);
    state = TASK_READY;
    fpu_saved = 0;
    time_slice = ThreadFactory::CalculateTimeSlice(priority);
    
    // Allocate and setup stack
    if (!AllocateStack(stack_size)) {
        Logger::Log("Failed to allocate stack for thread");
        return false;
    }
    
    SetupInitialStack(entry_point);
    return true;
}

void Thread::SetName(const char* new_name) {
    // Callers often pass stack buffers; keep our own copy.
    uint32_t i = 0;
    if (new_name) {
        for (; new_name[i] && i < sizeof(name_buf) - 1; ++i) name_buf[i] = new_name[i];
    }
    name_buf[i] = 0;
    name = name_buf;
}

void Thread::Cleanup() {
    if (user_file_table) {
        Heap::Free(user_file_table);
        user_file_table = nullptr;
    }
    FreeStack();
    kos::arch::x86::tss::FreeEntryStack(entry_stack_top_);
    entry_stack_top_ = 0;
    state = TASK_TERMINATED;
}

bool Thread::PrepareEntryStack() {
    if (entry_stack_top_) return true;
    if (on_cpu) return false;
    entry_stack_top_ = kos::arch::x86::tss::AllocateEntryStack();
    return entry_stack_top_ != 0;
}

bool Thread::AllocateStack(uint32_t size) {
    if (stack_base) {
        FreeStack(); // Free existing stack
    }
    
    stack_base = (uint32_t*)Heap::Alloc(size);
    if (!stack_base) {
        stack_size = 0;
        return false;
    }
    
    stack_size = size;
    
    // Initialize stack memory
    memset(stack_base, 0, stack_size);
    
    return true;
}

void Thread::FreeStack() {
    if (stack_base) {
        Heap::Free(stack_base);
        stack_base = nullptr;
        stack_size = 0;
    }
}

void Thread::SetupInitialStack(void* entry_point) {
    if (!stack_base) return;
    
    // Initialize CPU context
    memset(&context, 0, sizeof(CPUContext));
    
    // Set up initial stack pointer (stack grows downward). The top word is
    // the return address of the entry function: if it returns, the thread
    // exits cleanly instead of jumping to garbage.
    uint32_t top = ((uint32_t)stack_base + stack_size) & ~0xFu;
    context.esp = top - sizeof(uint32_t);
    *(uint32_t*)context.esp = (uint32_t)&thread_return_trampoline;
    // Use the selectors the kernel is running with (the GDT layout is not
    // the conventional 0x08/0x10).
    uint32_t cs_sel = 0, ds_sel = 0;
    asm volatile("mov %%cs, %0" : "=r"(cs_sel));
    asm volatile("mov %%ds, %0" : "=r"(ds_sel));
    context.ss = ds_sel & 0xFFFF;
    context.cs = cs_sel & 0xFFFF;
    context.ds = ds_sel & 0xFFFF;
    context.es = ds_sel & 0xFFFF;
    context.fs = ds_sel & 0xFFFF;
    context.gs = ds_sel & 0xFFFF;
    
    // Set entry point
    context.eip = (uint32_t)entry_point;
    
    // Set initial EFLAGS (enable interrupts)
    context.eflags = 0x202;  // IF flag set
}

const char* Thread::GetStateString() const {
    return ThreadUtils::StateToString(state);
}

const char* Thread::GetPriorityString() const {
    return ThreadUtils::PriorityToString(priority);
}

void Thread::PrintInfo() const {
    TTY::Write("Thread ID: ");
    TTY::WriteHex(task_id);
    TTY::Write(" Name: ");
    TTY::Write(name);
    TTY::Write(" State: ");
    TTY::Write(GetStateString());
    TTY::Write(" Priority: ");
    TTY::Write(GetPriorityString());
    TTY::Write(" Runtime: ");
    TTY::WriteHex(total_runtime);
    TTY::Write(" ticks\n");
}

// ThreadFactory implementation

Thread* ThreadFactory::CreateThread(uint32_t id, void* entry_point, 
                                   uint32_t stack_size, ThreadPriority priority,
                                   const char* name) {
    if (!id) return nullptr; // ID space exhaustion must not allocate a recycled ID.
    Thread* thread = new Thread();
    if (!thread) {
        return nullptr;
    }
    
    if (!thread->Initialize(id, entry_point, stack_size, priority, name)) {
        delete thread;
        return nullptr;
    }
    
    return thread;
}

void ThreadFactory::DestroyThread(Thread* thread) {
    if (!thread) return;
    if (thread->reclaim_storage) {
        // Kernel delete is currently a no-op. User tasks opt into reclaiming
        // their TCB once the scheduler has dropped its stack and references.
        thread->~Thread();
        Heap::Free(thread);
    } else {
        thread->Cleanup();
        delete thread;
    }
}

bool ThreadFactory::SetupThreadStack(Thread* thread, void* entry_point) {
    if (!thread) return false;
    
    // This is handled by Thread::SetupInitialStack
    return true;
}

uint32_t ThreadFactory::CalculateTimeSlice(ThreadPriority priority) {
    switch (priority) {
        case PRIORITY_CRITICAL: return 20;
        case PRIORITY_HIGH:     return 15;
        case PRIORITY_NORMAL:   return 10;
        case PRIORITY_LOW:      return 5;
        case PRIORITY_IDLE:     return 3;
        default:               return 10;
    }
}

// ThreadUtils implementation

namespace kos::process::ThreadUtils {
    
    const char* StateToString(TaskState state) {
        switch (state) {
            case TASK_READY:      return "READY";
            case TASK_RUNNING:    return "RUNNING";
            case TASK_BLOCKED:    return "BLOCKED";
            case TASK_SLEEPING:   return "SLEEPING";
            case TASK_SUSPENDED:  return "SUSPENDED";
            case TASK_TERMINATED: return "TERMINATED";
            default:             return "UNKNOWN";
        }
    }
    
    const char* PriorityToString(ThreadPriority priority) {
        switch (priority) {
            case PRIORITY_CRITICAL: return "CRITICAL";
            case PRIORITY_HIGH:     return "HIGH";
            case PRIORITY_NORMAL:   return "NORMAL";
            case PRIORITY_LOW:      return "LOW";
            case PRIORITY_IDLE:     return "IDLE";
            default:               return "UNKNOWN";
        }
    }
    
    bool IsValidPriority(ThreadPriority priority) {
        return priority >= PRIORITY_CRITICAL && priority <= PRIORITY_IDLE;
    }
    
    bool IsValidState(TaskState state) {
        return state >= TASK_READY && state <= TASK_TERMINATED;
    }
    
    uint32_t MillisecondsToTicks(uint32_t milliseconds, uint32_t timer_frequency) {
        if (timer_frequency == 0) timer_frequency = 100; // Default 100 Hz
        uint32_t ticks = (milliseconds * timer_frequency) / 1000;
        return ticks > 0 ? ticks : 1; // Minimum 1 tick
    }
    
    uint32_t TicksToMilliseconds(uint32_t ticks, uint32_t timer_frequency) {
        if (timer_frequency == 0) timer_frequency = 100; // Default 100 Hz
        return (ticks * 1000) / timer_frequency;
    }
}