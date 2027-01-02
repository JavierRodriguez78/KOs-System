#include <drivers/gpu/native_pci.hpp>
#include <drivers/gpu/native_pci_ea.hpp>
#include <drivers/gpu/native_pci_conflicts.hpp>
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

// Synthetic type-0 config space. The callback refuses unaligned or extended
// reads; only registered DWORDs can be touched. No bus or device writes.
struct EaCfg {
    uint32_t regs[64]{};
    unsigned reads=0;
    uint32_t operator()(uint32_t off) {
        assert(!(off&3u) && off<256); ++reads; return regs[off/4];
    }
    void Put(unsigned off,uint32_t value){assert(off%4==0 && off<256); regs[off/4]=value;}
};
static EaCfg SingleEa(uint32_t header=0x80000002u,uint32_t base=0xf0000000u,
                      uint32_t max=0x000ffffcu,unsigned count=1) {
    EaCfg c{}; c.Put(0,0x218210de); c.Put(4,0x00100002u); c.Put(0x34,0x40);
    c.Put(0x40,0x14u|(count<<16)); c.Put(0x44,header); c.Put(0x48,base); c.Put(0x4c,max);
    return c;
}
static void TestEa() {
    Device d{}; d.vendor=0x10de; d.device=0x2182; d.memory_enabled=true;
    d.bars[0]={BarKind::Mem32,0xf0000000u,false};
    d.bars[1]={BarKind::Mem64,0x80000000u,false};
    d.bars[2]={BarKind::Continuation,0,false};
    d.bars[3]={BarKind::Mem32,0xe0000000u,true};
    d.rom=DecodeRom(0);
    auto prepare=[&](EaCfg& c) {
        c.Put(4,c.regs[1]|2u);
        c.Put(0x10,0xf0000000u);
        c.Put(0x14,uint32_t(d.bars[1].base)|4u);
        c.Put(0x18,uint32_t(d.bars[1].base>>32));
        c.Put(0x1c,0xe0000008u);
    };
    auto parse=[&](EaCfg& c){ prepare(c);return CaptureEa([&](uint32_t off){return c(off);},d); };
    auto bad=[&](EaCfg c) {
        auto r=parse(c); assert(r.state==EaState::Malformed);
        for(auto b:r.bars) assert(b.state==EaBarState::NoEntry && !b.base && !b.size);
        assert(c.reads<=128);
    };
    {
        EaCfg c{}; c.Put(0,0x218210de);
        auto r=parse(c);assert(r.state==EaState::Absent && c.reads==24);
        c=SingleEa();c.Put(0x40,0x05u);r=parse(c);
        assert(r.state==EaState::Absent && r.capabilities==1);
        c=SingleEa(0x80000002u,0xf0000000u,0xffffcu,0);r=parse(c);
        assert(r.state==EaState::NoEntries && r.capabilities==1);
    }
    {
        auto c=SingleEa(); auto r=parse(c);
        assert(r.state==EaState::Declared && r.entries==1 && r.capabilities==1);
        assert(r.bars[0].state==EaBarState::Candidate &&
               r.bars[0].base==0xf0000000u && r.bars[0].size==0x100000u);
        // A declared extent is explicitly not a trusted platform Resource.
        PagePlan p{};
        assert(PlanWindow(d.bars[0],{r.bars[0].base,r.bars[0].size,false},
                          0,4,0x16000000,4096,p)==Result::NoExtent);
        // Valid linked list may not be sorted by offset.
        c.Put(0x34,0x80);c.Put(0x80,0x4005);r=parse(c);
        assert(r.state==EaState::Declared && r.capabilities==2 &&
               r.bars[0].state==EaBarState::Candidate);
    }
    {
        auto c=SingleEa(0x80000013u,0x80000002u,0x001ffffcu);
        c.Put(0x50,0); auto r=parse(c);
        assert(r.bars[1].state==EaBarState::Candidate && r.bars[1].size==0x200000u);
        c.Put(0x50,1); d.bars[1].base=0x180000000ull; r=parse(c);
        assert(r.bars[1].state==EaBarState::Above4G);
        d.bars[1].base=0x80000000u;
        // Upper words follow the two low fields (not interleaved).
        c=SingleEa(0x80000014u,0x80000002u,0x001ffffeu);
        c.Put(0x50,0);c.Put(0x54,0);r=parse(c);
        assert(r.bars[1].state==EaBarState::Candidate && r.bars[1].size==0x200000u);
    }
    for(auto header:{0x00000002u,0xc0000002u,0x80000102u,0x80000032u}) {
        auto c=SingleEa(header);auto r=parse(c);
        assert(r.state==EaState::Declared);
        const auto expected=header==0x00000002u?EaBarState::Disabled:
            header==0xc0000002u?EaBarState::Writable:EaBarState::Unsupported;
        assert(r.bars[(header>>4)&15].state==expected);
    }
    {
        auto c=SingleEa(0x80000002u,0xe0000000u);
        assert(parse(c).bars[0].state==EaBarState::Mismatch);
        c=SingleEa(0x80000002u,0xf0000000u,0x00001000u);
        assert(parse(c).bars[0].state==EaBarState::BadRange);
        c=SingleEa(0x80000002u,0xf0000000u,0x00000ffcu);
        assert(parse(c).bars[0].state==EaBarState::Candidate);
    }
    for(unsigned pointer:{0u,0x3cu,0x41u,0xffu}) {
        auto c=SingleEa();c.Put(0x34,pointer);bad(c);
    }
    {
        auto c=SingleEa();c.Put(0x40,0x00014014u);bad(c); // cycle
        c=SingleEa();c.Put(0x40,0x00018014u);c.Put(0x80,0x14);bad(c); // duplicate EA
        c=SingleEa();c.Put(0x40,0x00014814u);c.Put(0x48,0x05);bad(c); // another cap inside EA
        c=SingleEa();c.Put(0x34,0xfcu);c.Put(0xfc,0x00010014u);bad(c); // truncated
        c=SingleEa(0x80000001u);bad(c); // enabled entry too short
        c=SingleEa(0x80000002u,0xf0000002u);bad(c); // missing high DWORD
        c=SingleEa(0x80000003u,0xf0000000u);bad(c); // unexpected extra DWORD
        c=SingleEa(0x80000002u,0xf0000001u);bad(c); // reserved field bit
        c=SingleEa(0x80000002u,0xf0000000u,0xffffdu);bad(c);
        c=SingleEa(0x80000014u,0xfffffffEu,0x00000ffeu);
        c.Put(0x50,0xffffffffu);c.Put(0x54,0);bad(c); // base+span overflow
        c=SingleEa(0x80000003u,0xf0000000u,0xfffffffeu);c.Put(0x50,0xffffffffu);bad(c); // size overflow
        c=SingleEa(0x80000002u,0xf0000000u,0xffffcu,2);
        c.Put(0x50,0x80000002u);c.Put(0x54,0xf0000000u);c.Put(0x58,0xffffcu);bad(c); // duplicate BAR
        c=SingleEa(0x80000002u,0xf0000000u,0xffffcu,2);
        c.Put(0x50,0x80000012u);c.Put(0x54,0xf0000000u);c.Put(0x58,0xffffcu);bad(c); // endpoint overlap
        c=SingleEa(0x80000002u,0xf0000000u,0xffffcu,63);bad(c); // truncated list
        c=SingleEa();c.Put(0,0xffffffff);bad(c); // inaccessible or changed device
    }
    {
        // Full conventional chain traversal bounded to 48 headers.
        EaCfg c{};c.Put(0,0x218210de);c.Put(4,1u<<20);c.Put(0x34,0x40);
        for(unsigned p=0x40;p<0x100;p+=4) c.Put(p,5u|((p==0xfc?0u:p+4)<<8));
        auto r=parse(c);assert(r.state==EaState::Absent && r.capabilities==48 && c.reads==122);
    }
    {
        auto check=[&](EaCfg c,unsigned offset,uint32_t delta,bool unstable=true) {
            prepare(c);
            unsigned reads=0;
            auto r=CaptureEa([&](uint32_t off){
                auto value=c(off);
                if(off==offset && ++reads==2) value^=delta;
                return value;
            },d);
            assert(reads==2 && c.reads<=128);
            if(unstable) {
                assert(r.state==EaState::Malformed && !r.entries && !r.capabilities);
                for(auto b:r.bars) assert(b.state==EaBarState::NoEntry && !b.base && !b.size);
            } else assert(r.state==EaState::Declared && r.bars[0].state==EaBarState::Candidate);
        };
        // Relevant identity, BAR, pointer, capability and EA payload changes.
        for(unsigned offset:{0u,4u,8u,0x0cu,0x10u,0x14u,0x18u,0x1cu,0x20u,
                             0x24u,0x2cu,0x30u,0x34u,0x40u,0x44u,0x48u,0x4cu})
            check(SingleEa(),offset,offset==0x0c?0x10000u:offset==4?4u:1u);
        check(SingleEa(),4,1u<<20);
        check(SingleEa(),0x40,1u<<16);
        // Unrelated volatile PCI status and other capability payload ignored.
        check(SingleEa(),4,1u<<31,false);
        auto chain=SingleEa(); chain.Put(0x34,0x80);chain.Put(0x80,0x4005u);
        check(chain,0x80,1u<<24,false);
        check(chain,0x80,1u<<8);
        // No-cap and empty-EA early exits must also verify stability.
        EaCfg absent{};absent.Put(0,0x218210de);
        check(absent,4,1u<<20);
        check(SingleEa(0x80000002u,0xf0000000u,0xffffcu,0),0x40,1u<<16);
        // A BAR changed between inventory and the first EA read is stale.
        auto c=SingleEa();prepare(c);c.Put(0x10,0xf0100000u);
        assert(CaptureEa([&](uint32_t off){return c(off);},d).state==EaState::Malformed);
        // Same BDF/vendor/device, but base class alone changed.
        c=SingleEa();prepare(c);c.Put(8,0x03000000u);
        assert(CaptureEa([&](uint32_t off){return c(off);},d).state==EaState::Malformed);
        d.base_class=3;
        assert(CaptureEa([&](uint32_t off){return c(off);},d).state==EaState::Declared);
        d.base_class=0;
    }
    std::puts("native PCI EA: bounded list, fixed declarations, overflow/overlap refusal and no extent authority PASS");
}

