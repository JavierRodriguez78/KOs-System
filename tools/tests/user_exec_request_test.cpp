#include <lib/user_exec_request.hpp>
#include <cassert>
#include <cstdio>
#include <cstring>

using kos::lib::user_exec::Decode;

int main() {
    kos_user_exec_request_t r{};
    const char* a[KOS_SC_EXEC_MAX_ARGS]{};
    assert(!Decode(r, a));
    const char args[] = "my program.uelf\0uno dos\0\0";
    // The string literal carries an implicit last NUL; exclude it.
    r.argc = 3; r.bytes = sizeof(args) - 1;
    std::memcpy(r.argv, args, r.bytes);
    assert(Decode(r, a));
    assert(!std::strcmp(a[0], "my program.uelf"));
    assert(!std::strcmp(a[1], "uno dos") && !*a[2]);
    auto bad = r; bad.argc = KOS_SC_EXEC_MAX_ARGS + 1; assert(!Decode(bad, a));
    bad = r; bad.bytes--; assert(!Decode(bad, a));
    bad = r; bad.argv[0] = 0; assert(!Decode(bad, a));
    bad = r; bad.argv[bad.bytes] = 'x'; assert(!Decode(bad, a));
    bad = r; bad.argc = 2; assert(!Decode(bad, a));
    bad = {}; bad.argc = 1; bad.bytes = KOS_SC_EXEC_ARG_BYTES + 1;
    std::memset(bad.argv, 'a', KOS_SC_EXEC_ARG_BYTES);
    assert(!Decode(bad, a));
    assert(!Decode(r, nullptr));
    std::puts("Exec request ABI: exact bounded argv, empty args and invalid inputs PASS");
}
