// Training the CPU model inside KOs, its thread (#476). kernel/docs/cpu_learn.md.
#include <process/affinity.hpp>
#include <process/cpu_learn_service.hpp>
#include <process/cpu_experience_service.hpp>
#include <process/cpu_adaptive_service.hpp>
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
bool g_now = false, g_stop = false, g_rollback = false, g_eval_now = false;

// The thread's only: fixed, and counted at compile time
experience::Entry g_entries[kWindow];
Row g_rows[kWindow];
Trainer g_trainer;
// The shadow evaluation's (#478), the same thread's
int8_t g_labels[kWindow];
uint16_t g_load_of[kWindow];
cpumodel::Model g_loaded;                    // the weights offered to the service
bool g_have_loaded = false;
shadow::Judge g_judge;
shadow::Since g_since;
uint32_t g_after = 0;                        // the newest record already judged
adaptive::PilotTotals g_pilot_at;            // the pilot's totals at the last evaluation
uint32_t g_fallbacks_seen = 0;
static_assert(sizeof(g_entries) + sizeof(g_rows) + sizeof(Trainer) + 2 * sizeof(cpumodel::Model) +
              sizeof(g_labels) + sizeof(g_load_of) <= 256 * 1024,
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

// A CRC as 8 hex digits: the kernel's snprintf has no field width
struct Hex8 {
    char s[9];
    explicit Hex8(uint32_t v) {
        for (int i = 7; i >= 0; --i, v >>= 4) s[i] = "0123456789abcdef"[v & 15];
        s[8] = 0;
    }
};

void publish_shadow(bool in_charge) {
    update([&](State& s) {
        s.verdict = g_judge.Last();
        s.why = g_judge.LastWhy();
        s.in_charge = in_charge;
        s.wins = g_judge.Wins();
        s.need = g_judge.Need();
        s.losses = g_judge.Losses();
        s.evaluations = g_judge.Evaluations();
        s.takes = g_judge.Takes();
        s.gives = g_judge.Gives();
    });
}

uint32_t since_then(uint32_t now, uint32_t then) { return now >= then ? now - then : now; }

void log_change(const char* what, shadow::Why why, const shadow::Score& sc) {
    char line[160];
    kos::sys::snprintf(line, sizeof line, "CPU adaptive control: %s (%s: model error %u, rule %u, thousandths of a step, %u records)",
                       what, shadow::Name(why), sc.model_err_milli, sc.rule_err_milli, sc.scored);
    Logger::Log(line);
}

// The model's quota given back by the service itself: the judge follows
void follow_service() {
    const adaptive::State a = adaptive::Get();
    update([&](State& s) { s.in_charge = a.charge == adaptive::Charge::Model; });
    if (a.fallbacks == g_fallbacks_seen) return;
    g_fallbacks_seen = a.fallbacks;
    g_judge.Changed(false, a.fallback == adaptive::Fallback::Failed ? shadow::Why::Failed : shadow::Why::NewWeights);
    g_pilot_at = a.pilot;
    publish_shadow(false);
}

// One evaluation of the weights offered: the rule's proposals against theirs
void evaluate(bool asked) {
    if (!g_have_loaded) {
        if (asked) Logger::Log("CPU shadow evaluation: no learned weights");
        return;
    }
    uint32_t bad = 0;
    const int32_t n = ReadNewest(experience::KernelFilesystem(), g_entries, kWindow, bad);
    if (n <= 0) return;
    Label(g_entries, (uint32_t)n, g_labels, g_load_of);
    const shadow::Score sc = Evaluate(g_entries, (uint32_t)n, g_labels, g_loaded, g_since, g_after);
    const adaptive::State a = adaptive::Get();
    const bool in_charge = a.charge == adaptive::Charge::Model;
    // The pilot's totals start again when the quota changes hands
    const uint32_t confirmed = since_then(a.pilot.confirmed, g_pilot_at.confirmed);
    const uint32_t reverted = since_then(a.pilot.reverted, g_pilot_at.reverted);
    const shadow::Event ev = g_judge.Step(sc, in_charge, confirmed, reverted);
    if (g_judge.Last() != shadow::Verdict::Waiting) {
        g_after = sc.last_number;            // judged: the next evaluation takes newer records
        g_pilot_at = a.pilot;
        update([&](State& s) { s.score = sc; });
    }
    bool now_in_charge = in_charge;
    if (ev == shadow::Event::TakeControl && adaptive::HandOver()) {
        g_judge.Changed(true, shadow::Why::Better);
        g_pilot_at = adaptive::PilotTotals{};
        now_in_charge = true;
        log_change("the model takes the quota", shadow::Why::Better, sc);
    } else if (ev == shadow::Event::GiveBack) {
        const shadow::Why why = g_judge.LastWhy();
        // Unless someone else took it meanwhile (cpuadapt observe, rule)
        if (adaptive::HandBack()) {
            log_change("the rule takes the quota back", why, sc);
            g_judge.Changed(false, why);
        }
        g_pilot_at = adaptive::PilotTotals{};
        now_in_charge = false;
    }
    publish_shadow(now_in_charge);
    if (asked) {
        char line[160];
        kos::sys::snprintf(line, sizeof line, "CPU shadow evaluation: %s (model error %u, rule %u, %u records), wins %u/%u",
                           shadow::Name(g_judge.Last()), sc.model_err_milli, sc.rule_err_milli, sc.scored,
                           g_judge.Wins(), g_judge.Need());
        Logger::Log(line);
    }
}

// The learned weights on disk to the adaptive service: the learned, else the
// previous, else it keeps the test weights. Logged, and in the state.
void offer(const char* why) {
    weights::Loaded how;
    how.recovered = g_state.weights.recovered;
    cpumodel::Model m;
    const bool ok = weights::Load(experience::KernelFilesystem(), m, how);
    if (ok) {
        // In shadow from the next record (#478): the service loads them at its next wake-up
        g_loaded = m;
        telemetry::Sample s;
        g_since.boot = experience::Get().boot;
        g_since.seq = (telemetry::Copy(&s, 1) ? s.seq : 0) + 2;
        g_after = 0;
        g_judge.Reset();
        adaptive::UseLearned(m);
    }
    g_have_loaded = ok;
    publish_shadow(false);
    update([&](State& s) { s.weights = how; s.weights_loaded = ok; });
    char line[160];
    if (ok)
        kos::sys::snprintf(line, sizeof line, "CPU model weights (%s): %s, version %u, crc %s (learned file: %s)", why,
                           weights::Name(how.source), how.model_version, Hex8(how.checksum).s, cpumodel::StatusName(how.learned));
    else
        kos::sys::snprintf(line, sizeof line, "CPU model weights (%s): the test weights (learned file: %s, previous: %s)",
                           why, cpumodel::StatusName(how.learned), cpumodel::StatusName(how.previous));
    Logger::Log(line);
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
    // One more than any weights it has had, on disk or in memory: versions grow across boots
    const uint32_t version = (g_state.candidate > g_state.weights.model_version ? g_state.candidate
                                                                              : g_state.weights.model_version) + 1;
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
    // Kept on disk, and offered to the service in place of the last (#477)
    const bool saved = weights::Save(experience::KernelFilesystem(), m);
    update([&](State& s) { if (saved) ++s.saves; else ++s.save_errors; });
    if (!saved) Logger::Log("CPU model weights: the candidate could not be saved");
    offer("saved");
    char line[96];
    kos::sys::snprintf(line, sizeof line, "CPU model training: candidate %u from %u rows, accuracy %u.%u%%",
                       version, d.rows, acc / 10, acc % 10);
    Logger::Log(line);
}

void trainer_entry() {
    // A replacement cut short is finished first, then the weights at boot
    const bool recovered = weights::Recover(experience::KernelFilesystem());
    update([&](State& s) { s.weights.recovered = recovered; });
    offer("boot");
    const uint64_t start = telemetry::NowUs();
    uint64_t last = 0, minute_start = start, last_eval = start;
    uint32_t written_at_last = 0, minute_cpu = 0;
    bool ran = false;
    for (;;) {
        SchedulerAPI::SleepThread(kPollMs);
        take(g_stop);                            // nothing to stop between runs
        if (take(g_rollback)) {
            cpumodel::Model m;
            const bool ok = weights::Rollback(experience::KernelFilesystem(), m);
            update([&](State& s) { if (ok) ++s.rollbacks; else ++s.rollback_errors; });
            if (ok) offer("rolled back");
            else Logger::Log("CPU model weights: no valid previous weights to go back to");
        }
        follow_service();
        const bool asked = take(g_now);
        const uint64_t now = telemetry::NowUs();
        const bool eval_asked = take(g_eval_now);
        if (eval_asked || now - last_eval >= (uint64_t)shadow::kEvalSeconds * 1000000) {
            last_eval = now;
            evaluate(eval_asked);
        }
        const uint32_t written = experience::Get().written;
        // Once there are weights, a new candidate only when they are not good enough (#478)
        const bool in_charge = adaptive::Get().charge == adaptive::Charge::Model;
        const bool wanted = !g_have_loaded || g_judge.RetrainDue(in_charge);
        const bool due = asked ||
            (wanted && (!ran ? now - start >= (uint64_t)kFirstRunS * 1000000
                             : now - last >= (uint64_t)kPeriodS * 1000000 && written - written_at_last >= kNewRecords));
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
    if (!g_scheduler->CreateTask((void*)&trainer_entry, kStackBytes, PRIORITY_LOW, "cpu-learn", nullptr, kos::process::affinity::kAny)) {
        update([](State& s) { s.thread = false; });
        Logger::Log("CPU model training: no thread");
    }
}

void TrainNow() {
    const uint32_t f = smp::SpinLockIrqSave(g_lock);
    g_now = true;
    smp::SpinUnlockIrqRestore(g_lock, f);
}

void EvaluateNow() {
    const uint32_t f = smp::SpinLockIrqSave(g_lock);
    g_eval_now = true;
    smp::SpinUnlockIrqRestore(g_lock, f);
}

void RollBack() {
    const uint32_t f = smp::SpinLockIrqSave(g_lock);
    g_rollback = true;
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
        "epoch=%u/%u batches=%u/%u accuracy=%u.%u batch_us=%u max_batch_us=%u minute_cpu_ms=%u train_waits=%u "
        "weights_from=%s weights_version=%u weights_crc=%s learned_file=%s previous_file=%s recovered=%u "
        "saves=%u save_errors=%u rollbacks=%u rollback_errors=%u "
        "shadow=%s control_why=%s wins=%u/%u losses=%u evaluations=%u takes=%u gives=%u "
        "scored=%u rule_err=%u model_err=%u agree=%u",
        Name(s.status), s.runs, s.candidate, d.rows, d.loads, d.bad, d.by_label[0], d.by_label[1], d.by_label[2],
        d.by_label[3], d.by_label[4], s.epoch, kEpochs, s.batches, s.total_batches, s.accuracy_permille / 10,
        s.accuracy_permille % 10, s.last_batch_us, s.max_batch_us, s.minute_cpu_us / 1000, s.waits,
        s.weights_loaded ? weights::Name(s.weights.source) : "test", s.weights.model_version, Hex8(s.weights.checksum).s,
        cpumodel::StatusName(s.weights.learned), cpumodel::StatusName(s.weights.previous), (uint32_t)s.weights.recovered,
        s.saves, s.save_errors, s.rollbacks, s.rollback_errors,
        shadow::Name(s.verdict), shadow::Name(s.why), s.wins, s.need, s.losses,
        s.evaluations, s.takes, s.gives, s.score.scored, s.score.rule_err_milli, s.score.model_err_milli, s.score.agree);
}

}}}  // namespace kos::process::learn
