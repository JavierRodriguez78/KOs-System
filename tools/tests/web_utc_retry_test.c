/* Freestanding i386 host regression of the unmodified production adapter,
 * with a scripted kernel ABI instead of real int 0x83. No host RTC access. */
#include "web_utc.h"

#define EPOCH 1709212440ull
static const kos_user_utc_info_t invalid={24,KOS_UTC_RTC_INVALID,0,0,0};
static const kos_user_utc_info_t busy={24,KOS_UTC_BUSY,0,0,0};
static const kos_user_utc_info_t good={24,KOS_UTC_TRUSTED,EPOCH,20,0};
static const kos_user_utc_info_t drift={24,KOS_UTC_DRIFT,0,0,0};
static const kos_user_utc_info_t expired={24,KOS_UTC_EXPIRED,0,0,0};
static const kos_user_utc_info_t missing={24,KOS_UTC_NOT_CONFIGURED,0,0,0};
static const kos_user_utc_info_t malformed={24,KOS_UTC_BUSY,EPOCH,20,0};
static const kos_user_utc_info_t malformed_size={23,KOS_UTC_BUSY,0,0,0};
static const kos_user_utc_info_t malformed_reserved={24,KOS_UTC_TRUSTED,EPOCH,20,1};
static const kos_user_utc_info_t malformed_time={24,KOS_UTC_TRUSTED,1,20,0};
static kos_user_utc_info_t sequence[5];
static unsigned count,reads,waits,failed_wait,failed_read;

int32_t kos_user_syscall3(uint32_t selector,uint32_t a,uint32_t b,uint32_t c) {
    if(selector==KOS_SC_ENCODE(KOS_SC_ABI_VERSION,KOS_SC_SLEEP_TICKS)) {
        ++waits; return a==1 && !b && !c && !failed_wait?0:-1;
    }
    if(selector!=KOS_SC_ENCODE(KOS_SC_ABI_VERSION,KOS_SC_TRUSTED_UTC) ||
       b!=sizeof(kos_user_utc_info_t) || c || reads>=count) return -1;
    ++reads;
    if(failed_read) return -1;
    *(kos_user_utc_info_t*)(uintptr_t)a=sequence[reads-1];
    return 0;
}
static void reset(void) { count=reads=waits=failed_wait=failed_read=0; }
static void add(kos_user_utc_info_t v) { sequence[count++]=v; }
static int check(unsigned expect,unsigned nr,unsigned nw) {
    kos_web_utc_window w={42,42};
    unsigned st=kos_web_utc_for_certificates(&w);
    if(st!=expect || reads!=nr || waits!=nw) return 0;
    return expect==KOS_UTC_TRUSTED?w.earliest==EPOCH-20 && w.latest==EPOCH+20:
                                  w.earliest==0 && w.latest==0;
}
static unsigned run(void) {
    reset();add(good);if(!check(KOS_UTC_TRUSTED,1,0)) return 1;
    reset();add(invalid);add(good);if(!check(KOS_UTC_TRUSTED,2,1)) return 2;
    reset();add(busy);add(invalid);add(busy);add(good);if(!check(KOS_UTC_TRUSTED,4,3)) return 3;
    reset();add(invalid);add(invalid);add(invalid);add(invalid);add(good);if(!check(KOS_UTC_RTC_INVALID,4,3)) return 4;
    reset();add(drift);add(good);if(!check(KOS_UTC_DRIFT,1,0)) return 5;
    reset();add(busy);add(drift);add(good);if(!check(KOS_UTC_DRIFT,2,1)) return 6;
    reset();add(expired);add(good);if(!check(KOS_UTC_EXPIRED,1,0)) return 7;
    reset();add(missing);add(good);if(!check(KOS_UTC_NOT_CONFIGURED,1,0)) return 8;
    reset();add(malformed);add(good);if(!check(KOS_UTC_RTC_INVALID,1,0)) return 9;
    reset();add(malformed_size);add(good);if(!check(KOS_UTC_RTC_INVALID,1,0)) return 10;
    reset();add(malformed_reserved);add(good);if(!check(KOS_UTC_RTC_INVALID,1,0)) return 11;
    reset();add(malformed_time);add(good);if(!check(KOS_UTC_RTC_INVALID,1,0)) return 12;
    reset();add(busy);add(good);failed_wait=1;if(!check(KOS_UTC_BUSY,1,1)) return 13;
    reset();add(good);failed_read=1;if(!check(KOS_UTC_RTC_INVALID,1,0)) return 14;
    reset();if(kos_web_utc_for_certificates(0)!=KOS_UTC_RTC_INVALID || reads || waits) return 15;
    return 0;
}
void _start(void) {
    unsigned code=run();
    __asm__ volatile ("int $0x80" :: "a"(1), "b"(code):"memory");
    __builtin_unreachable();
}
