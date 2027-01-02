#include "test_native_pci_root_resource.hpp"
#include "test_native_pci_peers.hpp"
#include <drivers/gpu/native_pci_bridge.hpp>
#include <cassert>
#include <cstdio>

using namespace kos::drivers::gpu::native_pci;
struct Cfg {
    uint32_t regs[16]{};
    unsigned touched=0, reads=0;
    uint32_t operator()(uint32_t off) {
        assert(!(off&3u) && off<sizeof regs);
        ++reads; touched|=1u<<(off/4);
        return regs[off/4];
    }
    void Put(unsigned off,uint32_t v){assert(!(off&3u) && off<sizeof regs);regs[off/4]=v;}
};
static Cfg Config(uint8_t primary=0,uint8_t secondary=1,uint8_t subordinate=4) {
    Cfg c{};
    c.Put(0,0x00011b36);c.Put(4,2);c.Put(8,0x06040000);
    c.Put(0x0c,0x00010000);
    c.Put(0x18,uint32_t(primary)|(uint32_t(secondary)<<8)|(uint32_t(subordinate)<<16));
    // f0000000..f0ffffff non-prefetch, e0000000..e0ffffff prefetch
    c.Put(0x20,0xf0f0f000);c.Put(0x24,0xe0f0e000);
    return c;
}
static Bridge Capture(Cfg c,uint8_t bus=0,uint8_t slot=1) {
    Bridge b{};
    assert(CaptureBridge([&](uint32_t off){return c(off);},bus,slot,0,b));
    assert(c.reads<=26);
    return b;
}
static void Rejected(Cfg c,uint8_t bus=0) {
    Bridge b{};b.secondary=255;
    assert(!CaptureBridge([&](uint32_t off){return c(off);},bus,1,0,b));
    assert(!b.secondary && !b.memory.last && !b.prefetch.last);
}
int main() {
    root_resource_tests::Run();
    peer_tests::Run();
    std::puts("native PCI peers: shared paths and incomplete denial; ACS unverified PASS");
    // Exact inclusive boundaries and type fields, no size probing.
    const auto mem=DecodeBridgeMemory(0xf0f0f000);
    assert(mem.state==WindowState::Declared && mem.first==0xf0000000 && mem.last==0xf0ffffff);
    assert(DecodeBridgeMemory(0x0000fff0).state==WindowState::Disabled);
    assert(DecodeBridgeMemory(0xf0f0f001).state==WindowState::Invalid);
    const auto pref=DecodeBridgePrefetch(0xe0f1e001,2,2);
    assert(pref.state==WindowState::Declared && pref.first==0x2e0000000ull && pref.last==0x2e0ffffffull);
    const auto max=DecodeBridgePrefetch(0xfff1fff1,0xffffffff,0xffffffff);
    assert(max.state==WindowState::Declared && max.last==~uint64_t(0));
    assert(DecodeBridgePrefetch(0xe0f1e000,0,0).state==WindowState::Invalid);
    assert(DecodeBridgePrefetch(0xe0f2e002,0,0).state==WindowState::Invalid);
    assert(DecodeBridgePrefetch(0xe0f0e000,~0u,~0u).first==0xe0000000);
    {
        Cfg c=Config();Bridge b{};
        assert(CaptureBridge([&](uint32_t off){return c(off);},0,1,0,b));
        assert(!(c.touched&(1u<<(0x28/4))) && !(c.touched&(1u<<(0x2c/4))));
        assert(b.secondary==1 && b.subordinate==4 && b.memory_enabled);
        c=Config();c.Put(0x24,0xe0f1e001);c.Put(0x28,2);c.Put(0x2c,2);
        b=Capture(c);assert(b.prefetch.first==0x2e0000000ull);
    }
    {
        auto c=Config();c.Put(0,0xffffffff);Rejected(c);
        c=Config();c.Put(8,0x06040100);Rejected(c); // subtractive
        c=Config();c.Put(8,0x03000000);Rejected(c);
        c=Config();c.Put(0x0c,0x00000000);Rejected(c);
        c=Config(2,1,4);Rejected(c,2); // backward/cyclic
        c=Config(0,2,1);Rejected(c);
        c=Config(0,0,0);Rejected(c);
        c=Config();Rejected(c,1); // incorrect primary
        c=Config();c.Put(0x3c,0x00400000);Rejected(c);
        c=Config();c.Put(0x20,0xf0f0f001);Rejected(c);
        c=Config();c.Put(0x24,0xe0f1e000);Rejected(c);
        c=Config();Bridge b{};unsigned id_reads=0;
        assert(!CaptureBridge([&](uint32_t off){
            if(off==0 && ++id_reads==2) return 0xffffffffu;
            return c(off);
        },0,1,0,b));
        assert(!b.secondary);
        c=Config();unsigned mem_reads=0;
        assert(!CaptureBridge([&](uint32_t off) {
            if(off==0x20 && ++mem_reads==2) return 0u;
            return c(off);
        },0,1,0,b));
        assert(!b.secondary);
    }
    // Classify a stable non-type-0 header and bind the bridge to that
    // exact BDF/vendor-device/header identity; an equal count is not enough.
    {
        auto cfg=Config();
        auto read=[&](uint32_t off){return cfg(off);};
        Device d{};OtherHeaderIdentity other{};Bridge b{};
        assert(CaptureEndpoint(read,0,1,0,d,&other)==EndpointState::OtherHeader);
        assert(other.id==0x00011b36 && other.header==1 && !d.vendor);
        assert(CaptureBridge(read,0,1,0,b,&other) && b.secondary==1);
        assert(!CaptureBridge(read,0,2,0,b,&other) && !b.secondary);
        assert(!CaptureBridge(read,0,1,1,b,&other) && !b.secondary);
        cfg.Put(0,0x00021b36);
        assert(!CaptureBridge(read,0,1,0,b,&other) && !b.secondary);
        cfg=Config();cfg.Put(0x0c,0x00810000);
        assert(!CaptureBridge(read,0,1,0,b,&other) && !b.secondary);
        cfg=Config();cfg.Put(0x0c,0x00020000);
        assert(CaptureEndpoint(read,0,1,0,d,&other)==EndpointState::OtherHeader);
        const auto before=cfg.reads;
        assert(!CaptureBridge(read,0,1,0,b,&other) && !b.secondary && cfg.reads==before);
        // Type-0 endpoint never supplies a non-type-0 identity.
        cfg=Config();cfg.Put(0x0c,0);
        assert(CaptureEndpoint(read,0,1,0,d,&other)==EndpointState::Captured && !other.id);
        assert(!CaptureBridge(read,0,1,0,b,&other) && !b.secondary);
    }
    // Type-1 resource declarations are distinct from windows and bus numbers.
    {
        auto cfg=Config();
        cfg.Put(0x10,0x80000004);cfg.Put(0x14,0x00000002);cfg.Put(0x38,0x81234001);
        auto b=Capture(cfg);
        assert(b.resources.stable&&b.resources.bars[0].kind==BarKind::Mem64&&
               b.resources.bars[0].base==0x280000000ull&&b.resources.bars[1].kind==BarKind::Continuation);
        assert(b.resources.rom.base==0x81234000&&b.resources.rom.state==RomState::Enabled);
        assert(b.secondary==1&&b.subordinate==4);
        cfg.Put(0x10,0);cfg.Put(0x14,0x80000004);cfg.Put(0x38,0x81234000);
        b=Capture(cfg);
        assert(b.resources.bars[1].kind==BarKind::Invalid&&b.resources.rom.state==RomState::Disabled);
        cfg.Put(0x14,0xffffffff);cfg.Put(0x38,0x81234002);
        b=Capture(cfg);
        assert(b.resources.bars[1].kind==BarKind::Invalid&&b.resources.rom.state==RomState::Unknown);
        cfg=Config();unsigned reads=0;
        assert(CaptureBridge([&](uint32_t off) {
            if(off==0x38&&++reads==2)return 0x80000000u;
            return cfg(off);
        },0,1,0,b));
        assert(!b.resources.stable&&b.secondary==1);
        for(unsigned offset:{0x10u,0x14u,0x38u}) {
            unsigned count=0;
            assert(CaptureBridge([&](uint32_t off) {
                if(off==offset&&++count==2)return 0x80000000u;
                return cfg(off);
            },0,1,0,b));
            assert(!b.resources.stable);
        }
        unsigned classes=0;
        assert(!CaptureBridge([&](uint32_t off) {
            if(off==8&&++classes==2)return 0x06040100u;
            return cfg(off);
        },0,1,0,b));
        assert(!b.secondary&&!b.resources.stable);
    }
    {
        Device target{};target.bars[0]={BarKind::Mem32,0x80000000,false};
        EaEvidence ea{};ea.bars[0]={EaBarState::Candidate,0x80000000,0x10000};
        BridgeTable t{};auto b=Capture(Config());
        t.Add(b);
        auto observe=[&](){return InspectBridgeResources(t,1,target,ea);};
        auto r=observe();assert(!r.incomplete&&!r.unresolved&&!r.hits);
        t.entries[0].resources=DecodeBridgeResources(0x80008000,0x90000000,0x80000801);
        r=observe();assert(!r.incomplete&&r.bar_assigned==2&&r.rom_assigned==1&&
                           r.rom_enabled==1&&r.unresolved==3&&r.hits==2);
        t.entries[0].memory_enabled=false; // decode off does not remove claims
        r=observe();assert(r.unresolved==3&&r.hits==2);
        t.entries[0].resources=DecodeBridgeResources(0x90000001,0,0x90000800);
        r=observe();assert(!r.bar_assigned&&r.rom_assigned==1&&!r.rom_enabled&&r.unresolved==1&&!r.hits);
        t.entries[0].resources=DecodeBridgeResources(0xffffffff,4,0xffffffff);
        r=observe();assert(r.unresolved==3&&!r.hits);
        t.entries[0].resources={};r=observe();assert(r.incomplete&&!r.hits);
        assert(InspectBridgeResources(t,0,target,ea).incomplete);
        assert(InspectBridgeResources(t,2,target,ea).incomplete);
        t.count=BridgeLimit+1;assert(observe().incomplete);
        t=BridgeTable{};assert(InspectBridgeResources(t,1,target,ea).incomplete);
        std::puts("native PCI type1 resource declarations: BAR/ROM bases, malformed/unstable denial and no extent authority PASS");
    }
    Bridge a=Capture(Config());
    Bridge b=Capture(Config(1,2,3),1);
    auto cfg_c=Config(0,5,6);cfg_c.Put(0x20,0xd0f0d000);cfg_c.Put(0x24,0xc0f0c000);
    Bridge c=Capture(cfg_c,0,2);
    BridgeTable t{};
    assert(t.Route(0).state==RouteState::RootUnverified);
    assert(t.Route(1).state==RouteState::MissingParent);
    assert(t.Forward(0,0xf0000000,4096,false)==ForwardState::RootUnverified);
    t.Add(b);t.Add(a);t.Add(c); // enumeration order must not matter
    auto r=t.Route(2);
    assert(r.state==RouteState::Routed && r.depth==2 && t.entries[r.indices[0]].secondary==2);
    assert(t.Route(5).depth==1);
    // range that is within an ancestor interval but not on an enumerated bus
    assert(t.Route(3).state==RouteState::MissingParent);
    assert(t.Forward(2,0xf0000000,0x1000000,false)==ForwardState::Covered);
    assert(t.Forward(2,0xe0000000,0x1000000,true)==ForwardState::Covered);
    assert(t.Forward(2,0xf0ffffff,1,false)==ForwardState::Covered);
    assert(t.Forward(2,0xf0ffffff,2,false)==ForwardState::OutsideWindow);
    assert(t.Forward(2,0xe0000000,4096,false)==ForwardState::OutsideWindow);
    assert(t.Forward(2,0,4096,false)==ForwardState::BadRange);
    assert(t.Forward(2,0xf0000000,0,false)==ForwardState::BadRange);
    assert(t.Forward(2,~uint64_t(0),2,false)==ForwardState::BadRange);
    assert(t.Forward(2,0xffffffff,2,false)==ForwardState::Above4G);
    {
        auto x=t;x.entries[0].memory.last=0xf00fffff;
        assert(x.Forward(2,0xf0000000,0x200000,false)==ForwardState::OutsideWindow);
        x=t;x.entries[1].memory_enabled=false;
        assert(x.Forward(2,0xf0000000,4096,false)==ForwardState::Disabled);
        x=t;x.entries[2].memory=a.memory;
        assert(x.Forward(2,0xf0000000,4096,false)==ForwardState::ConflictingWindow);
        x=t;x.entries[2].prefetch=a.memory;
        assert(x.Forward(2,0xf0000000,4096,false)==ForwardState::ConflictingWindow);
        // Memory/prefetch competing on the same path, including partial
        // overlap at the inclusive last byte and the second ancestor.
        x=t;x.entries[0].prefetch=a.memory;
        assert(x.Forward(2,0xf0000000,4096,false)==ForwardState::ConflictingWindow);
        x=t;x.entries[1].memory=a.prefetch;
        assert(x.Forward(2,0xe0000000,4096,true)==ForwardState::ConflictingWindow);
        x=t;x.entries[1].prefetch={WindowState::Declared,0xf0001000,0xf00fffff};
        assert(x.Forward(2,0xf0000000,4096,false)==ForwardState::Covered);
        assert(x.Forward(2,0xf0000000,4097,false)==ForwardState::ConflictingWindow);
        x=t;x.entries[0].prefetch={};
        assert(x.Forward(2,0xe0000000,4096,true)==ForwardState::Disabled);
        // Root-bus address must not bypass enabled downstream windows.
        assert(t.Forward(0,0xf0000000,4096,false)==ForwardState::ConflictingWindow);
        assert(t.Forward(0,0xe0000000,4096,true)==ForwardState::ConflictingWindow);
        assert(t.Forward(0,0xaffff000,4096,false)==ForwardState::RootUnverified);
        assert(t.Forward(0,0xefffffff,2,false)==ForwardState::ConflictingWindow);
        x=t;x.entries[0].memory_enabled=x.entries[1].memory_enabled=false;
        assert(x.Forward(0,0xf0000000,4096,false)==ForwardState::RootUnverified);
        x=t;x.Reject();
        assert(x.Forward(0,0xaffff000,4096,false)==ForwardState::Unknown);
        x=t;x.Add(Capture(Config(0,2,4),0,3));
        assert(x.Route(2).state==RouteState::Ambiguous);
        x=t;x.Add(Capture(Config(0,4,7),0,3));
        assert(x.Route(2).state==RouteState::Ambiguous); // overlapping siblings
        x=t;x.entries[0].subordinate=5;
        assert(x.Route(2).state==RouteState::Ambiguous); // protruding descendant
        x=BridgeTable{};x.Add(b);assert(x.Route(2).state==RouteState::MissingParent);
        x=t;x.Add(a);assert(x.Route(2).state==RouteState::Ambiguous); // duplicate BDF
        x=t;x.Reject();assert(x.Route(2).state==RouteState::Incomplete);
        x=BridgeTable{};for(unsigned i=0;i<BridgeLimit+1;++i)x.Add(a);
        assert(x.count==BridgeLimit && x.Route(2).state==RouteState::Incomplete);
    }
    // Compose an independently supplied root resource template with the
    // real bridge-table checks, without promoting either to authority.
    {
        namespace rr=root_resource_tests;
        namespace root=kos::drivers::gpu::native_root;
        auto bytes=rr::Bus(0,7);
        rr::Add(bytes,4,0,1,0xf0000000,0xf0ffffff,0x1000000);
        rr::Add(bytes,4,0,7,0xe0000000,0xe0ffffff,0x1000000,0x10000000);
        // This translated prefetch range overlaps the first window in CPU space.
        auto aperture=rr::Read(bytes);
        assert(aperture.state==root::State::Ambiguous);
        root::Span translated{};
        assert(root::TranslateRouted(aperture,t,{0,0},2,0xe0000000,4096,true,true,0xffffffff,translated)==root::Match::Unknown);
        bytes=rr::Bus(0,7);
        rr::Add(bytes,4,0,1,0xf0000000,0xf0ffffff,0x1000000);
        rr::Add(bytes,4,0,7,0xe0000000,0xe0ffffff,0x1000000,0x01000000);
        aperture=rr::Read(bytes);
        assert(root::TranslateRouted(aperture,t,{0,0},2,0xe0000000,0x1000000,true,true,0xffffffff,translated)==root::Match::Candidate);
        assert(translated.first==0xe1000000&&translated.last==0xe1ffffff);
        assert(root::TranslateRouted(aperture,t,{0,0},0,0xf0000000,4096,false,true,0xffffffff,translated)==root::Match::RouteDenied);
        assert(!translated.first&&!translated.last);
        auto root_only=t;root_only.entries[0].memory_enabled=root_only.entries[1].memory_enabled=false;
        assert(root::TranslateRouted(aperture,root_only,{0,0},0,0xf0000000,4096,false,true,0xffffffff,translated)==root::Match::Candidate);
        auto competing=t;competing.entries[0].memory=b.prefetch;
        assert(root::TranslateRouted(aperture,competing,{0,0},2,0xe0000000,4096,true,true,0xffffffff,translated)==root::Match::RouteDenied);
        assert(!translated.first&&!translated.last);
        assert(root::TranslateRouted(aperture,t,{0,0},3,0xf0000000,4096,false,true,0xffffffff,translated)==root::Match::RouteDenied);
        assert(root::TranslateRouted(aperture,t,{0,0},2,0xf0ffffff,2,false,true,0xffffffff,translated)==root::Match::RouteDenied);
        auto conflict=t;conflict.entries[2].memory=a.memory;
        assert(root::TranslateRouted(aperture,conflict,{0,0},2,0xf0000000,4096,false,true,0xffffffff,translated)==root::Match::RouteDenied);
        assert(!translated.first&&!translated.last);
        assert(root::TranslateRouted(aperture,t,{1,0},2,0xf0000000,4096,false,true,0xffffffff,translated)==root::Match::WrongRoot);
        bytes=rr::Bus(0,1);rr::Add(bytes,4,0,1,0xf0000000,0xf0ffffff,0x1000000);
        assert(root::TranslateRouted(rr::Read(bytes),t,{0,0},2,0xf0000000,4096,false,true,0xffffffff,translated)==root::Match::WrongRoot);
        bytes=rr::Bus(0,7);rr::Add(bytes,4,0,1,0xf0000000,0xf0000fff,4096);
        assert(root::TranslateRouted(rr::Read(bytes),t,{0,0},2,0xf0000000,8192,false,true,0xffffffff,translated)==root::Match::Outside);
    }
    // Even a full forwarding match is not BAR extent or host authority.
    PagePlan plan{};
    assert(PlanWindow({BarKind::Mem32,0xf0000000,false},{0xf0000000,0x1000000,false},
                      0,4,0x16000000,4096,plan)==Result::NoExtent);
    std::puts("native PCI bridges: inclusive memory windows, bounded ancestry, ambiguous/incomplete denial, not authority PASS");
}
