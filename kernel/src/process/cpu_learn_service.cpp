// Training the CPU model inside KOs, its thread (#476). kernel/docs/cpu_learn.md.
#include <process/cpu_learn_service.hpp>
#include <process/cpu_experience_service.hpp>
#include <process/cpu_telemetry.hpp>
#include <process/scheduler.hpp>
#include <arch/x86/hardware/cpu/smp.hpp>
#include <console/logger.hpp>
#include <lib/stdio.hpp>

namespace smp = kos::arch::x86::smp;
using kos::console::Logger;

namespace kos { namespace process { namespace learn {

namespace {

constexpr uint32_t kStackBytes = 16384;      // FAT32's reads, and a batch's gradients
constexpr uint32_t kPollMs = 1000;
constexpr uint64_t kMinuteUs = 60000000;

smp::SpinLock g_lock;                        // the state, the candidate and the requests
State g_state;
cpumodel::Model g_candidate;
bool g_now = false, g_stop = false;

// The thread's only: fixed, and counted at compile time
experience::Entry g_entries[kWindow];
Row g_rows[kWindow];
Trainer g_trainer;
static_assert(sizeof(g_entries) + sizeof(g_rows) + sizeof(Trainer) + sizeof(cpumodel::Model) <= 256 * 1024,
              "the trainer's memory budget");

bool idle() {
    telemetry::Sample s;
    if (!telemetry::Copy(&s, 1)) return false;
    return s.complete && s.cpu_permille != telemetry::kNone && s.cpu_permille <= kIdlePermille;
}

template <typename F> void update(F f) {
    const uint32_t flags = smp::SpinLockIrqSave(g_lock);
    f(g_state);
    smp::SpinUnlockIrqRestore(g_lock, flags);
}

bool take(bool& flag) {
    const uint32_t f = smp::SpinLockIrqSave(g_lock);
    const bool v = flag;
    flag = false;
    smp::SpinUnlockIrqRestore(g_lock, f);
    return v;
}

// One run: read, label, train while idle. The candidate changes only at the end.
void run(uint32_t& minute_cpu, uint64_t& minute_start) {
    update([](State& s) { s.status = Status::Reading; s.epoch = s.batches = s.total_batches = 0; });
    uint32_t bad = 0;
    const int32_t n = ReadNewest(experience::KernelFilesystem(), g_entries, kWindow, bad);
    Dataset d;
    const Status built = n < 0 ? Status::NoStore : Build(g_entries, (uint32_t)n, bad, g_rows, d);
    update([&](State& s) { s.data = d; if (built != Status::Idle) s.status = built; });
    if (built != Status::Idle) return;

    g_trainer.Start(g_rows, d.rows, (uint32_t)telemetry::NowUs() | 1);
    update([](State& s) { s.status = Status::Training; s.total_batches = g_trainer.TotalBatches(); });
    for (;;) {
        if (take(g_stop)) { update([](State& s) { s.status = Status::Idle; }); return; }
        const uint64_t now = telemetry::NowUs();
        if (now - minute_start >= kMinuteUs) { minute_start = now; minute_cpu = 0; }
        if (minute_cpu >= kCpuPerMinuteUs || !idle()) {
            update([](State& s) { ++s.waits; });
            SchedulerAPI::SleepThread(kPollMs);
            continue;
        }
        const uint64_t t0 = telemetry::NowUs();
        const bool more = g_trainer.Step();
        // Wall time: an upper bound of its CPU time, if something ran meanwhile
        const uint32_t dt = (uint32_t)(telemetry::NowUs() - t0);
        minute_cpu += dt;
        update([&](State& s) {
            s.epoch = g_trainer.Epoch();
            s.batches = g_trainer.Batches();
            s.last_batch_us = dt;
            if (dt > s.max_batch_us) s.max_batch_us = dt;
            s.minute_cpu_us = minute_cpu;
        });
        if (!more) break;
        SchedulerAPI::SleepThread(kBatchGapMs);
    }
    cpumodel::Model m;
    const uint32_t version = g_state.runs + 1;
    if (!g_trainer.Done() || !g_trainer.Weights(m, version)) {
        update([](State& s) { s.status = Status::NotFinite; });
        Logger::Log("CPU model training: a weight became NaN or infinite, nothing kept");
        return;
    }
    const uint32_t acc = (uint32_t)(Accuracy(m, g_rows, d.rows) * 1000.0 + 0.5);
    const uint32_t f = smp::SpinLockIrqSave(g_lock);
    g_candidate = m;
    g_state.candidate = version;
    g_state.accuracy_permille = acc;
    ++g_state.runs;
    g_state.status = Status::Done;
    smp::SpinUnlockIrqRestore(g_lock, f);
    char line[96];
    kos::sys::snprintf(line, sizeof line, "CPU model training: candidate %u from %u rows, accuracy %u.%u%%",
                       version, d.rows, acc / 10, acc % 10);
    Logger::Log(line);
}

void trainer_entry() {
    const uint64_t start = telemetry::NowUs();
    uint64_t last = 0, minute_start = start;
    uint32_t written_at_last = 0, minute_cpu = 0;
    bool ran = false;
    for (;;) {
        SchedulerAPI::SleepThread(kPollMs);
        take(g_stop);                            // nothing to stop between runs
        const bool asked = take(g_now);
        const uint64_t now = telemetry::NowUs();
        const uint32_t written = experience::Get().written;
        const bool due = asked ||
            (!ran ? now - start >= (uint64_t)kFirstRunS * 1000000
                  : now - last >= (uint64_t)kPeriodS * 1000000 && written - written_at_last >= kNewRecords);
        if (!due) continue;
        if (!idle()) {
            update([](State& s) { ++s.waits; });
            if (asked) { const uint32_t f = smp::SpinLockIrqSave(g_lock); g_now = true; smp::SpinUnlockIrqRestore(g_lock, f); }
            continue;
        }
        run(minute_cpu, minute_start);
        ran = true;
        last = telemetry::NowUs();
        written_at_last = written;
    }
}

}  // namespace

void StartTrainer() {
    const uint32_t f = smp::SpinLockIrqSave(g_lock);
    const bool create = !g_state.thread;
    g_state.thread = true;
    smp::SpinUnlockIrqRestore(g_lock, f);
    if (!create || !g_scheduler) return;
    // Low priority on any CPU: anything else that wants the CPU goes first
    if (!g_scheduler->CreateTask((void*)&trainer_entry, kStackBytes, PRIORITY_LOW, "cpu-learn", nullptr, -1)) {
        update([](State& s) { s.thread = false; });
        Logger::Log("CPU model training: no thread");
    }
}

void TrainNow() {
    const uint32_t f = smp::SpinLockIrqSave(g_lock);
    g_now = true;
    smp::SpinUnlockIrqRestore(g_lock, f);
}

void StopRun() {
    const uint32_t f = smp::SpinLockIrqSave(g_lock);
    g_stop = true;
    smp::SpinUnlockIrqRestore(g_lock, f);
}

State Get() {
    const uint32_t f = smp::SpinLockIrqSave(g_lock);
    const State s = g_state;
    smp::SpinUnlockIrqRestore(g_lock, f);
    return s;
}

bool Candidate(cpumodel::Model& out) {
    const uint32_t f = smp::SpinLockIrqSave(g_lock);
    const bool ok = g_state.candidate != 0;
    if (ok) out = g_candidate;
    smp::SpinUnlockIrqRestore(g_lock, f);
    return ok;
}

void Format(const State& s, char* out, uint32_t size) {
    const Dataset& d = s.data;
    kos::sys::snprintf(out, size,
        "train=%s train_runs=%u candidate=%u train_rows=%u train_loads=%u train_bad=%u labels=%u/%u/%u/%u/%u "
        "epoch=%u/%u batches=%u/%u accuracy=%u.%u batch_us=%u max_batch_us=%u minute_cpu_ms=%u train_waits=%u",
        Name(s.status), s.runs, s.candidate, d.rows, d.loads, d.bad, d.by_label[0], d.by_label[1], d.by_label[2],
        d.by_label[3], d.by_label[4], s.epoch, kEpochs, s.batches, s.total_batches, s.accuracy_permille / 10,
        s.accuracy_permille % 10, s.last_batch_us, s.max_batch_us, s.minute_cpu_us / 1000, s.waits);
}

}}}  // namespace kos::process::learn
