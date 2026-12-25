// The adaptive CPU service (#82, kernel/docs/cpu_adaptive.md): a kernel
// thread that runs the adaptive engine once per telemetry sample. It starts at
// boot unless /etc/services.cfg says service.cpuadapt=off. By default it
// learns (#475): the rule in charge of the background quota (#83), with tries
// of its own now and then, so that the model can learn from what follows.
// cpuadapt.mode=observe in /etc/services.cfg, or `cpuadapt observe`, leaves it
// only observing; `cpuadapt active rule|model` puts the rule or the model in
// charge without tries.
#ifndef KOS_PROCESS_CPU_ADAPTIVE_SERVICE_HPP
#define KOS_PROCESS_CPU_ADAPTIVE_SERVICE_HPP

#include <process/cpu_adaptive_pilot.hpp>
#include <services/service.hpp>

namespace kos { namespace process { namespace adaptive {

// Its entry in the Service Manager, for the configuration. It has no Tick():
// in graphics mode the desktop's loop drives those.
class AdaptiveService : public kos::services::IService {
public:
    const char* Name() const override { return "CPUADAPT"; }
    bool DefaultEnabled() const override { return true; }
    uint32_t TickIntervalMs() const override { return 0; }
    bool Start() override;                 // before multitasking: only noted
    void Stop() override;
};

// After multitasking and telemetry start: the thread, unless it is configured
// off, with the test weights until there are trained ones (#81)
void StartConfigured();

bool Start();      // true if it is running, or already was
void Stop();       // returns at once; the thread ends at its next wake-up (250 ms)

// The model the thread takes at its next wake-up. Test and Bad are for
// checking the service; #81 will bring the trained weights.
enum class ModelSource : uint8_t { None, Test, Bad, File, Learned };
void UseModel(ModelSource m);
// Weights learned in KOs (#477), from the disk: they only propose, as any
// model, until the shadow evaluation (#478)
void UseLearned(const cpumodel::Model& m);
const char* Name(ModelSource m);
// A model file of format 2 (#274), run on the GPU or the CPU (#278,
// cpu_model_runner.hpp); its absolute path
void UseModelFile(const char* path);

// Who is in charge of the background quota. Leaving Rule or Model, or stopping
// the service, restores 100% at once.
enum class Charge : uint8_t { Nobody, Rule, Model };
// explore: with the rule in charge, tries of its own (#475)
bool SetCharge(Charge c, bool explore = false);      // false: the service is off, or the model is not trained

// The shadow evaluation's (#478, cpu_shadow.md). HandOver: the model takes
// the quota, only while learning (the rule in charge with tries) and with
// learned weights that loaded. HandBack: the rule takes it again, with tries.
// The service gives it back by itself when the model fails or other weights
// come (Fallback in the state); leaving Rule or Model restores 100% at once.
bool HandOver();
bool HandBack();
enum class Fallback : uint8_t { None, Failed, NewWeights };

// What it does once started at boot: /etc/services.cfg, key cpuadapt.mode
enum class BootMode : uint8_t { Learn, Observe, Rule };
// A cpuadapt.* key of /etc/services.cfg; false if unknown
bool Configure(const char* key, const char* value);

struct State {
    Charge charge = Charge::Nobody;
    ModelSource source = ModelSource::None;     // the weights it was last given
    bool explore = false;          // learning: the rule in charge, with tries
    Fallback fallback = Fallback::None;   // why the service last gave the model's quota back itself
    uint32_t fallbacks = 0;
    PilotWhy pilot_why = PilotWhy::Off;
    PilotTotals pilot;
    bool wanted = false;           // on
    bool alive = false;            // its thread exists
    bool over_budget = false;      // it stopped itself
    cpumodel::Status model = cpumodel::Status::NoModel;
    Totals totals;
};
State Get();

// The model's last inference, for the desktop's widget
struct View {
    bool running = false;          // the service is on
    bool trained = false;
    cpumodel::Status model = cpumodel::Status::NoModel;
    uint32_t serial = 0;           // one more per inference; 0: none yet
    uint64_t at_us = 0;            // when (telemetry::NowUs)
    cpumodel::Activity activity;
    // The last step's proposals (#479), kNoProposal when none
    int8_t rule_pp = -128, model_pp = -128;
    // The last change the pilot made to the quota, and whose it was
    enum class By : uint8_t { Nobody, Rule, Model, Try };
    By changed_by = By::Nobody;
    int8_t changed_pp = 0;
    uint64_t changed_at_us = 0;
};
void GetView(View& out);

uint32_t Copy(Record* out, uint32_t max);             // oldest first
void Format(const Record& r, char* out, uint32_t size);
void Format(const State& s, char* out, uint32_t size);

}}}  // namespace kos::process::adaptive

#endif
