// The adaptive service's experiences, written to disk (#474,
// kernel/docs/cpu_experience.md). The service's thread hands each step over;
// a thread of its own, at low priority, writes them in batches, so that the
// disk never takes the service's time budget.
#ifndef KOS_PROCESS_CPU_EXPERIENCE_SERVICE_HPP
#define KOS_PROCESS_CPU_EXPERIENCE_SERVICE_HPP

#include <process/cpu_experience.hpp>

namespace kos { namespace process { namespace experience {

// The writer's thread; once, when the adaptive service starts
void StartWriter();

// From the adaptive service's thread only: one step, and its stop
void Submit(const adaptive::Record& r, Charge charge);
void FlushSteps();

struct State {
    bool writer = false;             // its thread exists
    Status status = Status::Closed;
    uint32_t boot = 0;
    uint32_t written = 0;            // records written since boot
    uint32_t total = 0;              // records ever written, across boots: the newest number
    uint32_t pending = 0;            // in memory, not written yet
    uint32_t waiting = 0;            // steps still waiting for their outcome
    uint32_t dropped = 0;            // lost: no room in memory, or a failed write
    uint32_t write_errors = 0;
    uint32_t segment = 0, segment_fill = 0;
    uint32_t last_write_us = 0, max_write_us = 0;
};
State Get();
void Format(const State& s, char* out, uint32_t size);

// The kernel's files, for reading the store from another thread (#476). Each
// call holds the filesystem's lock: a record being written reads as damaged.
Files& KernelFilesystem();

}}}  // namespace kos::process::experience

#endif
