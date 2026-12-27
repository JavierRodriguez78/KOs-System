#include <drivers/gpu/native_pci.hpp>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>

using namespace kos::drivers::gpu::native_pci;
struct Cfg {
    uint32_t regs[16]{};
    unsigned reads=0;
    uint32_t operator()(uint32_t off) {
        assert(!(off&3u) && off<sizeof regs);
        ++reads; return regs[off/4];
    }
};
struct Fake final : PageMapper {
    PagePlan plan{};
    unsigned mapped=0,unmapped=0,reserve=0,release=0,fail_at=99;
    bool busy=false;
    bool Reserve(const PagePlan& p) override { ++reserve; if(busy)return false;plan=p;return true; }
    bool MapReadOnlyUncached(uint32_t v,uint32_t p) override {
        assert(v==plan.virtual_page+mapped*PageSize && p==plan.physical_page+mapped*PageSize);
        if(mapped==fail_at)return false;
        ++mapped;return true;
    }
    void Unmap(uint32_t v) override {
        assert(unmapped<mapped);
        assert(v==plan.virtual_page+(mapped-1-unmapped)*PageSize);
        ++unmapped;
    }
    void Release(const PagePlan& p) override {
        assert(p.virtual_page==plan.virtual_page && unmapped==mapped); ++release;
    }
};

