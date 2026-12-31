#pragma once
// Static ELF64 installation into an inactive space. The single bytewise
// parser is elf64.hpp; keep the validated image and mapping transactional.
#include <process/elf64.hpp>
#include <memory/vm64.hpp>

namespace kos::elf64 {
inline Error Install(const uint8_t* file, uint64_t size, vm64::Space& space,
                     vm64::Phys& phys, uint64_t& entry) {
    entry = 0;
    Plan plan{};
    const Error checked = Check(file, size, plan);
    if (checked != Error::Ok) return checked;
    if (!space.Root()) return Error::Mapping;
    uint32_t mapped = 0;
    const auto rollback = [&]() {
        while (mapped) {
            const Segment& g = plan.segment[--mapped];
            (void)space.Unmap(g.first, g.end - g.first);
        }
    };
    for (; mapped < plan.count; ++mapped) {
        const Segment& g = plan.segment[mapped];
        const uint32_t prot = vm64::kRead | vm64::kUser |
            (g.write ? uint32_t(vm64::kWrite) : 0u) | (g.exec ? uint32_t(vm64::kExec) : 0u);
        if (space.MapFresh(g.first, g.end - g.first, prot) != vm64::Error::Ok) {
            rollback();
            return Error::Mapping;
        }
    }
    for (uint32_t i = 0; i < plan.count; ++i) {
        const Segment& g = plan.segment[i];
        for (uint64_t done = 0; done < g.filesz;) {
            const uint64_t va = g.vaddr + done, in = va & (kPage - 1);
            const auto walk = space.Query(va - in);
            if (!walk.present || !walk.owned || !walk.user ||
                walk.size != kPage || walk.write != g.write) {
                rollback();
                return Error::Mapping;
            }
            auto* page = reinterpret_cast<uint8_t*>(phys.Table(walk.pa));
            uint64_t bytes = kPage - in;
            if (bytes > g.filesz - done) bytes = g.filesz - done;
            for (uint64_t k = 0; k < bytes; ++k) page[in + k] = file[g.offset + done + k];
            done += bytes;
        }
    }
    const uint64_t stack = KOS64_STACK_TOP - KOS64_STACK_PAGES * kPage;
    if (space.MapFresh(stack, KOS64_STACK_PAGES * kPage,
                       vm64::kRead | vm64::kWrite | vm64::kUser) != vm64::Error::Ok) {
        rollback();
        return Error::Mapping;
    }
    entry = plan.entry;
    return Error::Ok;
}
}  // namespace kos::elf64
