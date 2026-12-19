# lwIP source snapshot

Source: https://github.com/lwip-tcpip/lwip/tree/77dcd25a72509eb83f72b033d219b1d40cd8eb95
Release: STABLE-2_2_1_RELEASE (2.2.1)
Commit: 77dcd25a72509eb83f72b033d219b1d40cd8eb95
License: BSD-3-Clause; see COPYING and copyright headers.

The files in src match upstream except src/core/mem.c. KOs adds a
compile-time heap-size check and derives a same-width scan limit after
validating the allocation size (KOs CodeQL alert #7). This does not change
the configured heap size or descriptor layout. This snapshot keeps
src/include and the selected src/core and src/core/ipv4 files listed in
kernel/cmake/CMakeLists.txt. It does not import applications, sockets,
alternative network drivers, a userspace runtime or libc. KOs shims and
configuration live separately in kernel/ports/lwip. No download is performed
at build time. Upgrade by replacing this same subset from a reviewed release
and rerunning tcp-lwip-test and the existing network checks.
