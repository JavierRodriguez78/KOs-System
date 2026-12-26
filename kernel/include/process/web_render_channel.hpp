#pragma once
// KOs Browser's channel to its isolated renderer (#171, phase 2;
// kos/web_render_ipc.h, kernel/docs/browser-renderer-ipc.md).
//
// One channel per running browser. The browser's KOS_SC_WEB_IPC_OPEN starts a
// new document generation and asks its launcher (a kernel thread, in
// Scheduler::WaitUser) for a fresh renderer process: Pump stops the previous
// one and starts the embedded renderer image with no grants. Messages and the
// one pending frame are copied through kernel buffers; the kernel checks
// sizes, directions and the generation, never the contents.
#include <process/user_process.hpp>

namespace kos::process {
class Scheduler;
namespace web_ipc {

constexpr uint32_t kChannels = 2;   // browsers running at once

// Syscalls (user_syscall.cpp); the caller's role comes from the scheduler
int32_t Dispatch(uint32_t op, uint32_t a, uint32_t b, uint32_t c);

// The browser's launcher, while it waits for the browser (thread context)
void Pump(Scheduler& scheduler, uint32_t browser);
// The browser has ended: stop its renderer and free the channel
void Close(Scheduler& scheduler, uint32_t browser);
}
}
