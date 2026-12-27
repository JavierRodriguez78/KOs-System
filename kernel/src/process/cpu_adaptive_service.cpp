// The adaptive CPU service's thread (#82). kernel/docs/cpu_adaptive.md.
//
// The quota changes in two places only: act(), while the rule or the model is
// in charge, and release(), which gives it back.
#include <process/affinity.hpp>
#include <process/cpu_adaptive_service.hpp>
#include <process/cpu_model_testdata.hpp>
#include <process/cpu_model_runner.hpp>
#include <process/cpu_quota_control.hpp>
#include <process/cpu_experience_service.hpp>
#include <process/cpu_learn_service.hpp>
#include <process/cpu_weights.hpp>
#include <process/scheduler.hpp>
#include <arch/x86/hardware/cpu/smp.hpp>
#include <console/logger.hpp>
#include <lib/stdio.hpp>

namespace smp = kos::arch::x86::smp;
using kos::console::Logger;

namespace kos { namespace process { namespace adaptive {

namespace {

constexpr uint32_t kStackBytes = 8192;
constexpr uint32_t kPollMs = 250;            // how soon it sees a new sample, or a stop
constexpr uint32_t kSilenceUs = 2000000;     // no new sample for this long: a stale step

smp::SpinLock g_lock;                        // everything below but g_engine
bool g_configured = false;
bool g_wanted = false, g_alive = false, g_over_budget = false;
bool g_restart = false;
bool g_model_pending = false;
ModelSource g_model = ModelSource::None;
char g_model_path[filemodel::kPathMax];
uint8_t g_learned[cpumodel::kWeightBytes];   // the learned weights to load, and their info
cpumodel::ModelInfo g_learned_info{};
cpumodel::Status g_model_status = cpumodel::Status::NoModel;
Totals g_totals;
Trace g_trace;
Charge g_charge = Charge::Nobody;
bool g_explore = false;
Fallback g_fallback = Fallback::None;
uint32_t g_fallbacks = 0;
BootMode g_boot_mode = BootMode::Learn;      // until /etc/services.cfg says otherwise
bool g_pilot_restart = false;
PilotWhy g_pilot_why = PilotWhy::Off;
PilotTotals g_pilot_totals;
View g_view;                                 // running and model: filled in by GetView

Engine g_engine;                             // only the thread touches these two
Pilot g_pilot;

// All the memory the service can use
static_assert(sizeof(Engine) + sizeof(Pilot) + sizeof(Trace) + kStackBytes <= 16384, "the adaptive service's memory budget");
// A step's outcome is measured as the pilot judges a change: the window after
// it left out, then kMeasureWindows windows
static_assert(experience::kHorizon == kMeasureWindows && experience::kSkip == 1, "the experience horizon (#474)");

// False: a model file's last load has not ended yet; try again later
bool load_model(ModelSource m, const char* path) {
    namespace td = cpumodel::testdata;
    if (m == ModelSource::File) {
        g_engine.ClearModel();
        if (!filemodel::Load(path)) return false;
        g_engine.SetExternal(&filemodel::Model());
        return true;
    }
    g_engine.SetExternal(nullptr);
    filemodel::Clear();
    if (m == ModelSource::None) { g_engine.ClearModel(); return true; }
    if (m == ModelSource::Test) { g_engine.LoadModel(td::kWeights, sizeof td::kWeights, td::kInfo); return true; }
    if (m == ModelSource::Learned) {
        uint8_t bytes[cpumodel::kWeightBytes];
        cpumodel::ModelInfo info;
        const uint32_t f = smp::SpinLockIrqSave(g_lock);
        for (uint32_t i = 0; i < sizeof bytes; ++i) bytes[i] = g_learned[i];
        info = g_learned_info;
        smp::SpinUnlockIrqRestore(g_lock, f);
        g_engine.LoadModel(bytes, sizeof bytes, info);
        return true;
    }
    uint8_t bad[cpumodel::kWeightBytes];
    for (uint32_t i = 0; i < sizeof bad; ++i) bad[i] = td::kWeights[i];
    bad[2] = 0xC0; bad[3] = 0x7F;                       // the first weight is a NaN
    g_engine.LoadModel(bad, sizeof bad, td::kInfo);
    return true;
}

// The normal policy at once, and the control off. g_lock held: a step that is
// halfway finds the control off, or sees that nobody is in charge.
void release() {
    if (g_charge == Charge::Nobody) return;
    g_charge = Charge::Nobody;
    g_explore = false;
    g_pilot_why = PilotWhy::Off;
    quota::SetEnabled(false);
}

// Someone in charge from the normal quota. g_lock held, after release().
void take_charge(Charge c, bool explore) {
    // A pilot takes exclusive control from manual quota/sweep.
    // Cancel any old sweep and begin at the normal quota.
    quota::SetEnabled(false);
    g_charge = c;
    g_explore = explore && c == Charge::Rule;
    g_pilot_restart = true;
    g_pilot_why = PilotWhy::Measuring;
    g_pilot_totals = PilotTotals{};
    quota::SetEnabled(true);
}

// The model's quota back to the rule, learning, by the service itself (#478)
void fall_back(Fallback why) {
    const uint32_t f = smp::SpinLockIrqSave(g_lock);
    const bool was = g_charge == Charge::Model;
    if (was) {
        release();
        take_charge(Charge::Rule, true);
        g_fallback = why;
        ++g_fallbacks;
    }
    smp::SpinUnlockIrqRestore(g_lock, f);
    if (was) Logger::LogKV("CPU adaptive control: the rule takes the quota back",
                           why == Fallback::Failed ? "failed" : "new-weights");
}

// What the pilot decided, if whoever was in charge still is
void act(Record& r, Charge charge) {
    Proposal& p = charge == Charge::Rule ? r.rule : r.model;
    const PilotAction a = g_pilot.Step(r, p);
    const uint32_t f = smp::SpinLockIrqSave(g_lock);
    if (g_charge == charge) {
        if (a.kind == PilotAction::Normal) {
            quota::SetEnabled(false);            // 100% at once, with no cooldown
            quota::SetEnabled(true);
        } else if (a.kind != PilotAction::Nothing) {
            const quota::Result done = quota::Request(a.delta_pp);      // 0 renews the lease
            const bool ok = done == quota::Result::Ok || done == quota::Result::Clamped;
            g_pilot.Done(a, ok, ok ? quota::Get().quota : 0);
            if (ok && a.delta_pp && p.delta_pp == a.delta_pp && !g_pilot.Tried()) p.outcome = Outcome::Applied;
            r.explored = g_pilot.Tried();
            if (ok && a.delta_pp) {          // for the desktop's widget (#479)
                g_view.changed_by = r.explored ? View::By::Try : charge == Charge::Rule ? View::By::Rule : View::By::Model;
                g_view.changed_pp = (int8_t)a.delta_pp;
                g_view.changed_at_us = telemetry::NowUs();
            }
        }
        g_pilot_why = g_pilot.Why();
        g_pilot_totals = g_pilot.Sum();
    }
    smp::SpinUnlockIrqRestore(g_lock, f);
    r.pilot = (uint8_t)g_pilot.Why();
    // At most one every kExploreGap windows: worth a line in the log
    if (r.explored) Logger::LogKV("CPU adaptive service: tried", a.delta_pp < 0 ? "-5" : "+5");
}

void service_entry() {
    uint32_t last_seq = 0;
    uint64_t last_step = telemetry::NowUs();
    for (;;) {
        bool load = false, restart = false, pilot_restart = false, explore = false;
        Charge charge = Charge::Nobody;
        ModelSource source = ModelSource::None;
        char path[filemodel::kPathMax];
        {
            const uint32_t f = smp::SpinLockIrqSave(g_lock);
            const bool stop = !g_wanted;
            if (stop) g_alive = false;       // from here Start() makes a new thread
            restart = g_restart;
            g_restart = false;
            charge = g_charge;
            pilot_restart = g_pilot_restart;
            explore = g_explore;
            g_pilot_restart = false;
            if (!stop && g_model_pending) {
                load = true;
                source = g_model;
                for (uint32_t i = 0; i < filemodel::kPathMax; ++i) path[i] = g_model_path[i];
                g_model_pending = false;
            }
            smp::SpinUnlockIrqRestore(g_lock, f);
            if (stop) { experience::FlushSteps(); return; }
        }
        if (restart) g_engine.Restart();
        if (pilot_restart) g_pilot.Start(explore, (uint32_t)telemetry::NowUs() | 1);
        if (load) {
            // Other weights start in shadow (#478)
            if (charge == Charge::Model) { fall_back(Fallback::NewWeights); charge = Charge::Rule; }
            const bool done = load_model(source, path);
            const uint32_t f = smp::SpinLockIrqSave(g_lock);
            if (!done && !g_model_pending) g_model_pending = true;      // unless another came meanwhile
            g_model_status = g_engine.ModelStatus();
            smp::SpinUnlockIrqRestore(g_lock, f);
        }

        telemetry::Sample s;
        const bool have = telemetry::Copy(&s, 1) != 0;
        const uint64_t t0 = telemetry::NowUs();
        if ((have && s.seq != last_seq) || t0 - last_step >= kSilenceUs) {
            // A model in charge that stopped loading: the rule takes over before it acts
            if (charge == Charge::Model && g_engine.ModelStatus() != cpumodel::Status::Ok) {
                fall_back(Fallback::Failed);
                charge = Charge::Rule;
            }
            Record r;
            g_engine.Step(have ? &s : nullptr, t0, r);
            // Waiting for the GPU is not the CPU's cost
            const uint32_t wall = (uint32_t)(telemetry::NowUs() - t0);
            const bool go_on = g_engine.Charge(r, wall > r.wait_us ? wall - r.wait_us : 0);
            if (charge != Charge::Nobody && go_on) act(r, charge);
            if (have) last_seq = s.seq;
            last_step = t0;
            // What the model did, for the desktop: a copy apart from the decision
            View shown;
            float inputs[cpumodel::kInputs];
            const bool inferred = r.model.proposed && cpumodel::Features(s, inputs) == cpumodel::Status::Ok &&
                                  cpumodel::Explain(g_engine.GetModel(), inputs, shown.activity);
            const uint32_t f = smp::SpinLockIrqSave(g_lock);
            g_trace.Push(r);
            g_totals = g_engine.Sum();
            g_model_status = g_engine.ModelStatus();
            g_view.rule_pp = r.rule.proposed ? (int8_t)r.rule.delta_pp : (int8_t)-128;
            g_view.model_pp = r.model.proposed ? (int8_t)r.model.delta_pp : (int8_t)-128;
            if (inferred) {
                g_view.activity = shown.activity;
                g_view.trained = r.model_trained != 0;
                g_view.at_us = telemetry::NowUs();
                ++g_view.serial;
            }
            if (!go_on) { g_wanted = false; g_over_budget = true; release(); }
            smp::SpinUnlockIrqRestore(g_lock, f);
            if (!go_on) Logger::Log("CPU adaptive service: over its time budget, stopped");
            // To disk, for learning (#474): after the step, outside its budget
            experience::Submit(r, charge == Charge::Rule ? experience::Charge::Rule :
                                  charge == Charge::Model ? experience::Charge::Model : experience::Charge::Nobody);
        }
        SchedulerAPI::SleepThread(kPollMs);
    }
}

AdaptiveService g_service;

void fmt_permille(char* out, uint32_t size, uint32_t v) {
    if (v == telemetry::kNone) kos::sys::snprintf(out, size, "-");
    else kos::sys::snprintf(out, size, "%u.%u", v / 10, v % 10);
}

void fmt_delta(char* out, uint32_t size, const Proposal& p) {
    if (!p.proposed) kos::sys::snprintf(out, size, "-");
    else kos::sys::snprintf(out, size, "%s%d", p.delta_pp > 0 ? "+" : "", p.delta_pp);
}

}  // namespace

bool AdaptiveService::Start() {
    g_configured = true;
    return true;
}

void AdaptiveService::Stop() { adaptive::Stop(); }

void StartConfigured() {
    if (!g_configured) return;
    // The test weights until the trainer's thread offers learned ones from the disk (#477)
    UseModel(ModelSource::Test);
    if (!adaptive::Start()) return;
    if (g_boot_mode == BootMode::Observe) return;
    const bool learn = g_boot_mode == BootMode::Learn;
    if (SetCharge(Charge::Rule, learn))
        Logger::Log(learn ? "CPU adaptive service: learning, the rule in charge with tries (cpuadapt)"
                          : "CPU adaptive service: the rule in charge (cpuadapt)");
}

bool Configure(const char* key, const char* value) {
    auto same = [](const char* a, const char* b) {
        while (*a && *a == *b) { ++a; ++b; }
        return *a == *b;
    };
    if (!same(key, "cpuadapt.mode")) return false;
    if (same(value, "learn")) g_boot_mode = BootMode::Learn;
    else if (same(value, "observe")) g_boot_mode = BootMode::Observe;
    else if (same(value, "rule")) g_boot_mode = BootMode::Rule;
    else return false;
    return true;
}

bool Start() {
    if (!g_scheduler) return false;
    uint32_t f = smp::SpinLockIrqSave(g_lock);
    if (!g_wanted) g_restart = true;
    g_wanted = true;
    g_over_budget = false;
    const bool create = !g_alive;            // else a thread about to end goes on
    g_alive = true;
    smp::SpinUnlockIrqRestore(g_lock, f);
    experience::StartWriter();
    learn::StartTrainer();                   // #476: candidates from the experiences, while idle
    if (!create) return true;
    // Normal priority on any CPU: a full background load delays it a little,
    // and it never takes the CPU from the desktop's input or the sampler
    if (g_scheduler->CreateTask((void*)&service_entry, kStackBytes, PRIORITY_NORMAL, "cpu-adaptive", nullptr, kos::process::affinity::kAny)) {
        Logger::Log("CPU adaptive service: observing (cpuadapt)");
        return true;
    }
    f = smp::SpinLockIrqSave(g_lock);
    g_wanted = g_alive = false;
    smp::SpinUnlockIrqRestore(g_lock, f);
    Logger::Log("CPU adaptive service: no thread");
    return false;
}

void Stop() {
    const uint32_t f = smp::SpinLockIrqSave(g_lock);
    g_wanted = false;
    release();
    smp::SpinUnlockIrqRestore(g_lock, f);
}

bool SetCharge(Charge c, bool explore) {
    const uint32_t f = smp::SpinLockIrqSave(g_lock);
    // Test weights are for checking the service, never for deciding; and only
    // the shadow evaluation hands the quota to the model (HandOver, #478)
    const bool ok = c == Charge::Nobody || (c == Charge::Rule && g_wanted);
    if (ok) {
        release();
        if (c != Charge::Nobody) take_charge(c, explore);
    }
    smp::SpinUnlockIrqRestore(g_lock, f);
    return ok;
}

bool HandOver() {
    const uint32_t f = smp::SpinLockIrqSave(g_lock);
    const bool ok = g_wanted && g_charge == Charge::Rule && g_explore && g_model == ModelSource::Learned &&
                    !g_model_pending && g_model_status == cpumodel::Status::Ok;
    if (ok) {
        release();
        take_charge(Charge::Model, false);
    }
    smp::SpinUnlockIrqRestore(g_lock, f);
    return ok;
}

bool HandBack() {
    const uint32_t f = smp::SpinLockIrqSave(g_lock);
    const bool ok = g_charge == Charge::Model;
    if (ok) {
        release();
        take_charge(Charge::Rule, true);
    }
    smp::SpinUnlockIrqRestore(g_lock, f);
    return ok;
}

void UseModelFile(const char* path) {
    const uint32_t f = smp::SpinLockIrqSave(g_lock);
    uint32_t n = 0;
    for (; path[n] && n + 1 < filemodel::kPathMax; ++n) g_model_path[n] = path[n];
    g_model_path[n] = 0;
    g_model = ModelSource::File;
    g_model_pending = true;
    smp::SpinUnlockIrqRestore(g_lock, f);
}

const char* Name(ModelSource m) {
    switch (m) {
        case ModelSource::None: return "none";
        case ModelSource::Test: return "test";
        case ModelSource::Bad: return "bad";
        case ModelSource::File: return "file";
        case ModelSource::Learned: return "learned";
    }
    return "?";
}

void UseLearned(const cpumodel::Model& m) {
    uint8_t bytes[cpumodel::kWeightBytes];
    weights::Raw(m, bytes);
    const uint32_t f = smp::SpinLockIrqSave(g_lock);
    for (uint32_t i = 0; i < sizeof bytes; ++i) g_learned[i] = bytes[i];
    g_learned_info = m.info;
    g_model = ModelSource::Learned;
    g_model_pending = true;
    smp::SpinUnlockIrqRestore(g_lock, f);
}

void UseModel(ModelSource m) {
    const uint32_t f = smp::SpinLockIrqSave(g_lock);
    g_model = m;
    g_model_pending = true;
    smp::SpinUnlockIrqRestore(g_lock, f);
}

State Get() {
    State s;
    const uint32_t f = smp::SpinLockIrqSave(g_lock);
    s.wanted = g_wanted;
    s.alive = g_alive;
    s.over_budget = g_over_budget;
    s.model = g_model_status;
    s.charge = g_charge;
    s.source = g_model;
    s.explore = g_explore;
    s.fallback = g_fallback;
    s.fallbacks = g_fallbacks;
    s.pilot_why = g_pilot_why;
    s.pilot = g_pilot_totals;
    s.totals = g_totals;
    smp::SpinUnlockIrqRestore(g_lock, f);
    return s;
}

void GetView(View& out) {
    const uint32_t f = smp::SpinLockIrqSave(g_lock);
    out = g_view;
    out.running = g_wanted;
    out.model = g_model_status;
    smp::SpinUnlockIrqRestore(g_lock, f);
}

uint32_t Copy(Record* out, uint32_t max) {
    const uint32_t f = smp::SpinLockIrqSave(g_lock);
    const uint32_t n = g_trace.Copy(out, max);
    smp::SpinUnlockIrqRestore(g_lock, f);
    return n;
}

void Format(const Record& r, char* out, uint32_t size) {
    char cpu[12], bg[12], quota[12], p95[12], frame[12], rule[8], model[8];
    fmt_permille(cpu, sizeof cpu, r.cpu_permille);
    fmt_permille(bg, sizeof bg, r.background_permille);
    fmt_permille(quota, sizeof quota, r.quota_permille < 0 ? telemetry::kNone : (uint32_t)r.quota_permille);
    if (r.input_p95_us == telemetry::kNone) kos::sys::snprintf(p95, sizeof p95, "-");
    else kos::sys::snprintf(p95, sizeof p95, "%u", r.input_p95_us);
    if (r.frame_us == telemetry::kNone) kos::sys::snprintf(frame, sizeof frame, "-");
    else kos::sys::snprintf(frame, sizeof frame, "%u", r.frame_us);
    fmt_delta(rule, sizeof rule, r.rule);
    fmt_delta(model, sizeof model, r.model);
    kos::sys::snprintf(out, size,
        "seq=%u sample=%s age_ms=%u cpus=%u cpu_pct=%s ready=%u input=%u p95_us=%s frames=%u frame_us=%s ram_free_kib=%u ram_total_kib=%u "
        "bg_pct=%s bg_units=%u quota=%s rule=%s why=%s rule_outcome=%s model=%s model_status=%s model_version=%u "
        "trained=%u model_outcome=%s pilot=%s explored=%u cost_us=%u run=%s place=%s gpu_wait_us=%u gpu_busy_pct=%u.%u",
        r.seq, Name(r.input), r.age_ms, (uint32_t)r.cpus, cpu, r.ready_tasks, r.input_events, p95, r.frames, frame, r.ram_free_kib,
        r.ram_total_kib, bg, r.background_units, quota, rule, Name(r.why), Name(r.rule.outcome), model,
        Name(r.model_status), r.model_version, (uint32_t)r.model_trained, Name(r.model.outcome), Name((PilotWhy)r.pilot), (uint32_t)r.explored, r.cost_us,
        Name(r.run), r.place == PlaceWhy::NoModel ? "-" : Name(r.place), r.wait_us,
        r.gpu_busy_permille / 10, r.gpu_busy_permille % 10);
}

void Format(const State& s, char* out, uint32_t size) {
    const Totals& t = s.totals;
    const uint32_t steps = t.steps ? t.steps : 1;
    kos::sys::snprintf(out, size,
        "mode=%s pilot=%s lowered=%u raised=%u confirmed=%u reverted=%u refused=%u tries=%u tries_kept=%u on=%u running=%u over_budget_stop=%u model=%s weights=%s steps=%u stale=%u incomplete=%u "
        "rule_lower=%u rule_raise=%u rule_keep=%u rule_rejected=%u model_lower=%u model_raise=%u model_keep=%u "
        "model_rejected=%u both=%u agree=%u over_budget=%u mean_cost_us=%u max_cost_us=%u",
        s.charge == Charge::Rule ? (s.explore ? "learn" : "rule") : s.charge == Charge::Model ? "model" : "observe",
        Name(s.pilot_why), s.pilot.lowered, s.pilot.raised, s.pilot.confirmed, s.pilot.reverted, s.pilot.refused,
        s.pilot.tries, s.pilot.tries_kept,
        (uint32_t)s.wanted, (uint32_t)s.alive, (uint32_t)s.over_budget, Name(s.model), Name(s.source), t.steps, t.stale, t.incomplete,
        t.rule.lower, t.rule.raise, t.rule.keep, t.rule.rejected, t.model.lower, t.model.raise, t.model.keep,
        t.model.rejected, t.both, t.agree, t.over_budget, (uint32_t)t.cost_us / steps, t.max_cost_us);
}

}}}  // namespace kos::process::adaptive

// For the Service Manager's list of built-in services
kos::services::IService* GetCpuAdaptiveService() { return &kos::process::adaptive::g_service; }
