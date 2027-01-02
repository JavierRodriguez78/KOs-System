// KOS_SC_CERT_STORE (#620): kernel/src/lib/cert_store.cpp
#pragma once
#include <common/types.hpp>
namespace kos::lib {
    kos::common::int32_t DispatchCertStore(kos::common::uint32_t a, kos::common::uint32_t b,
                                           kos::common::uint32_t c);
    // The store's folder or anything inside it: nothing but the store may
    // open, list, copy, rename or remove it (Ring 3, root, the desktop).
    bool IsCertStorePath(const char* path);
}
