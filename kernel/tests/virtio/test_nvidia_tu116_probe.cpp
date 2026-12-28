#include <drivers/gpu/nvidia_tu116_probe.hpp>
#include <cassert>
#include <cstdio>
using namespace kos::drivers::gpu;
using namespace nvidia_tu116;
static native_pci::Device Board() {
    native_pci::Device d{};
    d.vendor=0x10de; d.device=0x2182; d.subsystem_vendor=0x103c;
    d.subsystem_device=0x8556; d.revision=0xa1; d.slot=1;
    d.memory_enabled=true;
    d.bars[0]={native_pci::BarKind::Mem32,0xf0000000,false};
    return d;
}
int main() {
    const auto board=Board();
    const native_pci::Resource extent{board.bars[0].base,0x1000000,true};
    constexpr unsigned va=0x16000000;
    ProbePlan p{};
    assert(PlanBoot0(board,extent,true,va,p)==Gate::Planned);
    assert(p.page.physical_page==extent.base && p.page.virtual_page==va &&
           p.page.pages==1 && p.page.byte_offset==0 && p.page.bytes==4);
    assert(PlanBoot0(board,extent,false,va,p)==Gate::UnsafeBench && !p.page.pages);
    auto d=board;
    d.vendor=0x1002; assert(PlanBoot0(d,extent,true,va,p)==Gate::OtherBoard);
    d=board; d.device=0x2191; assert(PlanBoot0(d,extent,true,va,p)==Gate::OtherBoard);
    d=board; d.subsystem_device=0xffff; assert(PlanBoot0(d,extent,true,va,p)==Gate::OtherBoard);
    d=board; d.subsystem_vendor=0xffff; assert(PlanBoot0(d,extent,true,va,p)==Gate::OtherBoard);
    d=board; d.revision=0xa2; assert(PlanBoot0(d,extent,true,va,p)==Gate::OtherBoard);
    d=board; d.subclass=2; assert(PlanBoot0(d,extent,true,va,p)==Gate::OtherBoard);
    d=board; d.interface_id=1; assert(PlanBoot0(d,extent,true,va,p)==Gate::OtherBoard);
    d=board; d.slot=32; assert(PlanBoot0(d,extent,true,va,p)==Gate::OtherBoard);
    d=board; d.function=8; assert(PlanBoot0(d,extent,true,va,p)==Gate::OtherBoard);
    d=board; d.memory_enabled=false; assert(PlanBoot0(d,extent,true,va,p)==Gate::InactiveMemory);
    d=board; d.bus_master=true; assert(PlanBoot0(d,extent,true,va,p)==Gate::ActiveBusMaster);
    d=board; d.bars[0].prefetchable=true;
    assert(PlanBoot0(d,extent,true,va,p)==Gate::InvalidAperture && !p.page.pages);
    d=board; d.bars[0].kind=native_pci::BarKind::Io;
    assert(PlanBoot0(d,extent,true,va,p)==Gate::InvalidAperture && !p.page.pages);
    d=board; d.bars[0].base=0;
    assert(PlanBoot0(d,extent,true,va,p)==Gate::InvalidAperture && !p.page.pages);
    d=board; d.bars[0]={native_pci::BarKind::Mem64,0x100000000ull,false};
    assert(PlanBoot0(d,{d.bars[0].base,extent.size,true},true,va,p)==Gate::InvalidAperture &&
           p.aperture==native_pci::Result::Above4G && !p.page.pages);
    assert(PlanBoot0(board,{extent.base,extent.size,false},true,va,p)==Gate::InvalidAperture &&
           p.aperture==native_pci::Result::NoExtent && !p.page.pages);
    assert(PlanBoot0(board,{extent.base+4096,extent.size,true},true,va,p)==Gate::InvalidAperture);
    assert(PlanBoot0(board,extent,true,va+1,p)==Gate::InvalidAperture);
    Silicon id{};
    constexpr unsigned sample=0x168000a1; // synthetic, never obtained from hardware
    assert(DecodeBoot0(sample,sample,id)==Identity::Tu116 && id.chip==0x168 && id.major==10 && id.minor==1);
    assert(DecodeBoot0(0x168000b2,0x168000b2,id)==Identity::Tu116 && id.major==11 && id.minor==2);
    assert(DecodeBoot0(sample,0,id)==Identity::InvalidRead && !id.chip);
    assert(DecodeBoot0(0xffffffffu,sample,id)==Identity::InvalidRead && !id.chip);
    assert(DecodeBoot0(sample,sample+1,id)==Identity::Unstable && !id.chip);
    assert(DecodeBoot0(0x167000a1,0x167000a1,id)==Identity::OtherChip && !id.chip);
    assert(DecodeBoot0(sample|0x100,sample|0x100,id)==Identity::OtherChip && !id.chip);
    assert(DecodeBoot0(0xa1008016,0xa1008016,id)==Identity::OtherChip && !id.chip);
    std::puts("TU116: exact board gate, single-register plan and stable silicon decoder PASS (synthetic only)");
}
