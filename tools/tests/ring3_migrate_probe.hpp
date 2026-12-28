#pragma once
// Ring 3 migration (#324): many migratable processes at once, repeated moves
// between CPUs, kills while they run elsewhere, and reuse. Built with
// -DKOS_RING3_MIGRATE_TEST=ON; tools/ring3_paging_test.py ISO --migrate
// boots it with 1 and 4 vCPUs. The program (ring3_migrate_probe.S) checks
// its registers, x87 state, page and stack after every preemption.
#include <common/panic.hpp>
#include <console/logger.hpp>
#include <lib/serial.hpp>
#include <lib/stdio.hpp>
#include <memory/paging.hpp>
#include <memory/heap.hpp>
#include <memory/pmm.hpp>
#include <process/affinity.hpp>
#include <process/scheduler.hpp>

extern "C" const uint8_t kos_ring3_migrate_begin[], kos_ring3_migrate_end[];

// "mXYZ": X the round, Y the process, Z a check letter; all printable
static inline uint32_t Tag(uint32_t round, uint32_t i) {
    return 'm' | ('0' + round) << 8 | ('a' + i) << 16 | ('A' + (round * 7 + i) % 26) << 24;
}

static void RunRing3MigrateProbe() {
    namespace smp = kos::arch::x86::smp;
    using namespace kos::memory;
    using namespace kos::process;
    auto& scheduler = *g_scheduler;
    const auto cpus = smp::OnlineCount();
    KASSERT(cpus == smp::DetectedCount() && (cpus == 1 || cpus == 4));
    constexpr uint32_t kRounds = 24;               // ROUNDS in the program
    const auto spaces = AddressSpace::Count();
    constexpr uint32_t code = AddressSpace::kProgramBase;
    constexpr uint32_t data = code + PAGE_SIZE;
    constexpr uint32_t stack = data + 2 * PAGE_SIZE;
    const auto size = (uint32_t)kos_ring3_migrate_end - (uint32_t)kos_ring3_migrate_begin;
    KASSERT(size > 0 && size < PAGE_SIZE);
    uint32_t free_after_warmup = 0, heap_used_after_warmup = 0;
    virt_addr_t heap_end_after_warmup = 0;
    uint32_t total_migrations = 0, most_cpus = 0, finished = 0, killed = 0;
    for (unsigned round = 0; round < 3; ++round) {
        struct Job { uint32_t id, cookie, tag; bool kill; } jobs[12]{};
        const uint32_t count = cpus * 3;
        for (uint32_t i = 0; i < count; ++i) {
            const auto pd = AddressSpace::CreateUser();
            const uint32_t cookie = 31 + round * 16 + i;
            KASSERT(pd && AddressSpace::MapUserPages(pd, code, 1, false));
            KASSERT(AddressSpace::MapUserPages(pd, data, 1, true));
            KASSERT(AddressSpace::MapUserPages(pd, stack, 1, true));
            KASSERT(AddressSpace::InitializeUserPage(pd, code, kos_ring3_migrate_begin, size));
            // The cookie, then a printable tag of its own the program
            // copies to its output (the console filters other bytes)
            const uint32_t page[5] = {cookie, 0, 0, 0, Tag(round, i)};
            KASSERT(AddressSpace::InitializeUserPage(pd, data, page, sizeof(page)));
            const auto id = scheduler.CreateUserTask(pd, code, stack + PAGE_SIZE, "ring3-migrate", true,
                                                     affinity::kMigrate);
            KASSERT(id);
            // The second round kills a third of them while they run
            jobs[i] = {id, cookie, Tag(round, i), round == 1 && i % 3 == 0};
        }
        if (round == 1) {
            SchedulerAPI::SleepThread(150);
            for (auto& job : jobs) if (job.id && job.kill) KASSERT(scheduler.KillTask(job.id));
        }
        uint32_t remaining = count;
        for (uint32_t attempt = 0; remaining && attempt < 400; ++attempt) {
            SchedulerAPI::SleepThread(40);
            scheduler.ReapZombies();
            for (auto& job : jobs) {
                if (!job.id) continue;
                UserFaultStatus fault{};
                KASSERT(!scheduler.TakeUserFault(job.id, fault));
                if (job.kill) {
                    ChildStatus status{};
                    char out[kRounds * 4];
                    const auto r = scheduler.WaitUser(job.id, 1, out, sizeof(out), status);
                    if (r == ChildWait::TimedOut) continue;
                    KASSERT(r == ChildWait::Cancelled || (r == ChildWait::Exited && status.code == job.cookie));
                    ++killed;
                } else {
                    uint8_t exit_code = 0, cpu = 255;
                    char out[kRounds * 4];
                    uint32_t written = 0, runtime = 0, migrations = 0, mask = 0;
                    if (!scheduler.TakeUserExit(job.id, exit_code, out, sizeof(out), written, &cpu, &runtime,
                                                &migrations, &mask))
                        continue;
                    if (exit_code != job.cookie || written != sizeof(out) || cpu >= cpus) {
                        char why[120];
                        kos::sys::snprintf(why, sizeof(why), "ring3-migrate: exit %u (cookie %u) written %u cpu %u\n",
                                           exit_code, job.cookie, written, cpu);
                        kos::lib::serial_write(why);
                    }
                    // State, page, stack and every uaccess copy were its own
                    KASSERT(exit_code == job.cookie && written == sizeof(out) && cpu < cpus);
                    for (uint32_t k = 0; k < written; k += 4)
                        KASSERT(*reinterpret_cast<const uint32_t*>(out + k) == job.tag);
                    KASSERT(mask && !(mask >> cpus) && (mask & (1u << cpu)));
                    if (cpus == 1) KASSERT(migrations == 0);
                    uint32_t visited = 0;
                    for (uint32_t c = 0; c < cpus; ++c) visited += (mask >> c) & 1u;
                    if (visited > most_cpus) most_cpus = visited;
                    total_migrations += migrations;
                    ++finished;
                }
                job.id = 0;
                --remaining;
            }
        }
        KASSERT(!remaining && AddressSpace::Count() == spaces);
        if (!round) {
            free_after_warmup = PMM::FreeFrames();
            heap_end_after_warmup = Heap::End();
            heap_used_after_warmup = Heap::Used();
        }
        const auto free_now = PMM::FreeFrames();
        const auto heap_pages = (Heap::End() - heap_end_after_warmup) / PAGE_SIZE;
        char trace[128];
        kos::sys::snprintf(trace, sizeof(trace), "ring3-migrate: round %u, free %u vs %u, heap pages %u, heap live %u vs %u",
                           round, free_now, free_after_warmup, (uint32_t)heap_pages,
                           Heap::Used(), heap_used_after_warmup);
        kos::console::Logger::Log(trace);
        KASSERT(free_now + heap_pages == free_after_warmup);
        KASSERT(Heap::Used() == heap_used_after_warmup);
    }
    // With more than one CPU the processes really moved, repeatedly
    if (cpus > 1) KASSERT(total_migrations >= finished && most_cpus >= 3);
    char line[160];
    kos::sys::snprintf(line, sizeof(line),
                       "ring3-migrate: cpus=%u finished=%u killed=%u migrations=%u most_cpus=%u\n",
                       cpus, finished, killed, total_migrations, most_cpus);
    kos::lib::serial_write(line);
    kos::console::Logger::Log("ring3-migrate: moves at user boundaries + x87 + uaccess + kills + reuse PASS");
}
