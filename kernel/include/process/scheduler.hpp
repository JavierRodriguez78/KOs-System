     
#ifndef __KOS__PROCESS__SCHEDULER_H
#define __KOS__PROCESS__SCHEDULER_H

#include <common/types.hpp>
#include <memory/memory.hpp>
#include <process/thread.h>
#include <arch/x86/hardware/cpu/smp.hpp>

using namespace kos::common;

namespace kos {
    namespace process {

        // Forward declaration
        class Scheduler;

        // Timer interrupt handler for preemptive scheduling
        class TimerHandler {
        private:
            Scheduler* scheduler;
            uint32_t quantum_ticks;         // Time slice duration in timer ticks
            
        public:
            TimerHandler(Scheduler* sched, uint32_t quantum = 10);
            void HandleTimerInterrupt(uint32_t esp);
            void SetQuantum(uint32_t quantum) { quantum_ticks = quantum; }
        };

        // Priority scheduler with real context switches, for one or more CPUs.
        //
        // Every switch happens on an interrupt frame: the timer IRQ (PIT on
        // CPU 0, local-APIC timer on the others) preempts, and
        // Yield/Sleep/Block/Exit raise a software interrupt (kYieldVector).
        // The ready queues are shared by all CPUs and protected by `lock`
        // (taken with interrupts disabled). A thread is picked only by a CPU
        // its affinity allows, and never while `on_cpu` says it is still
        // running, or still on its stack, somewhere else.
        class Scheduler {
        private:
            Thread* current_task[kos::arch::x86::smp::kMaxCpus];  // running task per CPU
            kos::arch::x86::smp::SpinLock lock;
            Thread* ready_queues[5];          // Priority-based ready queues (one per priority)
            Thread* ready_queue_tails[5];     // Tail pointers for each priority queue
            Thread* sleeping_tasks;           // List of sleeping tasks
            Thread* all_tasks;                // Every live task (linked via all_next)
            Thread* zombie_tasks;             // Terminated tasks awaiting reaping (via next)
            uint32_t next_task_id;          // For generating unique task IDs
            volatile uint32_t current_tick; // Current timer tick count
            TimerHandler* timer_handler;    // Timer interrupt handler
            bool scheduling_enabled;        // Whether preemptive scheduling is active

            // Internal helpers (call with interrupts disabled)
            void AddToReadyQueue(Thread* task);
            Thread* PeekHighestPriorityTask(Thread* exclude, uint32_t cpu) const;
            static bool CanRunOn(const Thread* t, uint32_t cpu) {
                return t->cpu_affinity < 0 || (uint32_t)t->cpu_affinity == cpu;
            }
            // CPU 0 runs every kernel thread: threads free to run anywhere
            // go to another CPU first if one is idle. Returns that CPU, or -1.
            int32_t IdleOtherCpu(uint32_t cpu) const;
            bool LeaveForOtherCpu(const Thread* t, uint32_t cpu) const {
                return cpu == 0 && t->cpu_affinity < 0 && t->priority != PRIORITY_IDLE && IdleOtherCpu(cpu) >= 0;
            }
            uint32_t Lock();                // spinlock + interrupts off; returns EFLAGS
            void Unlock(uint32_t flags);
            void UnlockKeepIrqOff();
            uint32_t Preempt(uint32_t cpu, uint32_t esp);
            bool RemoveFromReadyQueues(Thread* task);
            bool RemoveFromSleeping(Thread* task);
            void UnlinkFromAll(Thread* task);
            void ProcessSleepingTasks();
            void SetSliceFor(Thread* task);
            uint32_t SwitchTo(Thread* next, uint32_t esp, uint32_t cpu);
            void RaiseSwitch();             // Software interrupt -> OnYieldInterrupt
            bool CanSwitchNow() const;

        public:
            Scheduler();
            ~Scheduler();

