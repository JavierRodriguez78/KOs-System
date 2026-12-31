#pragma once

#ifndef KOS_SERVICES_JOURNAL_SERVICE_HPP
#define KOS_SERVICES_JOURNAL_SERVICE_HPP

#include "service.hpp"
#include <arch/x86/hardware/cpu/smp.hpp>


namespace kos {
    namespace services {
        // Journal service: keeps the kernel log in /var/log/system.log.
        //
        // log() may run in any context (interrupt handlers included): it only
        // copies the line into a ring, under a spinlock that disables
        // interrupts. Tick() runs in the service-manager thread and appends
        // what the ring holds to the file in one write, so the filesystem is
        // never entered from log(). Lines logged before the filesystem is
        // mounted wait in the ring (the oldest go first when it fills).
        class JournalService : public IService {
            public:
                JournalService();
                ~JournalService() override;

                const char* Name() const override { return "JOURNAL"; }
                bool Start() override;
                void Stop() override;
                void Tick() override;
                uint32_t TickIntervalMs() const override { return 1000; }

                void log(const char* message);
                // Write what the ring holds to /var/log/system.log now
                void Flush();
                // Move system.log to system.old and start a new file
                void Rotate();

                static constexpr const char* kLogDir = "/var/log";
                static constexpr const char* kLogPath = "/var/log/system.log";
                static constexpr const char* kOldPath = "/var/log/system.old";
                static constexpr uint32_t kRotateBytes = 256u * 1024u;

            private:
                static constexpr int kRingEntries = 128;
                static constexpr int kEntryBytes = 160;
                // One line in the file: "[ssssss.mmm] " + text + '\n'
                static constexpr int kLineBytes = kEntryBytes + 16;

                struct Entry {
                    uint32_t ms;               // uptime when logged
                    char text[kEntryBytes];
                };

                bool ensureLogFile();
                void writeBootHeader();
                uint32_t takeBatch();

                kos::arch::x86::smp::SpinLock ringLock;
                Entry ring[kRingEntries];
                uint32_t ringHead = 0;         // next slot to fill
                uint32_t ringCount = 0;
                uint32_t dropped = 0;          // lost to a full ring since the last flush

                // Filled by takeBatch(), written by Flush(); only the service
                // thread touches it (its stack is 4 KiB: keep this off it)
                char batch[kRingEntries * kLineBytes + 64];

                volatile uint32_t flushing = 0; // one Flush() at a time
                bool dirReady = false;
                bool headerWritten = false;
                bool writeFailed = false;      // logged once, then quiet
                uint32_t fileBytes = 0;        // size of system.log as we know it
        };
    } // namespace services
} // namespace kos
#endif // KOS_SERVICES_JOURNAL_SERVICE_HPP