static void TestEndpointConflicts() {
    // Network-class endpoint, not a display. No writes or extended reads.
    EaCfg cfg{};cfg.Put(0,0x100e8086);cfg.Put(4,2);cfg.Put(8,0x02000001);
    cfg.Put(0x10,0xf0000080u);cfg.Put(0x14,0x40000004u);cfg.Put(0x18,2);
    Device peer{};
    auto read=[&](uint32_t off){return cfg(off);};
    assert(CaptureEndpoint(read,0,3,1,peer)==EndpointState::Captured);
    assert(peer.vendor==0x8086 && peer.device==0x100e && peer.slot==3 && peer.function==1 &&
           peer.base_class==2);
    assert(peer.bars[0].base==0xf0000080u && peer.bars[1].base==0x240000000ull);
    assert(peer.bars[2].kind==BarKind::Continuation && cfg.reads<=24);
    cfg.Put(0x0c,0x00010000u);cfg.reads=0;
    OtherHeaderIdentity other{};
    assert(CaptureEndpoint(read,0,3,1,peer,&other)==EndpointState::OtherHeader &&
           cfg.reads==4 && !peer.vendor && other.id==0x100e8086 && other.bus==0 &&
           other.slot==3 && other.function==1 && other.header==1);
    // Only identity and header type were read. Do not trust a changed header.
    unsigned seen=0;
    assert(CaptureEndpoint([&](uint32_t off){
        auto v=cfg(off);return off==0x0c&&++seen==2?v^0x10000u:v;
    },0,3,1,peer,&other)==EndpointState::Unstable && !other.id && !peer.vendor);
    seen=0;
    assert(CaptureEndpoint([&](uint32_t off){
        auto v=cfg(off);return off==0&&++seen==2?v^0x10000u:v;
    },0,3,1,peer,&other)==EndpointState::Unstable && !other.id && !peer.vendor);
    cfg.Put(0x0c,0);
    unsigned reads=0;
    assert(CaptureEndpoint([&](uint32_t off){
        if(off==0x10 && ++reads==2) return 0xf0001080u;
        return cfg(off);
    },0,3,1,peer)==EndpointState::Unstable && !peer.vendor);
    assert(CaptureEndpoint(read,0,3,1,peer)==EndpointState::Captured);

    Device gpu{};gpu.vendor=0x10de;gpu.device=0x2182;gpu.slot=2;gpu.memory_enabled=true;
    gpu.bars[0]={BarKind::Mem32,0xf0000000u,false};
    gpu.bars[1]={BarKind::Mem64,0x240000000ull,false};
    EaEvidence gpu_ea{};
    gpu_ea.bars[0]={EaBarState::Candidate,0xf0000000u,0x200000u};
    gpu_ea.bars[1]={EaBarState::Above4G,0x240000000ull,0x2000u};
    EaEvidence peer_ea{};
    // Even memory-decode disabled addresses can be conflicting assignments;
    // no claim of actual concurrent decode is made.
    peer.memory_enabled=false;
    EndpointTable table{};
    table.Add(gpu,gpu_ea);table.Add(peer,peer_ea);table.OtherHeader();
    auto r=table.Inspect(gpu,gpu_ea);
    assert(!r.incomplete && r.peer_functions==1 && r.compared==4 &&
           r.same_page==2 && r.ea_hit==2 && r.unknown==4);
    // Peer EA declaration overlapping the target's base despite different pages.
    Device lower{};lower.vendor=0x1234;lower.device=1;lower.slot=4;
    lower.bars[0]={BarKind::Mem32,0xe0000000u,false};
    EaEvidence lower_ea{};lower_ea.bars[0]={EaBarState::Candidate,0xe0000000u,0x20000000u};
    table.Add(lower,lower_ea);
    r=table.Inspect(gpu,gpu_ea);
    assert(r.peer_functions==2 && r.compared==6 && r.same_page==2 && r.ea_hit==3 && r.unknown==4);
    // Adjacent boundary: no overlap, no alias conclusion (unknown other sizes).
    assert(!Contains(0xfffff000u,0x1000u,0x100000000ull));
    assert(!Contains(0x1000u,0,0x1000u));
    assert(DeclaredSize(gpu.bars[1],{EaBarState::Candidate,0x240000000ull,~uint64_t(0)})==0);
    assert(DeclaredSize(gpu.bars[0],{EaBarState::Candidate,0xf0001000u,0x1000})==0);
    Device inconsistent=gpu;inconsistent.bars[0].base+=0x1000;
    assert(table.Inspect(inconsistent,gpu_ea).incomplete);
    inconsistent=gpu;inconsistent.base_class=3;
    assert(table.Inspect(inconsistent,gpu_ea).incomplete);
    inconsistent=gpu;inconsistent.revision=1;assert(table.Inspect(inconsistent,gpu_ea).incomplete);
    inconsistent=gpu;inconsistent.subclass=1;assert(table.Inspect(inconsistent,gpu_ea).incomplete);
    inconsistent=gpu;inconsistent.interface_id=1;assert(table.Inspect(inconsistent,gpu_ea).incomplete);
    inconsistent=gpu;inconsistent.subsystem_vendor=1;assert(table.Inspect(inconsistent,gpu_ea).incomplete);
    inconsistent=gpu;inconsistent.subsystem_device=1;assert(table.Inspect(inconsistent,gpu_ea).incomplete);
    inconsistent=gpu;inconsistent.bus_master=true;assert(table.Inspect(inconsistent,gpu_ea).incomplete);
    auto malformed=table;malformed.count=EndpointLimit+1;
    assert(malformed.Inspect(gpu,gpu_ea).incomplete);
    table.Add(peer,peer_ea);assert(table.Inspect(gpu,gpu_ea).incomplete && table.count==3);
    EndpointTable overflow{};
    for(unsigned i=0;i<EndpointLimit;++i) {
        Device d{};d.vendor=1;d.device=1;d.bus=uint8_t(i+1);
        overflow.Add(d,{});
    }
    assert(overflow.count==EndpointLimit && !overflow.incomplete);
    overflow.Add(gpu,gpu_ea);assert(overflow.incomplete && overflow.count==EndpointLimit);
    std::puts("native PCI peer conflicts: stable type0, page/EA evidence, unknown extents and bounds PASS");
}