            // Core scheduling functions
            // affinity: CPU index or -1 for any. start=false leaves the task
            // SUSPENDED (ResumeTask starts it).
            Thread* CreateTask(void* entry_point, uint32_t stack_size = 4096, 
                           ThreadPriority priority = PRIORITY_NORMAL, const char* name = "unnamed",
                           void* user_arg = nullptr, int32_t affinity = 0, bool start = true);
            uint32_t AllocateTaskId();
            // Turn the code currently executing (the boot path of a CPU) into a schedulable task.
            void AdoptCurrentContext(Thread* boot_thread, uint32_t cpu = 0);
            void Schedule();                // Switch to next ready task
            void Yield();                   // Voluntarily give up CPU
            void TerminateCurrentTask();
            void BlockCurrentTask();
            void UnblockTask(uint32_t task_id);

            // Advanced thread control
            bool SuspendTask(uint32_t task_id);
            bool ResumeTask(uint32_t task_id);
            bool KillTask(uint32_t task_id);
            bool SleepTask(uint32_t task_id, uint32_t milliseconds);
            bool SetTaskPriority(uint32_t task_id, ThreadPriority new_priority);
            bool SetTaskAffinity(uint32_t task_id, int32_t cpu);
            // Sets the running thread's affinity (CPU index or -1) and, if it
            // is on a CPU it may no longer use, moves it before returning.
            // Returns the previous affinity. Thread context only.
            int32_t SetCurrentAffinity(int32_t cpu);
            bool IsAlive(uint32_t task_id);   // exists and has not terminated
            // Free terminated tasks. Must run in normal thread context.
            void ReapZombies();
            bool HasOtherReadyTask() const;
            
            // Thread information
            Thread* FindTask(uint32_t task_id);
            uint32_t GetTaskCount() const;
            uint32_t GetTaskCountByState(TaskState state) const;
            void PrintTaskList() const;
            Thread* GetAllTasks() const { return all_tasks; }

            // Interrupt integration (return the ESP to resume with)
            uint32_t OnTimerTick(uint32_t esp);      // CPU 0 (PIT): advances the global tick
            uint32_t OnCpuTimerTick(uint32_t esp);   // other CPUs (local APIC timer)
            uint32_t OnYieldInterrupt(uint32_t esp);
            uint32_t OnWakeIpi(uint32_t esp);        // smp::kWakeVector
            // After an interrupt switched stacks: the previous thread may now
            // run elsewhere (or be reaped, or stopped as requested).
            void FinishSwitch();
            void EnablePreemption();
            void DisablePreemption();

            // Context switching helpers
            void SaveContextFromInterrupt(CPUContext* context, uint32_t esp);
            uint32_t RestoreContextToInterrupt(CPUContext* context);

            // Getters
            Thread* GetCurrentTask() const { return current_task[kos::arch::x86::smp::CurrentCpu()]; }
            Thread* GetCurrentTaskOn(uint32_t cpu) const { return current_task[cpu]; }
            bool IsSchedulingEnabled() const { return scheduling_enabled; }
            uint32_t GetCurrentTick() const { return current_tick; }

            // Public accessor for ready queues
            Thread* GetReadyQueue(int prio) const { return ready_queues[prio]; }
            Thread* GetReadyQueueTail(int prio) const { return ready_queue_tails[prio]; }    

            // Public accessor for sleeping tasks
            Thread* GetSleepingTasks() const { return sleeping_tasks; }
        };

        // Global scheduler instance
        extern Scheduler* g_scheduler;

        // API functions for applications
        namespace SchedulerAPI {
            uint32_t CreateThread(void* entry_point, uint32_t stack_size = 4096, 
                                ThreadPriority priority = PRIORITY_NORMAL, const char* name = "unnamed");
            void YieldThread();
            void ExitThread();
            void SleepThread(uint32_t milliseconds);
            bool SuspendThread(uint32_t thread_id);
            bool ResumeThread(uint32_t thread_id);
            bool KillThread(uint32_t thread_id);
            bool SetThreadPriority(uint32_t thread_id, ThreadPriority priority);
            bool SetThreadAffinity(uint32_t thread_id, int32_t cpu);
            uint32_t GetCurrentThreadId();
            uint32_t GetThreadCount();
        }

    } // namespace process
} // namespace kos

#endif // __KOS__PROCESS__SCHEDULER_H