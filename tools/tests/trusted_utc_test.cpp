#include <cassert>
#include <cstdio>
#include <kernel/trusted_utc.hpp>

using namespace kos::kernel::utc;
using kos::arch::x86::hardware::rtc::DateTime;

int main() {
    constexpr uint64_t epoch = 1709212440ull;
    uint64_t parsed = 0;
    assert(CivilToUnix(DateTime{2024,2,29,13,14,0}, parsed) && parsed == epoch);
    assert(!CivilToUnix(DateTime{2023,2,29,13,14,0}, parsed) && parsed == epoch);
    assert(!CivilToUnix(DateTime{2000,1,1,0,0,0}, parsed));
    assert(!CivilToUnix(DateTime{2024,4,31,0,0,0}, parsed));
    assert(!CivilToUnix(DateTime{2024,2,29,0,0,60}, parsed));
    assert(CivilToUnix(DateTime{2099,12,31,23,59,59}, parsed) && parsed == 4102444799ull);
    assert(ParseBootReference("debug utc_reference=1709212440 mode=text") == epoch);
    assert(ParseBootReference("xutc_reference=1709212440") == 0);
    assert(ParseBootReference("utc_reference=1709212440\tutc_reference=1709212440") == 0);
    assert(ParseBootReference("utc_reference=9999999999") == 0);
    assert(ParseBootReference("utc_reference=17092124400") == 0);
    assert(ParseBootReference("utc_reference=170921244a") == 0);
    assert(ParseBootReference("utc_reference=0569212440") == 0);

    Tracker t;
    assert(t.Observe(true, epoch, 0, 100).status == KOS_UTC_NOT_CONFIGURED);
    t.Start(epoch, false, 0, 0, 100);
    assert(t.Observe(true, epoch, 100, 100).status == KOS_UTC_RTC_INVALID);
    t.Start(epoch, true, epoch + 3600, 0, 100);
    assert(t.Observe(true, epoch, 100, 100).status == KOS_UTC_DRIFT);
    t.Start(epoch, true, epoch - 16, 0, 100);
    assert(t.Observe(true, epoch, 100, 100).status == KOS_UTC_DRIFT);

    t.Start(epoch, true, epoch + 15, 50, 100);
    auto valid = t.Observe(true, epoch + 16, 150, 100);
    assert(valid.status == KOS_UTC_TRUSTED && valid.unix_seconds == epoch + 16);
    assert(valid.uncertainty_seconds == 20);
    const auto unavailable = t.Observe(false, 0, 151, 100);
    assert(unavailable.status == KOS_UTC_RTC_INVALID && unavailable.unix_seconds == 0);
    assert(t.Observe(true, epoch + 16, 152, 100).status == KOS_UTC_TRUSTED);
    assert(t.Observe(true, epoch + 15, 153, 100).status == KOS_UTC_DRIFT);
    assert(t.Observe(true, epoch + 16, 154, 100).status == KOS_UTC_DRIFT);

    t.Start(epoch, true, epoch, 0, 100);
    assert(t.Observe(true, epoch + 7, 100, 100).status == KOS_UTC_DRIFT);
    t.Start(epoch, true, epoch, 0, 100);
    assert(t.Observe(true, epoch + 86400, 8640000, 100).status == KOS_UTC_EXPIRED);
    assert(t.Observe(true, epoch + 86400, 8640001, 100).unix_seconds == 0);
    t.Start(epoch, true, epoch, 500, 100);
    assert(t.Observe(true, epoch, 499, 100).status == KOS_UTC_DRIFT);
    t.Start(epoch, true, epoch, 0, 100);
    assert(t.Observe(true, epoch, 0, 120).status == KOS_UTC_DRIFT);
    std::puts("Trusted UTC calendar, boot reference, rollback, drift and expiry: PASS");
}