static void TestRomEvidence() {
    assert(DecodeRom(0).state==RomState::NoBase);
    assert(DecodeRom(1).state==RomState::Unknown);
    assert(DecodeRom(0xffffffffu).state==RomState::Unknown);
    for(unsigned i=1;i<=10;++i) assert(DecodeRom(0xe0000000u|(1u<<i)).state==RomState::Unknown);
    assert(DecodeRom(0xfffff800u).state==RomState::Disabled);
    assert(DecodeRom(0xfffff801u).base==0xfffff800u);
    EaCfg cfg{};cfg.Put(0,0x218210de);cfg.Put(8,0x03000000);
    cfg.Put(0x10,0x80000000);cfg.Put(0x30,0x80001801);
    Device gpu{},peer{};
    auto read=[&](uint32_t off){return cfg(off);};
    assert(Capture(read,0,2,0,gpu) && gpu.rom.state==RomState::Enabled &&
           gpu.rom.base==0x80001800);
    assert(CaptureEndpoint(read,0,2,0,peer)==EndpointState::Captured && SameRom(gpu.rom,peer.rom));
    unsigned rom_reads=0;
    auto unstable=[&](uint32_t off){
        if(off==0x30 && ++rom_reads==2) return 0x80002800u;
        return cfg(off);
    };
    Device d{};
    assert(CaptureEndpoint(unstable,0,2,0,d)==EndpointState::Unstable && !d.vendor);
    rom_reads=0;
    assert(Capture(unstable,0,2,0,d) && d.rom.state==RomState::Unknown);
    gpu.rom=DecodeRom(0);
    EaEvidence ea{};ea.state=EaState::Declared;
    ea.bars[0]={EaBarState::Candidate,0x80000000,0x2000};
    peer=gpu;peer.slot=3;peer.rom=DecodeRom(0x80001800u);
    EndpointTable t{};t.Add(gpu,ea);t.Add(peer,{});
    auto r=t.Inspect(gpu,ea);
    assert(!r.incomplete && r.rom_assigned==1 && !r.rom_enabled &&
           r.rom_unknown==1 && r.rom_hits==1);
    // Exact endpoint boundary: still unresolved, not a confirmed hit.
    t.entries[1].device.rom=DecodeRom(0x80002001u);
    r=t.Inspect(gpu,ea);
    assert(r.rom_assigned==1 && r.rom_enabled==1 && r.rom_unknown==1 && !r.rom_hits);
    // Own ROM counts too, including a base on the same page of unknown BAR.
    gpu.rom=DecodeRom(0x80000800);t.entries[0].device.rom=gpu.rom;
    t.entries[0].ea={};
    r=t.Inspect(gpu,{});
    assert(!r.incomplete && r.rom_hits==1 && r.rom_unknown==2);
    t.entries[0].ea=ea;
    t.entries[0].device.rom=DecodeRom(0);
    assert(t.Inspect(gpu,ea).incomplete);
    t.entries[1].device.rom=DecodeRom(0xffffffffu);
    gpu.rom=DecodeRom(0);r=t.Inspect(gpu,ea);
    assert(!r.incomplete && r.rom_unknown==1 && !r.rom_assigned && !r.rom_hits);
    t.entries[1].device.rom=DecodeRom(0);r=t.Inspect(gpu,ea);
    assert(!r.incomplete && !r.rom_unknown && !r.rom_hits);
    std::puts("native PCI type0 ROM: stable base/enable, unresolved extents, own/peer conflict evidence PASS");
}
int main() {
    TestRomEvidence();
    TestEa();
    TestEndpointConflicts();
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
    assert(cfg.reads==24 && d.vendor==0x10de && d.device==0x2182 && d.base_class==3);
    {
        const auto stable=cfg;
        for(unsigned offset:{0u,4u,8u,0x0cu,0x10u,0x14u,0x18u,0x1cu,0x20u,0x24u,0x2cu}) {
            auto c=stable;unsigned seen=0;Device stale{};
            const uint32_t mask=offset==0x0c?0x10000u:offset==8?0x01000000u:1u;
            assert(!Capture([&](uint32_t off){
                auto v=c(off);return off==offset&&++seen==2?v^mask:v;
            },9,2,1,stale));
            assert(!stale.vendor);
        }
        auto c=stable;unsigned seen=0;Device unchanged{};
        assert(Capture([&](uint32_t off){
            auto v=c(off);return off==4&&++seen==2?v^0x80000000u:v;
        },9,2,1,unchanged)&&unchanged.base_class==3);
        // A second inaccessible command read must not be masked as stable.
        c=stable;c.regs[1]=0xffffu;seen=0;
        assert(!Capture([&](uint32_t off){
            auto v=c(off);return off==4&&++seen==2?0xffffffffu:v;
        },9,2,1,unchanged)&&!unchanged.vendor);
        c=stable;c.regs[1]=0xffffu;seen=0;
        assert(CaptureEndpoint([&](uint32_t off){
            auto v=c(off);return off==4&&++seen==2?0xffffffffu:v;
        },9,2,1,unchanged)==EndpointState::Unstable&&!unchanged.vendor);
    }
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
