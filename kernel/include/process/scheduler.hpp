     
#ifndef __KOS__PROCESS__SCHEDULER_H
#define __KOS__PROCESS__SCHEDULER_H

#include <process/cpu_quota.hpp>
#include <common/types.hpp>
#include <kos/user_process_monitor.h>
#include <kos/user_mqueue.h>
#include <kos/user_account_admin.h>
#include <memory/memory.hpp>
#include <process/thread.h>
#include <process/user_process.hpp>
#if defined(KOS_RING3_TCP_TEST) || defined(KOS_RING3_DNS_TEST)
#include <process/user_network_grant.hpp>
#endif
#include <lib/libc/proc.h>
#include <arch/x86/hardware/cpu/smp.hpp>

using namespace kos::common;
namespace kos::process::telemetry { struct Counters; }
struct kos_sched_stats;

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
        struct UserFaultStatus {
            uint32_t vector;
            uint32_t error;
            uint32_t instruction;
            uint32_t address;   // CR2 for #PF only
        };

        constexpr uint32_t kUserConsoleCapacity = 1024;
        enum class UserConsoleResult { Ok, NoHandle, Full, Again };

        class Scheduler {
        private:
            Thread* current_task[kos::arch::x86::smp::kMaxCpus];  // running task per CPU
            kos::arch::x86::smp::SpinLock lock;
            Thread* ready_queues[5];          // Priority-based ready queues (one per priority)
            Thread* ready_queue_tails[5];     // Tail pointers for each priority queue
            Thread* sleeping_tasks;           // List of sleeping tasks
            Thread* all_tasks;                // Every live task (linked via all_next)
            uint32_t reaper_tid = 0;
            Thread* zombie_tasks;             // Terminated tasks awaiting reaping (via next)
            uint32_t next_task_id;          // For generating unique task IDs
            volatile uint32_t current_tick; // Current timer tick count
            TimerHandler* timer_handler;    // Timer interrupt handler
            bool scheduling_enabled;        // Whether preemptive scheduling is active
            // The background CPU quota (#78, cpu_quota.hpp), under `lock`
            kos::process::quota::QuotaBudget bg_budget;
            uint32_t RunningBackground() const;

            // Reserved before a child runs: reporting a fault needs no
            // allocation. Only the creating thread can collect the result.
            struct UserCompletion {
                bool account_requested = false;
                kos_account_request_t account_request{};
                uint32_t parent = 0, child = 0;
                bool faulted = false, exited = false, cancelled = false, reaped = false, console = false;
                uint8_t exit_code = 0, exit_cpu = 0, echo_started = 0;
                bool trace_retried = false;
                bool cpu_admin_requested = false;
                uint8_t gpu_compute_state = 0; // 0 fresh, 1 queued, 2 running, 3 result, 4 consumed
                bool web_render_request = false; // the browser asked for a new renderer (web_ipc::Pump)
                kos_gpu_compute_reply_t gpu_compute_reply{};
                uint32_t output_size = 0, exit_ticks = 0;
                uint32_t exit_migrations = 0, exit_cpu_mask = 0;   // #324
                uint32_t end_tick = 0;   // PIT tick from which it could run no more (0: still could)
                char output[kUserConsoleCapacity]{};
                UserFaultStatus fault{};
                UserProcessContext context{};
                kos_user_exec_request_t exec_request{};
                uint8_t input_head = 0, input_size = 0;
                uint8_t input[32]{};
            };
            static constexpr uint32_t kMaxUserCompletions = 32;
            UserCompletion user_completions[kMaxUserCompletions]{};

            // Measurement per CPU (#320, kos/sched_stats.h), under `lock`
            struct CpuCounters {
                uint32_t switches = 0, runs = 0, migrations_in = 0;
                uint32_t ready_samples = 0, ready_eligible = 0, ready_pinned = 0, stranded = 0;
                uint32_t wake_local = 0, wake_remote = 0, ipi_received = 0;
                uint32_t affinity_moves = 0, handovers = 0;
                uint32_t placed = 0;   // ready threads placed on this CPU (#322)
            };
            CpuCounters cpu_counters[kos::arch::x86::smp::kMaxCpus]{};
            // At a tick: count the ready threads this CPU may and may not run
            void SampleReadyLocked(uint32_t cpu);

            // Internal helpers (call with interrupts disabled)
            void AddToReadyQueue(Thread* task);
            Thread* PeekHighestPriorityTask(Thread* exclude, uint32_t cpu) const;
            static bool CanRunOn(const Thread* t, uint32_t cpu) {
                return t->cpu_affinity < 0 || (uint32_t)t->cpu_affinity == cpu;
            }
            // CPU 0 runs every kernel thread: threads free to run anywhere
            // go to another CPU first if one is idle. Returns that CPU, or -1.
            int32_t IdleOtherCpu(uint32_t cpu) const;
            // A thread placed on CPU 0 (no other CPU was idle) is CPU 0's.
            bool LeaveForOtherCpu(const Thread* t, uint32_t cpu) const {
                return cpu == 0 && t->cpu_affinity < 0 && t->placed_cpu != 0 &&
                       t->priority != PRIORITY_IDLE && IdleOtherCpu(cpu) >= 0;
            }
            // Placement (#322, process/placement.hpp). A free ready thread
            // placed on another CPU is left to it while that CPU is about to
            // take it: idle, or running a less important thread (it got the
            // wake-up IPI). Otherwise any CPU may run it, as before.
            bool LeaveForPlacedCpu(const Thread* t, uint32_t cpu) const;
            // Whether `cpu` will switch to `t` on a wake-up IPI
            bool WouldTake(uint32_t cpu, const Thread* t) const;
            // Choose the CPU for `t`; `creator` (the thread asking) is not
            // counted. kWake: created or woken, by the loads now
            // (placement::ChooseCpu). kRequeue: preempted, stays unless
            // another CPU is less loaded (ChooseCpuToRequeue, #323). kLife:
            // pinned for life (Ring 3 at start), by the live Ring 3 threads
            // pinned to each CPU. Lock held.
            enum class PlaceFor { kWake, kRequeue, kLife };
            int32_t PlaceLocked(const Thread* t, const Thread* creator, PlaceFor why) const;
            uint32_t Lock();                // spinlock + interrupts off; returns EFLAGS
            void Unlock(uint32_t flags);
            void UnlockKeepIrqOff();
            uint32_t Preempt(uint32_t cpu, uint32_t esp);
            // `t` starts running on `cpu`: last CPU, migrations, and the
            // pin of a migratable Ring 3 thread (#324). Lock held.
            void NoteRunLocked(Thread* t, uint32_t cpu);
            bool RemoveFromReadyQueues(Thread* task);
            bool RemoveFromSleeping(Thread* task);
            void UnlinkFromAll(Thread* task);
            bool QueueZombie(Thread* task);
            int32_t RetireOtherLocked(Thread* task);
            // A program can run no more: note when, and its CPU time
            void NoteEndLocked(const Thread* task);
            // The browser started by `launcher` ended: so do its renderers,
            // there and then. Returns a mask of CPUs to wake.
            uint32_t RetireWebRenderersLocked(uint32_t launcher);
            uint32_t RetireCpuLoads(bool expired_only, uint32_t uid);
            int32_t ControlUserLocked(uint32_t tid, uint32_t uid, uint32_t actor_tid,
                                      uint32_t operation, int32_t& wake_cpu);
            void StopUserLocked(Thread* task);
            void ResumeUserLocked(Thread* task);
            static void ReaperEntry();
            void RunReaper();
            void ProcessSleepingTasks();
            void SetSliceFor(Thread* task);
            // `next` starts running on `cpu`: it keeps what is left of its
            // slice (a spent one is refilled), and if it is less important
            // than ready threads whose slice was spent there, those have
            // given their turn (#326). Lock held.
            void TakeTurnLocked(Thread* next, uint32_t cpu);
            uint32_t SwitchTo(Thread* next, uint32_t esp, uint32_t cpu);
            void RaiseSwitch();             // Software interrupt -> OnYieldInterrupt
            bool CanSwitchNow() const;

        public:
            Scheduler();
            ~Scheduler();

            // Core scheduling functions
            // affinity: a CPU index, affinity::kAny or affinity::kCpu0
            // (process/affinity.hpp): always stated, never a default (#321).
            // start=false leaves the task SUSPENDED (ResumeTask starts it).
            Thread* CreateTask(void* entry_point, uint32_t stack_size, ThreadPriority priority,
                           const char* name, void* user_arg, int32_t affinity, bool start = true);
            // Kernel-only bootstrap; pinned to a single online CPU, or to the
            // one placement chooses now if `cpu` is affinity::kPlaceAtStart. On
            // success takes the caller's sole reference to an inactive
            // isolated directory. On failure it remains caller-owned.
            uint32_t CreateUserTask(uint32_t pd, uint32_t ip, uint32_t user_top, const char* name,
                                     bool grant_console, uint32_t cpu,
                                     const UserProcessContext* context = nullptr);
            uint32_t AllocateTaskId();
            // Turn the code currently executing (the boot path of a CPU) into a schedulable task.
            void AdoptCurrentContext(Thread* boot_thread, uint32_t cpu = 0);
            void Schedule();                // Switch to next ready task
            void Yield();                   // Voluntarily give up CPU
            void TerminateCurrentTask();
            void BlockCurrentTask();
            // Block unless *word == value, checked under the scheduler's
            // lock: a waker that stores `value` and then calls UnblockTask
            // cannot be missed (#323)
            void BlockCurrentTaskUnless(const volatile uint32_t* word, uint32_t value);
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
            bool StartReaper();
            bool HasOtherReadyTask();
            // Counters per CPU and a census of threads by affinity (#320)
            void ReadSchedStats(kos_sched_stats& out);
            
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
            uint32_t OnUserSleep(uint32_t esp, uint32_t ticks);
            // A migratable thread's syscall that only CPU 0 may serve, made
            // on another CPU, its frame already rewound to the int: switch
            // it out for CPU 0. 0 when it is not migratable or on CPU 0.
            uint32_t OnUserCpu0Syscall(uint32_t esp);
            bool GetOwnedProcessSnapshot(kos_user_monitor_info_t& info);
            bool GetTopPanelTarget(int32_t& terminal, uint32_t& window, uint32_t& parent_id);
            bool IsCurrentUserFrame(uint32_t esp) const;
            // Uses the already-captured CPL3 frame; never raises a nested
            // yield interrupt. Zero means no verified user context.
            uint32_t OnUserFault(uint32_t esp, uint32_t vector, uint32_t error, uint32_t address);
            // Nonblocking, one-shot, and only visible to the parent after
            // reaping. General-purpose process waiting is a later API.
            bool TakeUserFault(uint32_t child, UserFaultStatus& status);
            uint32_t OnUserExit(uint32_t esp, uint8_t code);
            bool TakeUserExit(uint32_t child, uint8_t& code, char* output,
                              uint32_t capacity, uint32_t& written, uint8_t* cpu = nullptr,
                              uint32_t* ticks = nullptr, uint32_t* migrations = nullptr,
                              uint32_t* cpu_mask = nullptr);
            ChildWait WaitUser(uint32_t child, uint32_t timeout_ticks, char* output,
                               uint32_t capacity, ChildStatus& status,
                               UserOutputSink sink = nullptr, void* sink_ctx = nullptr,
                               kos_user_exec_request_t* exec_request = nullptr,
                               void (*compute)(Scheduler&, uint32_t) = nullptr,
                               kos_account_request_t* account_request = nullptr);
            bool CanRequestUserExec();
            int32_t SubmitAccountAdmin(const kos_account_request_t& request);
            void RetireSessionChildren(uint32_t uid, uint32_t epoch);
            bool ConsumeCpuRecordGrant(uint32_t seconds);
            bool SubmitCpuAdminGrant();
            bool ConsumeCursorGrant(uint32_t operation);
            uint32_t ConsumeMouseGrant(kos_mouse_request_t request);
            int32_t CpuLoadStep(uint32_t report);
            uint32_t CancelCpuLoads(uint32_t uid);
            void ExpireCpuLoads();
            int32_t SubmitUserExec(const kos_user_exec_request_t& request);
            bool GetUserBuildTarget(char (&target)[KOS_SC_CWD_CAPACITY], uint32_t& uid);
            bool CanAdminReadFiles();
            // The certificate store grant of the current Ring 3 process (#620)
            bool GetCertGrant(uint8_t& grant, char (&name)[20]);
            bool IsCurrentWebRenderer();
            // KOs Browser and its renderers (process/web_render_channel.hpp)
            WebIpcRole GetWebIpcRole(uint32_t& self, uint32_t& generation, uint32_t& channel);
            bool RequestWebRenderer();                    // the current browser
            bool TakeWebRendererRequest(uint32_t child);  // its launcher
            bool WebRendererGone(uint32_t child);
            // Stops a renderer at once, from any thread (the browser leaving
            // its document): only a process started as a renderer
            bool StopWebRenderer(uint32_t renderer);
            // CPU time (timer ticks) and address space of a task, for KOs
            // Browser's per-document metrics (#173). A program that ended
            // keeps its CPU time, with page_dir 0, and the PIT tick it ended
            // at (end_tick, 0 while it can run); false if unknown.
            bool GetTaskUsage(uint32_t task_id, uint32_t& runtime_ticks, uint32_t& page_dir,
                              uint32_t* end_tick = nullptr);
            bool GetChildIdentity(uint32_t child, uint32_t& uid, uint32_t& gid);  // its parent
            int32_t SubmitWebRendererReply(const char* bytes, uint32_t count);
            bool GetCurrentUserProcessInfo(kos_user_process_info_t& info);
            bool GetCurrentUserIdentity(kos_user_identity_t& identity);
            bool GetCurrentPipeSession(uint32_t& uid,uint32_t& epoch);
            bool GetCurrentMqSession(uint32_t& uid,uint32_t& epoch);
            int32_t SendCurrentMq(const kos_mq_send_t& request);
            int32_t ReceiveCurrentMq(kos_mq_receive_t& request);
#if defined(KOS_RING3_TCP_TEST) || defined(KOS_RING3_DNS_TEST)
            UserNetworkGrant GetUserNetworkGrant(uint32_t operation);
#endif
            bool CanReadUserMacStatus();
            // ipinfo: copies the report of the caller's launch (false: no grant)
            bool ReadUserIpinfo(kos_ipinfo_t* out);
            bool ReadUserGpuReport(kos_gpu_report_t* out);
            int32_t SubmitGpuCompute(const kos_gpu_compute_request_t& req);
            int32_t PollGpuCompute(kos_gpu_compute_reply_t& reply);
            bool TakeGpuCompute(uint32_t child, kos_gpu_compute_request_t& req);
            bool GpuComputeAlive(uint32_t child);
            void CompleteGpuCompute(uint32_t child, const kos_gpu_compute_reply_t& reply);
            uint32_t ClaimUserEcho(bool start, bool trace, uint32_t destination, uint32_t method, uint8_t& ttl, uint32_t& map);
            int32_t CancelUserWithGrant(uint32_t pid);
            int32_t ControlUserWithGrant(uint32_t pid, uint32_t operation);
            uint32_t SnapshotUserProcesses(kos_proc_t* output, uint32_t capacity);
            int32_t ControlUserProcess(uint32_t tid, bool has_credential, uint32_t uid, int32_t operation);
            void AbandonUserCompletion(uint32_t child);
            bool RouteUserKey(int32_t terminal, uint32_t window, uint8_t key);
            int32_t ReadUserConsole();
            UserConsoleResult AppendUserConsole(const char* bytes, uint32_t count);
            uint32_t OnWakeIpi(uint32_t esp);        // smp::kWakeVector
            // After an interrupt switched stacks: the previous thread may now
            // run elsewhere (or be reaped, or stopped as requested).
            void FinishSwitch();
            void EnablePreemption();
            void DisablePreemption();

            // Context switching helpers
            void SaveContextFromInterrupt(Thread* task, uint32_t esp);
            uint32_t RestoreContextToInterrupt(Thread* task);

            // Getters
            Thread* GetCurrentTask() const { return current_task[kos::arch::x86::smp::CurrentCpu()]; }
            Thread* GetCurrentTaskOn(uint32_t cpu) const { return current_task[cpu]; }
            bool IsSchedulingEnabled() const { return scheduling_enabled; }
            uint32_t GetCurrentTick() const { return current_tick; }

            // Tasks waiting in the ready queues, the CPUs' idle threads not
            // counted (CPU telemetry)
            uint32_t CountReadyTasks();
            void ReadCpuTelemetryCounters(telemetry::Counters& out);
            // The background CPU quota (#78): set it (permille, held for
            // `lease_ticks`; kNormal = no limit), and read it back. Only
            // quota::QuotaControl (cpu_quota.cpp) should set it.
            void SetBackgroundQuota(uint32_t permille, uint32_t lease_ticks);
            void GetBackgroundQuota(uint32_t& permille, uint32_t& ticks_left, uint32_t& expirations);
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