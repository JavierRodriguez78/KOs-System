#pragma once
#include <boot/boot_info.hpp>

namespace kos::boot {
// Diagnostic only. A clear result never conveys ownership of PCI resources.
enum class Exclusion : uint8_t { Unknown, Overlap, Clear };

inline bool FramebufferEnd(const Framebuffer& fb,uint64_t& end) {
    if(!fb.present || !fb.address || !fb.pitch || !fb.width || !fb.height ||
       !fb.bpp || fb.bpp>64 || fb.kind>2 ||
       uint64_t(fb.pitch)*8 < uint64_t(fb.width)*fb.bpp)
        return false;
    return MakeRange(fb.address,fb.Bytes(),end);
}
inline bool SameFramebuffer(const Framebuffer& a,const Framebuffer& b) {
    return a.address==b.address && a.pitch==b.pitch && a.width==b.width &&
        a.height==b.height && a.bpp==b.bpp && a.kind==b.kind;
}
inline bool ExplicitBootExclusion(Type t) {
    // Generic firmware Reserved ranges may describe PCI apertures. They
    // are not proof of either ownership or exclusion. Usable RAM is
    // independently checked with the original firmware map.
    return t==Type::AcpiReclaimable || t==Type::AcpiNvs || t==Type::Bad ||
        t==Type::LowMemory || t==Type::BootInfo || t==Type::Framebuffer ||
        t==Type::Module || t==Type::Kernel;
}
inline bool BootExclusionsComplete(const BootInfo& b,const Framebuffer& active={}) {
    if(!Compatible(b) || b.status!=Status::Valid || b.source!=MapSource::Firmware ||
       b.raw_count>kMaxRaw || b.module_count>kMaxModules ||
       b.rejected_ranges || b.dropped_ranges || b.dropped_modules || b.efi.boot_services)
        return false;
    uint64_t end=0;
    if(!FramebufferEnd(b.framebuffer,end) ||
       (active.present && !SameFramebuffer(active,b.framebuffer)))
        return false;
    bool low=false,loader=false,kernel=false,frame=false;
    for(uint32_t i=0;i<b.raw_count;++i) {
        const auto& r=b.raw[i];
        if(r.first>=r.end || r.type<Type::Usable || r.type>Type::Bad) return false;
        low |= r.type==Type::LowMemory && !r.first && r.end==0x100000;
        loader |= r.type==Type::BootInfo && r.first==b.info_first && r.end==b.info_end;
        kernel |= r.type==Type::Kernel;
        if(r.type==Type::Framebuffer) {
            if(frame || r.first!=b.framebuffer.address || r.end!=end) return false;
            frame=true;
        }
    }
    for(uint32_t i=0;i<b.module_count;++i) {
        const auto& m=b.module[i];
        bool found=false;
        for(uint32_t j=0;j<b.raw_count;++j) {
            const auto& r=b.raw[j];
            found |= r.type==Type::Module && r.first==m.first && r.end==m.end;
        }
        if(!found || m.first>=m.end) return false;
    }
    return low && loader && kernel && frame;
}
inline Exclusion BootResourceCheck(const BootInfo& b,const Framebuffer& active,
                                    uint64_t base,uint64_t size) {
    uint64_t end=0;
    if(!size || !MakeRange(base,size,end) || !BootExclusionsComplete(b,active))
        return Exclusion::Unknown;
    // The full host-physical BAR and every page it touches are considered.
    // Inclusive last page avoids upward rounding overflow.
    const uint64_t first=base&~uint64_t(4095),last=(end-1)|uint64_t(4095);
    for(uint32_t i=0;i<b.raw_count;++i) {
        const auto& r=b.raw[i];
        if(ExplicitBootExclusion(r.type) && first<r.end && r.first<=last)
            return Exclusion::Overlap;
    }
    return Exclusion::Clear;
}
}
