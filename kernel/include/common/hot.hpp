// Functions that must not straddle a 4 KiB page.
//
// QEMU without KVM (TCG) cannot chain a translated block that crosses a
// page, so a tight loop that happens to lie across one runs several times
// slower. Where a function lands depends on everything linked before it: an
// unrelated change made the desktop's rectangle fill, and with it the input
// latency, about four times slower. Aligned to a power of two no smaller
// than its size, a function always lies in one page.
//
// Only for the few loops that run once per pixel or per byte. BYTES: 256,
// 512, 1024... at least the function's size (nm -S), at most 4096.
#ifndef KOS_COMMON_HOT_HPP
#define KOS_COMMON_HOT_HPP

#define KOS_IN_ONE_PAGE(BYTES) __attribute__((noinline, aligned(BYTES)))

#endif
