#pragma once
#include <drivers/gpu/native_pci.hpp>
#include <memory/paging.hpp>

namespace kos::drivers::gpu::native_pci {
// Actual kernel adapter, narrow boot-only read-only window. Resource
// must come from an independent PCI/platform authority. A BAR or a
// firmware RAM exclusion alone is NOT that authority. No production
// caller obtains it yet; tests never dereference a device register.
class BootMapping {
    uint32_t token_=0;
    PagePlan plan_{};
public:
    BootMapping()=default;
    BootMapping(const BootMapping&)=delete;
    BootMapping& operator=(const BootMapping&)=delete;
    ~BootMapping(){ Reset(); }
    Result Open(const Bar& bar,const Resource& resource,uint64_t offset,uint32_t bytes) {
        if(token_) return Result::Busy;
        if(bar.prefetchable) return Result::BadBar;
        using kos::memory::Paging;
        PagePlan next{};
        const auto r=PlanWindow(bar,resource,offset,bytes,Paging::BootMmioBase,Paging::BootMmioCapacity,next);
        if(r!=Result::Ok) return r;
        const uint32_t token=Paging::OpenBootMmio(resource.base,resource.size,next.physical_page,next.pages);
        if(!token) return Result::Busy;
        token_=token;plan_=next;
        return Result::Ok;
    }
    const PagePlan* Plan() const { return token_?&plan_:nullptr; }
    bool Reset() {
        if (!token_) return true;
        if (!kos::memory::Paging::CloseBootMmio(token_)) return false;
        token_=0;plan_={};return true;
    }
};
}
