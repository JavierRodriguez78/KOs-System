#include <services/user_home_path.hpp>
#include <cassert>
#include <cstring>

namespace home = kos::services::user_home;

int main() {
    char out[home::PathCapacity];
    assert(home::IsDirectory("/home/users"));
    assert(home::IsDirectory("/HOME/USERS"));
    assert(!home::IsDirectory("/home/users/0"));
    assert(!home::IsDirectory("/home/user"));
    unsigned uid = 51;
    const auto* suffix = home::PathTail("/HOME/USERS/0/console", uid);
    assert(suffix && uid == 0 && std::strcmp(suffix, "/console") == 0);
    assert(!home::PathTail("/home/users/00", uid));
    assert(!home::PathTail("/home/users/4294967296", uid));
    assert(!home::PathTail("/home/users/0abc", uid));
    assert(!home::PathTail("/home/users/root", uid));
    assert(home::Abbreviate("/home/users/0", 0, out, sizeof(out)) && std::strcmp(out, "~") == 0);
    assert(home::Abbreviate("/home/users/21/projects", 21, out, sizeof(out)) &&
           std::strcmp(out, "~/projects") == 0);
    assert(!home::Abbreviate("/home/users/21/projects", 0, out, sizeof(out)));
    assert(!home::Abbreviate("/home/users/21/projects", 2, out, sizeof(out)));
    assert(!home::Abbreviate("/home/examples", 0, out, sizeof(out)));
    assert(home::ExpandShortcut("~", 0, out, sizeof(out)) &&
           std::strcmp(out, "/home/users/0") == 0);
    assert(home::ExpandShortcut("~/projects", 4294967295u, out, sizeof(out)) &&
           std::strcmp(out, "/home/users/4294967295/projects") == 0);
    assert(!home::ExpandShortcut("~root", 21, out, sizeof(out)));
    assert(!home::ExpandShortcut("~/long", 21, out, 8));
}
