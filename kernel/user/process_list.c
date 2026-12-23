#include "process_list_format.h"

static int32_t call(uint32_t number, uint32_t a, uint32_t b, uint32_t c) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, number), a, b, c);
}
static int emit(const char* line, unsigned size) {
    return call(KOS_SC_CONSOLE_WRITE, KOS_SC_STDOUT, (uint32_t)line, size) == (int32_t)size;
}
static int failure(const char* line) {
    unsigned n = 0;
    while (line[n]) ++n;
    return emit(line, n) ? 1 : 2;
}
int main(int argc, char** argv) {
    (void)argv;
    uint16_t cs;
    __asm__ volatile ("movw %%cs, %0" : "=r"(cs));
    if ((cs & 3) != 3) return 1;
#if KOS_PROCESS_LIST_THREADS
    if (argc != 1) return failure("Usage: threads\n");
#else
    if (argc != 1) return failure("Usage: ps\n");
#endif
    // Per-process writable BSS also keeps the snapshot off the user stack.
    static kos_user_process_info_t self;
    static kos_user_monitor_info_t snapshot;
    if (call(KOS_SC_PROCESS_INFO, (uint32_t)&self, sizeof(self), 0) != KOS_SC_OK ||
        self.size != sizeof(self) ||
        call(KOS_SC_PROCESS_LIST, (uint32_t)&snapshot, sizeof(snapshot), 0) != KOS_SC_OK ||
        !kos_list_valid(&snapshot, self.pid))
        return failure("Process snapshot unavailable\n");
    return kos_list_render(&snapshot, self.uid, KOS_PROCESS_LIST_THREADS, emit) ? 0 : 2;
}