int main() {
    Cfg cfg{};
    cfg.regs[0]=0x218210de;
    cfg.regs[1]=0x6;
    cfg.regs[2]=0x030000a1;
    cfg.regs[3]=0x00800000;
    cfg.regs[4]=0xf0000000;
    cfg.regs[5]=0x4000000c; cfg.regs[6]=0x2;
    cfg.regs[7]=0x0000c001;
    cfg.regs[8]=0;
    cfg.regs[9]=0xffffffff;
    cfg.regs[11]=0x8556103c;
    Device d{};
    assert(Capture([&](uint32_t o){return cfg(o);},9,2,1,d));
    assert(cfg.reads==11 && d.vendor==0x10de && d.device==0x2182);
    assert(d.subsystem_vendor==0x103c && d.subsystem_device==0x8556 && d.revision==0xa1);
    assert(d.bus==9 && d.slot==2 && d.function==1 && d.memory_enabled && d.bus_master);
    assert(d.bars[0].kind==BarKind::Mem32 && d.bars[0].base==0xf0000000);
    assert(d.bars[1].kind==BarKind::Mem64 && d.bars[1].base==0x240000000ull && d.bars[1].prefetchable);
    assert(d.bars[2].kind==BarKind::Continuation && !d.bars[2].base);
    assert(d.bars[3].kind==BarKind::Io && d.bars[3].base==0xc000);
    assert(d.bars[4].kind==BarKind::Unassigned && d.bars[5].kind==BarKind::Invalid);
    assert(!std::strcmp(BarDescription(d.bars[1]),"mem64-above4G"));
    uint32_t raw[6]={0x00000004,0,0x00084002,0x00008006,0x0000f003,0x00000004};
    Bar out[6]{};
    DecodeBars(raw,out);
    assert(out[0].kind==BarKind::Mem64 && !out[0].base && out[1].kind==BarKind::Continuation);
    assert(out[2].kind==BarKind::LegacyBelow1M && out[3].kind==BarKind::Invalid);
    assert(out[4].kind==BarKind::Invalid && out[5].kind==BarKind::Invalid);
    for(uint32_t id:{0u,0xffffffffu}) {
        cfg.regs[0]=id;cfg.reads=0;
        assert(!Capture([&](uint32_t o){return cfg(o);},0,0,0,d));
        assert(cfg.reads==1 && !d.vendor);
    }
    cfg.regs[0]=0x218210de;cfg.regs[2]=0x02000000;cfg.reads=0;
    assert(!Capture([&](uint32_t o){return cfg(o);},0,0,0,d) && cfg.reads==2);
    cfg.regs[2]=0x03000000;cfg.regs[3]=0x00010000;cfg.reads=0;
    assert(!Capture([&](uint32_t o){return cfg(o);},0,0,0,d) && cfg.reads==3);
    cfg.reads=0;assert(!Capture([&](uint32_t o){return cfg(o);},0,32,0,d) && !cfg.reads);
    const Bar bar{BarKind::Mem32,0xf0000000,false};
    const Resource extent{bar.base,0x100000,true};
    constexpr uint32_t window=0x16000000;
    PagePlan p{};
    assert(PlanWindow(bar,extent,4095,2,window,MaxWindow,p)==Result::Ok);
    assert(p.pages==2 && p.byte_offset==4095 && p.physical_page==bar.base && p.bytes==2);
    assert(PlanWindow(bar,extent,0,4096,window,4096,p)==Result::Ok && p.pages==1);
    assert(PlanWindow(bar,{bar.base,extent.size,false},0,1,window,4096,p)==Result::NoExtent);
    assert(PlanWindow(bar,{bar.base+4096,extent.size,true},0,1,window,4096,p)==Result::BadExtent);
    assert(PlanWindow(bar,{bar.base,1234,true},0,1,window,4096,p)==Result::BadExtent);
    assert(PlanWindow(bar,{bar.base,0x180000,true},0,1,window,4096,p)==Result::BadExtent);
    assert(PlanWindow(bar,extent,extent.size-1,2,window,4096,p)==Result::OutOfRange);
    assert(PlanWindow(bar,extent,~uint64_t(0),1,window,4096,p)==Result::OutOfRange);
    assert(PlanWindow(bar,extent,0,0,window,4096,p)==Result::OutOfRange);
    assert(PlanWindow(bar,extent,0,1,window+1,4096,p)==Result::BadWindow);
    assert(PlanWindow(bar,extent,0,1,0xfffff000,8192,p)==Result::BadWindow);
    assert(PlanWindow(bar,extent,4095,2,window,4096,p)==Result::BadWindow);
    assert(PlanWindow(bar,extent,0,65537,window,MaxWindow,p)==Result::BadWindow);
    assert(PlanWindow({BarKind::Io,0xc000,false},extent,0,1,window,4096,p)==Result::BadBar);
    const Bar hi{BarKind::Mem64,0x240000000ull,true};
    assert(PlanWindow(hi,{hi.base,0x100000,true},0,1,window,4096,p)==Result::Above4G);
    const Bar lo64{BarKind::Mem64,0x80000000,false};
    assert(PlanWindow(lo64,{lo64.base,0x200000,true},0,1,window,4096,p)==Result::Ok);
    const Bar top{BarKind::Mem32,0xfffff000,false};
    assert(PlanWindow(top,{top.base,4096,true},4095,1,window,4096,p)==Result::Ok);
    for (unsigned fail=0;fail<3;++fail) {
        Fake f; f.fail_at=fail;
        Mapping map;
        assert(map.Open(f,bar,extent,0,3*4096,window,MaxWindow)==Result::MapFailed);
        assert(!map.Plan() && f.reserve==1 && f.release==1 && f.mapped==fail && f.unmapped==fail);
        map.Reset();assert(f.release==1);
    }
    Fake busy;busy.busy=true;
    Mapping denied;
    assert(denied.Open(busy,bar,extent,0,1,window,4096)==Result::Busy);
    assert(!busy.mapped && !busy.release);
    Fake f;
    {
        Mapping map;
        assert(map.Open(f,bar,extent,4095,2,window,MaxWindow)==Result::Ok && map.Plan()->pages==2);
        assert(map.Open(f,bar,extent,0,1,window,4096)==Result::Busy);
    }
    assert(f.mapped==2 && f.unmapped==2 && f.release==1);
    std::puts("native PCI BAR / read-only MMIO plan and rollback: PASS");
}
