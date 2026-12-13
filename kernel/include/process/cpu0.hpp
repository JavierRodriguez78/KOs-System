#ifndef KOS_PROCESS_CPU0_HPP
#define KOS_PROCESS_CPU0_HPP

// Running kernel services that are only safe on CPU 0.
//
// Programs run on any processor, but most of the kernel (terminals, file
// system, network, window manager) was written for one CPU and protects its
// data by disabling interrupts, which does not stop another CPU. Its threads
// stay on CPU 0. A program thread that calls such a service moves to CPU 0
// for the length of the call and is free again afterwards: CPU 0 hands it
// back to an idle CPU at its next tick.

#include <process/scheduler.hpp>

namespace kos {
namespace process {

// Moves the running thread to CPU 0 until the end of the scope (nests).
class Cpu0Scope {
public:
    Cpu0Scope() : prev_(g_scheduler ? g_scheduler->SetCurrentAffinity(0) : 0) {}
    ~Cpu0Scope() { if (g_scheduler && prev_ != 0) g_scheduler->SetCurrentAffinity(prev_); }
    Cpu0Scope(const Cpu0Scope&) = delete;
    Cpu0Scope& operator=(const Cpu0Scope&) = delete;
private:
    int32_t prev_;
};

// OnCpu0<&f>::Call has f's signature and runs f on CPU 0: what the tables of
// entry points for programs hold for services that need it.
template <auto F> struct OnCpu0;
template <typename R, typename... A, R (*F)(A...)>
struct OnCpu0<F> {
    static R Call(A... a) {
        Cpu0Scope on_cpu0;
        return F(a...);
    }
};

} // namespace process
} // namespace kos

#endif
