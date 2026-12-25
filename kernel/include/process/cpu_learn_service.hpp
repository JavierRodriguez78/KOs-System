// Training the CPU model inside KOs (#476, kernel/docs/cpu_learn.md): a
// thread at low priority that, while the computer is idle, reads the newest
// experiences, labels them and trains the 6-8-5 model a batch at a time. What
// it makes is a candidate, kept in memory: it decides nothing (#478).
#ifndef KOS_PROCESS_CPU_LEARN_SERVICE_HPP
#define KOS_PROCESS_CPU_LEARN_SERVICE_HPP

#include <process/cpu_learn.hpp>
#include <process/cpu_weights.hpp>
#include <process/cpu_shadow.hpp>

namespace kos { namespace process { namespace learn {

// Decided before measuring
constexpr uint32_t kFirstRunS = 120;          // after boot, before the first run
constexpr uint32_t kPeriodS = 900;            // between runs, at least
constexpr uint32_t kNewRecords = 300;         // and this many records written since the last
constexpr uint32_t kIdlePermille = 500;       // CPU use of the last sample, at most, to train
constexpr uint32_t kBatchGapMs = 20;          // sleep between batches
constexpr uint32_t kCpuPerMinuteUs = 3000000; // its own CPU time in any minute, at most: 5% of a CPU

// The thread; once, when the adaptive service starts
void StartTrainer();
// A run as soon as the computer is idle, without waiting for kPeriodS
void TrainNow();
// Ends a run between two batches; the candidate it had stays
void StopRun();
// Back to the previous learned weights (#477), at the thread's next wake-up
void RollBack();
// A shadow evaluation (#478) at the thread's next wake-up, logged
void EvaluateNow();

struct State {
    bool thread = false;
    Status status = Status::Idle;
    uint32_t runs = 0;               // runs finished with a candidate
    Dataset data;                    // of the last run read
    uint32_t epoch = 0, batches = 0, total_batches = 0;
    uint32_t accuracy_permille = 0;  // of the candidate, on its rows
    uint32_t last_batch_us = 0, max_batch_us = 0;
    uint32_t minute_cpu_us = 0;      // its CPU time in the current minute
    uint32_t waits = 0;              // times it waited for the computer to be idle
    uint32_t candidate = 0;          // the candidate's model version; 0: none
    // The learned weights on disk (#477)
    weights::Loaded weights;         // what was offered to the adaptive service
    bool weights_loaded = false;     // false: none valid, it keeps the test weights
    uint32_t saves = 0, save_errors = 0, rollbacks = 0, rollback_errors = 0;
    // The shadow evaluation (#478, cpu_shadow.md) of the weights offered
    shadow::Verdict verdict = shadow::Verdict::None;
    shadow::Why why = shadow::Why::None;     // of the last change of hands
    bool in_charge = false;                  // the model has the quota
    uint32_t wins = 0, need = shadow::kWins, losses = 0, evaluations = 0, takes = 0, gives = 0;
    shadow::Score score;                     // of the last evaluation
};
State Get();
// The candidate, if there is one
bool Candidate(cpumodel::Model& out);
void Format(const State& s, char* out, uint32_t size);

}}}  // namespace kos::process::learn

#endif
