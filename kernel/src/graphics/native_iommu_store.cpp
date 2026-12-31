#include <drivers/gpu/native_iommu_store.hpp>
#include <memory/pmm.hpp>
#include <memory/paging.hpp>
#include <console/logger.hpp>
#include <lib/stdio.hpp>

namespace kos::drivers::gpu::iommu_firmware {
using kos::memory::PMM;
using kos::memory::Paging;
namespace {
Result result{};
DmarSnapshot dmar{};
IvrsSnapshot ivrs{};
native_acpi_def::Evidence definitions{};
native_acpi_def::Snapshot definition_bytes{};
uint8_t scratch[MaxTable];
// Boot CPU only: never replace an existing mapping. The entire requested
// copy must lie in an explicit ACPI reclaimable/NVS firmware region.
// Never map DRHD/IVHD register addresses, only the ACPI data tables.
struct AcpiReader final : Reader {
    bool Read(uint64_t address,uint8_t* out,uint32_t length) override {
        if (!Span(address,length) || !PMM::FirmwareAcpiRange(address,length)) return false;
        while(length) {
            const uint32_t at=uint32_t(address), page=at&~4095u;
            const uint32_t offset=at&4095u, n=length<4096-offset?length:4096-offset;
            const uint32_t flags=Paging::GetFlags(page);
            const bool temporary=!flags;
            if (temporary) Paging::MapPage(page,page,Paging::Present);
            if (Paging::GetPhys(at)!=at || (Paging::GetFlags(page)&Paging::User)) {
                if(temporary && Paging::GetPhys(page)==page && Paging::GetFlags(page)) Paging::UnmapPage(page);
                return false;
            }
            const auto* src=reinterpret_cast<const volatile uint8_t*>(at);
            for(uint32_t i=0;i<n;++i) out[i]=src[i];
            if(temporary) Paging::UnmapPage(page);
            address+=n;out+=n;length-=n;
        }
        return true;
    }
};
bool BootMapped(uint64_t addr,uint32_t bytes) {
    if(!Span(addr,bytes)) return false;
    const uint64_t end=addr+bytes;
    for(uint64_t a=addr;a<end;a=(a&~4095ull)+4096) {
        if(Paging::GetPhys(uint32_t(a))!=a || !Paging::GetFlags(uint32_t(a)) ||
           (Paging::GetFlags(uint32_t(a))&Paging::User)) return false;
    }
    return true;
}
}
void Capture(const void* boot,uint32_t magic) {
    result={};
    dmar.length=0;
    ivrs.length=0;
    definitions={};
    definition_bytes.Reset();
    const uint64_t addr=reinterpret_cast<uintptr_t>(boot);
    if(magic==0x36d76289u && BootMapped(addr,8)) {
        const auto* bytes=static_cast<const uint8_t*>(boot);
        const uint32_t length=U32(bytes);
        if(length<=MaxBytes && BootMapped(addr,length)) {
            AcpiReader reader;
            const auto root=Handoff(bytes,length);
            result=Discover(reader,root,scratch,sizeof scratch,&dmar,&ivrs);
            definitions=native_acpi_def::DiscoverDefinitions(reader,root,scratch,sizeof scratch,&definition_bytes);
        } else {result.state=State::Invalid;definitions.state=State::Invalid;}
    }
    char line[180];
    kos::sys::snprintf(line,sizeof line,
        "IOMMU firmware: %s; DMAR units=%u IVRS units=%u; DMA disabled (not isolation authority)",
        Name(result.state),unsigned(result.intel_units),unsigned(result.amd_units));
    kos::console::Logger::Log(line);
    kos::sys::snprintf(line,sizeof line,
        "ACPI definitions: %s; FADT=%u DSDT-bytes=%u SSDT=%u; AML not executed",
        native_acpi_def::DefinitionState(definitions.state),unsigned(definitions.fadt),
        unsigned(definitions.dsdt_bytes),unsigned(definitions.ssdt_count));
    kos::console::Logger::Log(line);
}
const Result& Information() {return result;}
const DmarSnapshot& IntelSnapshot() {return dmar;}
const IvrsSnapshot& AmdSnapshot() {return ivrs;}
const native_acpi_def::Evidence& DefinitionInformation() {return definitions;}
const native_acpi_def::Snapshot& DefinitionSnapshot() {return definition_bytes;}
}
