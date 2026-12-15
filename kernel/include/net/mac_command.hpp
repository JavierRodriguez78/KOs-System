#ifndef KOS_NET_MAC_COMMAND_HPP
#define KOS_NET_MAC_COMMAND_HPP

#include <common/types.hpp>

namespace kos::net {
// Same implementation for the built-in command and the ELF syscall.
common::int32_t MacCommand(common::uint32_t action);
}

#endif
