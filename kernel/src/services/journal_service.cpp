#include <services/journal_service.hpp>
#include <services/service_manager.hpp>
#include <arch/x86/hardware/rtc/rtc.hpp>
#include <fs/filesystem.hpp>
#include <lib/serial.hpp>

using namespace kos::services;
namespace smp = kos::arch::x86::smp;

namespace {

// The mounted filesystem (LockedFilesystem), null until one is mounted
kos::fs::Filesystem* mounted_fs() { return kos::fs::g_fs_ptr; }

uint32_t put_str(char* out, uint32_t at, uint32_t cap, const char* s) {
    while (s && *s && at < cap) out[at++] = *s++;
    return at;
}

// Decimal, right-aligned in `width` with `fill`
uint32_t put_uint(char* out, uint32_t at, uint32_t cap, uint32_t v, int width, char fill) {
    char rev[10];
    int n = 0;
    do { rev[n++] = char('0' + v % 10); v /= 10; } while (v && n < 10);
    for (int pad = width - n; pad > 0 && at < cap; --pad) out[at++] = fill;
    while (n && at < cap) out[at++] = rev[--n];
    return at;
}

} // namespace

JournalService::JournalService() {}

JournalService::~JournalService() { Stop(); }

bool JournalService::Start() {
    log("JournalService started");
    if (!mounted_fs()) {
        // Lines stay in the ring; Tick() writes them once a disk is mounted
        kos::lib::serial_write("JournalService: no filesystem yet, buffering\n");
        return true;
    }
    Flush();
    return !writeFailed;
}

void JournalService::Stop() { Flush(); }

void JournalService::Tick() {
    // In text mode the timer ISR runs TickAll() too: the disk is no place for
    // an interrupt handler, so leave the lines for a tick from a thread
    if (smp::This().irq_depth) return;
    Flush();
}

void JournalService::log(const char* message) {
    if (!message) return;
    const uint32_t ms = ServiceManager::UptimeMs();
    const uint32_t f = smp::SpinLockIrqSave(ringLock);
    Entry& e = ring[ringHead];
    e.ms = ms;
    int i = 0;
    for (; message[i] && i < kEntryBytes - 1; ++i) {
        const char c = message[i];
        e.text[i] = (c == '\n' || c == '\r') ? ' ' : c;   // one record per line
    }
    e.text[i] = 0;
    ringHead = (ringHead + 1) % kRingEntries;
    if (ringCount < (uint32_t)kRingEntries) ++ringCount;
    else ++dropped;                                       // overwrote the oldest
    smp::SpinUnlockIrqRestore(ringLock, f);
}

// Move the ring's lines into `batch` as text; returns its length
uint32_t JournalService::takeBatch() {
    const uint32_t cap = sizeof(batch);
    uint32_t at = 0;
    const uint32_t f = smp::SpinLockIrqSave(ringLock);
    if (dropped) {
        at = put_str(batch, at, cap, "--- journal: ");
        at = put_uint(batch, at, cap, dropped, 0, ' ');
        at = put_str(batch, at, cap, " lines lost (ring full) ---\n");
        dropped = 0;
    }
    uint32_t idx = (ringHead + kRingEntries - ringCount) % kRingEntries;
    for (; ringCount; --ringCount, idx = (idx + 1) % kRingEntries) {
        const Entry& e = ring[idx];
        // "[    12.345] text\n", like dmesg
        at = put_str(batch, at, cap, "[");
        at = put_uint(batch, at, cap, e.ms / 1000, 6, ' ');
        at = put_str(batch, at, cap, ".");
        at = put_uint(batch, at, cap, e.ms % 1000, 3, '0');
        at = put_str(batch, at, cap, "] ");
        at = put_str(batch, at, cap, e.text);
        at = put_str(batch, at, cap, "\n");
    }
    smp::SpinUnlockIrqRestore(ringLock, f);
    return at;
}

bool JournalService::ensureLogFile() {
    auto* fs = mounted_fs();
    if (!fs) return false;
    if (!dirReady) {
        if (!fs->DirExists((const int8_t*)kLogDir)) fs->Mkdir((const int8_t*)kLogDir, 1);
        dirReady = fs->DirExists((const int8_t*)kLogDir);
        if (!dirReady) return false;
        // Where an earlier boot left off, for rotation
        uint8_t dummy = 0;
        uint32_t size = 0;
        fileBytes = fs->ReadAt((const int8_t*)kLogPath, 0, &dummy, 0, &size) >= 0 ? size : 0;
    }
    if (fileBytes >= kRotateBytes) Rotate();
    return true;
}

void JournalService::writeBootHeader() {
    using namespace kos::arch::x86::hardware::rtc;
    DateTime dt{};
    RTC::Read(dt);
    char line[64];
    uint32_t at = put_str(line, 0, sizeof(line), "--- KOs boot ");
    at = put_uint(line, at, sizeof(line), dt.year, 4, '0');
    at = put_str(line, at, sizeof(line), "-");
    at = put_uint(line, at, sizeof(line), dt.month, 2, '0');
    at = put_str(line, at, sizeof(line), "-");
    at = put_uint(line, at, sizeof(line), dt.day, 2, '0');
    at = put_str(line, at, sizeof(line), " ");
    at = put_uint(line, at, sizeof(line), dt.hour, 2, '0');
    at = put_str(line, at, sizeof(line), ":");
    at = put_uint(line, at, sizeof(line), dt.minute, 2, '0');
    at = put_str(line, at, sizeof(line), ":");
    at = put_uint(line, at, sizeof(line), dt.second, 2, '0');
    at = put_str(line, at, sizeof(line), " (RTC) ---\n");
    if (mounted_fs()->WriteFile((const int8_t*)kLogPath, (const uint8_t*)line, at) >= 0) {
        fileBytes += at;
        headerWritten = true;
    }
}

void JournalService::Flush() {
    if (writeFailed || !mounted_fs()) return;
    // Start() (boot thread) and Tick() (service thread) may meet here
    if (__sync_lock_test_and_set(&flushing, 1u)) return;
    if (ensureLogFile()) {
        if (!headerWritten) writeBootHeader();
        const uint32_t n = takeBatch();
        // WriteFile appends (FAT32); WriteFileMode(..., false) would replace
        if (n && mounted_fs()->WriteFile((const int8_t*)kLogPath, (const uint8_t*)batch, n) < 0) {
            writeFailed = true;   // read-only or full disk: stop trying
        } else {
            fileBytes += n;
        }
    } else {
        writeFailed = true;
    }
    __sync_lock_release(&flushing);
    // Serial only: the Logger would queue this line again
    if (writeFailed) kos::lib::serial_write("JournalService: cannot write /var/log/system.log\n");
}

void JournalService::Rotate() {
    auto* fs = mounted_fs();
    if (!fs) return;
    fs->Remove((const int8_t*)kOldPath);
    if (fs->Rename((const int8_t*)kLogPath, (const int8_t*)kOldPath) == 0) {
        fileBytes = 0;
    } else {
        // Cannot keep a copy: start over rather than grow without end
        fs->WriteFileMode((const int8_t*)kLogPath, (const uint8_t*)"", 0, false);
        fileBytes = 0;
    }
    headerWritten = false;
}
