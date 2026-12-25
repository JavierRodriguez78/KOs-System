#ifndef __KOS__CONSOLE__LOGGER_H
#define __KOS__CONSOLE__LOGGER_H

#include <common/types.hpp>
#include <console/tty.hpp>
#include <arch/x86/hardware/rtc/rtc.hpp>
#include <lib/libc/string.h>
#include <lib/serial.hpp>

using namespace kos::common;
using namespace kos::console;
using namespace kos::arch::x86::hardware::rtc;


namespace kos {
    
    namespace console {

        class Logger {
    
            public:
                // Column where the '[' of the status should appear (0-based columns)
                // On 80x25 VGA, 70 aligns near the right side while leaving room for " [ OK ]"
                static const int STATUS_COL = 70;
                // Global debug flag
                static bool s_debugEnabled;
                // When true, suppress output to TTY (used to hide boot logs from GUI terminal)
                static bool s_mutedTTY;
                static volatile uint32_t s_mutedWord;    // the flag the TTY writers check (MuteTTY)
                static volatile uint32_t s_ttyWriters;   // TTY writes in progress

                // Enable/disable debug logging
                static inline void SetDebugEnabled(bool en) { s_debugEnabled = en; }
                static inline bool IsDebugEnabled() { return s_debugEnabled; }
                // Prints: [YYYY-MM-DD HH:MM:SS] message\n
                static void Log(const char* msg) {
                    if (msg) {
                        kos::lib::serial_write(msg);
                        kos::lib::serial_write("\n");
                    }
                    if (!BeginTTY()) { // Still forward to journal, but skip TTY
                        extern void LogToJournal(const char* message);
                        LogToJournal(msg);
                        return;
                    }
                    kos::arch::x86::hardware::rtc::DateTime dt; kos::arch::x86::hardware::rtc::RTC::Read(dt);
                    printTs(dt);
                    TTY::Write((const int8_t*)" ");
                    TTY::Write((const int8_t*)msg);
                    TTY::PutChar('\n');
                    EndTTY();
                    // Forward log to JournalService for journald-like persistence
                    extern void LogToJournal(const char* message);
                    LogToJournal(msg);
                }

                // Debug-level logs (printed only if s_debugEnabled)
                static inline void Debug(const char* msg) {
                    if (!s_debugEnabled) return;
                    Log(msg);
                }

                static inline void DebugKV(const char* key, const char* value) {
                    if (!s_debugEnabled) return;
                    LogKV(key, value);
                }
            
                static inline void DebugRaw(const char* msg) {
                    if (!s_debugEnabled) return;
                    LogRaw(msg);
                }

                static void LogKV(const char* key, const char* value) {
                    if (key) {
                        kos::lib::serial_write(key);
                        kos::lib::serial_write(": ");
                        kos::lib::serial_write(value ? value : "(null)");
                        kos::lib::serial_write("\n");
                    }
                    if (!BeginTTY()) {
                        extern void LogToJournalKV(const char* key, const char* value);
                        LogToJournalKV(key, value);
                        return;
                    }
                    DateTime dt; 
                    RTC::Read(dt);
                    printTs(dt);
                    TTY::Write((const int8_t*)" ");
                    TTY::Write((const int8_t*)key);
                    TTY::Write((const int8_t*)": ");
                    TTY::Write((const int8_t*)value);
                    TTY::PutChar('\n');
                    EndTTY();
                    // Forward log to JournalService
                    extern void LogToJournalKV(const char* key, const char* value);
                    LogToJournalKV(key, value);
                }

                static void LogRaw(const char* msg) {
                    if (!BeginTTY()) return;
                    TTY::Write((const int8_t*)msg);
                    EndTTY();
                }

