#pragma once
#include <common/types.hpp>
namespace kos::lib {
    kos::common::int32_t PublishUserBuild(kos::common::uint32_t ptr, kos::common::uint32_t size,
                                          kos::common::uint32_t reserved);
    bool ResolveUserFilePath(const char* raw, const char* cwd, kos::common::uint32_t uid,
                             bool write, char* out, kos::common::uint32_t outSize);
    bool UserBuildPathAllowed(const char* path, kos::common::uint32_t uid);
    kos::common::int32_t DispatchUserFileIo(kos::common::uint32_t op, kos::common::uint32_t a,
                                           kos::common::uint32_t b, kos::common::uint32_t c);
}
