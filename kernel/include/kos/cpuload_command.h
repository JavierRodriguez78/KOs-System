#ifndef KOS_CPULOAD_COMMAND_H
#define KOS_CPULOAD_COMMAND_H
#include <kos/user_syscall.h>
#define KOS_CPULOAD_MAX_WORKERS 16u
#define KOS_CPULOAD_MAX_SECONDS 3600u
#define KOS_CPULOAD_MAX_BURST 600u
#define KOS_CPULOAD_HZ 100u
#define KOS_CPULOAD_CHUNK 20000u

typedef struct { uint32_t workers, seconds, burst; int background, stop; } kos_cpuload_options_t;
static inline int kos_load_equal(const char* a,const char* b) {
    if (!a || !b) return 0;
    while (*a && *a == *b) { ++a; ++b; } return *a == *b;
}
static inline int kos_load_decimal(const char* s,uint32_t cap,uint32_t* out) {
    if (!s || !*s) return 0;
    uint32_t n=0;
    for (unsigned i=0;s[i];++i) {
        if (i>=10 || s[i]<'0' || s[i]>'9') return 0;
        uint32_t d=(uint32_t)(s[i]-'0');
        if (d>cap || n>(cap-d)/10u) return 0;
        n=n*10u+d;
    }
    *out=n; return 1;
}
static inline int kos_cpuload_parse(int argc,const char* const* argv,kos_cpuload_options_t* out) {
    if (!argv || !out) return 0;
    kos_cpuload_options_t o={0,0,0,1,0};
    if (argc==2 && kos_load_equal(argv[1],"stop")) { o.stop=1; *out=o; return 1; }
    if (argc<3 || argc>5 || !kos_load_decimal(argv[1],KOS_CPULOAD_MAX_WORKERS,&o.workers) || !o.workers ||
        !kos_load_decimal(argv[2],KOS_CPULOAD_MAX_SECONDS,&o.seconds) || !o.seconds) return 0;
    int i=3;
    if (i<argc && !kos_load_equal(argv[i],"fg")) {
        if (!kos_load_decimal(argv[i++],KOS_CPULOAD_MAX_BURST,&o.burst)) return 0;
    }
    if (i<argc && kos_load_equal(argv[i],"fg")) { o.background=0; ++i; }
    if (i!=argc) return 0;
    *out=o; return 1;
}
/* Unsigned subtraction tolerates one wrap; duration is less than 2^31 ticks.
   Return -ETIMEDOUT at the deadline, 0 to work, positive ticks to rest. */
static inline int32_t kos_cpuload_step(uint32_t now,uint32_t start,uint32_t duration,uint32_t burst) {
    uint32_t elapsed=now-start;
    if (!duration || elapsed>=duration) return KOS_SC_E_TIMEOUT;
    if (!burst) return 0;
    uint32_t phase=elapsed%(2u*burst);
    if (phase<burst) return 0;
    uint32_t rest=2u*burst-phase, left=duration-elapsed;
    return (int32_t)(rest<left?rest:left);
}
#endif