                // Linux-like status at end of the line: [ OK ] or [FAIL]
                // Usage: LogStatus("Initializing ...", true/false)
                static void LogStatus(const char* msg, bool ok) {
                        if (msg) {
                            kos::lib::serial_write(msg);
                            kos::lib::serial_write(ok ? " [ OK ]\n" : " [FAIL]\n");
                        }
                        if (!BeginTTY()) {
                            extern void LogToJournalStatus(const char* msg, bool ok);
                            LogToJournalStatus(msg, ok);
                            return;
                        }
                        DateTime dt;
                        RTC::Read(dt);
                        printTs(dt);
                        TTY::Write((const int8_t*)" ");
                        TTY::Write((const int8_t*)msg);
                        int col = 21 + 1 + (int)strlen(msg);
                        int pad = STATUS_COL - col;
                        if (pad < 1) pad = 1;
                        for (int i = 0; i < pad; ++i) TTY::PutChar(' ');
                        if (ok) {
                            TTY::Write((const int8_t*)" [");
                            TTY::SetColor(10, 0);
                            TTY::Write((const int8_t*)" OK ");
                            TTY::SetAttr(0x07);
                            TTY::Write((const int8_t*)"]\n");
                        } else {
                            TTY::Write((const int8_t*)" [");
                            TTY::SetColor(12, 0);
                            TTY::Write((const int8_t*)"FAIL");
                            TTY::SetAttr(0x07);
                            TTY::Write((const int8_t*)"]\n");
                        }
                        EndTTY();
                        // Forward status log to JournalService
                        extern void LogToJournalStatus(const char* msg, bool ok);
                        LogToJournalStatus(msg, ok);
                }

            private:
            public: // control API (kept simple)
            // Muting waits for the TTY writes already past their check: once it
            // returns, no log line can land on the screen (the text login
            // clears it right after, #499). xchg and lock-prefixed counts are
            // full barriers, so either a writer sees the flag or this sees the
            // writer. Bounded, in case a writer was preempted on this CPU.
            static inline void MuteTTY(bool m) {
                uint32_t v = m ? 1u : 0u;
                __asm__ __volatile__("xchgl %0, %1" : "+r"(v), "+m"(s_mutedWord) :: "memory");
                s_mutedTTY = m;
                if (!m) return;
                for (uint32_t spins = 0; s_ttyWriters && spins < 50000000u; ++spins)
                    __asm__ __volatile__("pause" ::: "memory");
            }
            static inline bool BeginTTY() {
                __asm__ __volatile__("lock incl %0" : "+m"(s_ttyWriters) :: "memory");
                if (!s_mutedWord) return true;
                EndTTY();
                return false;
            }
            static inline void EndTTY() {
                __asm__ __volatile__("lock decl %0" : "+m"(s_ttyWriters) :: "memory");
            }
            static void write2(uint8_t v) {
                char b[3];
                b[0] = '0' + (v / 10);
                b[1] = '0' + (v % 10);
                b[2] = 0;
                TTY::Write((const int8_t*)b);
            }
            static void write4(uint16_t v) {
                char b[5];
                b[0] = '0' + ((v / 1000) % 10);
                b[1] = '0' + ((v / 100) % 10);
                b[2] = '0' + ((v / 10) % 10);
                b[3] = '0' + (v % 10);
                b[4] = 0;
                TTY::Write((const int8_t*)b);
            }
            static void printTs(const DateTime& dt) {
                TTY::Write((const int8_t*)"[");
                write4(dt.year);
                TTY::Write((const int8_t*)"-");
                write2(dt.month);
                TTY::Write((const int8_t*)"-");
                write2(dt.day);
                TTY::Write((const int8_t*)" ");
                write2(dt.hour);
                TTY::Write((const int8_t*)":");
                write2(dt.minute);
                TTY::Write((const int8_t*)":");
                write2(dt.second);
                TTY::Write((const int8_t*)"]");
            }

            static bool startsWith(const char* s, const char* prefix) {
                if (!s || !prefix) return false;
                while (*prefix) {
                    if (*s == 0 || *s != *prefix) return false;
                    ++s;
                    ++prefix;
                }
                return true;
            }
        };

    }
}

#endif
