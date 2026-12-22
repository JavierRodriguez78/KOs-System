# Trusted UTC prerequisite for certificate validity

Issue #160 separates civil UTC from monotonic elapsed time. The existing
**RTC_INFO** remains a diagnostic snapshot, and **UPTIME** remains
available for deadlines. Neither is used as a fallback for certificate
validity. **TRUSTED_UTC** is read-only and exposes a timestamp only when
the boot trust policy is satisfied.

## Provisioning and failure policy

By default, the time is **not configured** for HTTPS, even if the RTC
looks plausible. In a trusted boot session, set the hardware or virtual
RTC to UTC and provide **utc_reference=UNIX_SECONDS** on the Multiboot
command line from a separately trusted UTC clock immediately before
starting the guest. The decimal reference is per boot: do not bake it into
a persistent boot entry, derive it from this guest's unverified RTC,
or obtain it from ordinary network responses. KOs does not adjust the RTC.

The RTC must have a stable, valid battery/time flag, not be frozen, and
provide a valid civil date in 2020–2099. It must agree with the reference
within 15 seconds at boot. Runtime reads compare the RTC to the expected
time from the global PIT tick counter; more than four seconds of
divergence, an RTC rollback, counter wrap, or a changing timer rate revokes
trust until the next trusted boot. The lease expires after 24 hours.
A transient hardware-read failure returns no time for that observation.
A concurrent read fails closed and can be retried by the caller.

Boot arguments and RTC hardware are trusted inputs under this model.
It does not detect a malicious hypervisor/firmware, survive a replay of
both boot reference and RTC across reboots, or provide NTP/NTS. A guest
that cannot provision a trusted reference cannot use certificate time yet.

## Ring 3 and the future HTTPS adapter

**TRUSTED_UTC** returns a fixed 24-byte record with status, Unix seconds
and uncertainty. Any non-trusted status has a zero timestamp and zero
uncertainty. **kos_web_utc_for_certificates** converts a trusted reading
to an interval of earliest/latest possible UTC; unknown or unsuccessful
states produce an empty interval and an explicit HTTPS error. The future
TLS adapter must validate certificate validity for the whole interval,
not select a convenient time inside it, and treat failure as terminal
for the request. No HTTP downgrade is allowed. The
[RFC 5280 certificate validity](https://www.rfc-editor.org/rfc/rfc5280#section-4.1.2.5)
check still belongs to the TLS/X.509 implementation; this issue adds
no TLS client or trust store. The later [TLS laboratory port](browser-tls.md) applies the whole-interval policy; production trust remains separate.

## Verify

    c++ -std=c++17 -Wall -Wextra -Werror -I kernel -I kernel/include kernel/src/kernel/utc_policy.cpp tools/tests/trusted_utc_test.cpp -o /tmp/kos-utc-policy
    /tmp/kos-utc-policy
    cmake -S . -B /tmp/kos-utc
    cmake --build /tmp/kos-utc --target ring3-browser-utc-test

The host exercises leap-year conversion, malformed and duplicate boot
references, skew, revocation on rollback, failed samples and expiration.
QEMU starts disposable protected boots with a fixed RTC, independently
checks trusted UTC, missing configuration, invalid/stale calendar and
a one-hour skew, and checks that monotonic deadlines still work.
