#include <graphics/gpu_accel.hpp>

#include <arch/x86/hardware/pci/peripheral_component_intercontroller.hpp>
#include <arch/x86/hardware/pci/peripheral_component_inter_constants.hpp>
#include <console/logger.hpp>
#include <drivers/gpu/vmsvga.hpp>
#include <drivers/gpu/native_pci_bridge.hpp>
#include <drivers/gpu/native_pci.hpp>
#include <drivers/gpu/native_pci_ea.hpp>
#include <drivers/gpu/native_pci_conflicts.hpp>
#include <drivers/gpu/native_pci_peers.hpp>
#include <drivers/gpu/native_root_check.hpp>
#include <drivers/gpu/native_iommu_store.hpp>
#include <drivers/gpu/native_iommu_requester.hpp>
#include <drivers/gpu/native_iommu_amd_requester.hpp>
#include <drivers/gpu/native_dma_reservations.hpp>
#include <drivers/gpu/native_dma_peer_units.hpp>
#include <memory/pmm.hpp>
#include <lib/stdio.hpp>
#include <drivers/gpu/virtio_display.hpp>

namespace kos {
namespace gfx {
namespace gpu {

namespace {

GpuDeviceInfo g_info = {false, false, false, false, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
bool g_backend_ready = false;
const char* g_backend_name = "cpu-fallback";
bool g_enabled = true;
bool g_hw_cursor = false;
namespace native = kos::drivers::gpu::native_pci;
namespace iommu_fw = kos::drivers::gpu::iommu_firmware;
namespace iommu_amd = kos::drivers::gpu::iommu_firmware;
namespace mcfg = kos::drivers::gpu::native_mcfg;
namespace root_check = kos::drivers::gpu::native_root_check;
namespace reservations = kos::drivers::gpu::native_dma_reservations;
namespace peer_units = kos::drivers::gpu::native_dma_peer_units;
native::BridgeTable g_bridges{};
native::EndpointTable g_endpoints{};
constexpr unsigned kDisplayLimit=8;
native::Device g_inventory[kDisplayLimit]{};
native::EaEvidence g_ea[kDisplayLimit]{};

struct BridgeEvidence { native::RouteState route; uint8_t depth; const char* bar0; };
BridgeEvidence g_bridge_evidence[kDisplayLimit]{};
native::ConflictEvidence g_conflicts[kDisplayLimit]{};
native::BridgeResourceEvidence g_bridge_resources[kDisplayLimit]{};
native::PeerEvidence g_peers[kDisplayLimit]{};
peer_units::Evidence g_peer_units[kDisplayLimit]{};
root_check::Summary g_root_checks[kDisplayLimit]{};
iommu_fw::RequesterEvidence g_requester[kDisplayLimit]{};
iommu_amd::AmdRequesterEvidence g_amd_requester[kDisplayLimit]{};
struct ReservationSummary { reservations::State state; unsigned records,ranges; };
ReservationSummary g_reservations[kDisplayLimit]{};
unsigned g_inventory_count=0;
bool g_inventory_truncated=false;
bool g_boot_exclusions_available=false;

static inline bool IsDisplayClass(uint8_t class_id, uint8_t subclass_id) {
    if (class_id != 0x03u) return false;
    return (subclass_id == 0x00u || subclass_id == 0x02u || subclass_id == 0x80u);
}

static inline bool IsVmwareSvga(const GpuDeviceInfo& d) {
    return d.vendor_id == 0x15ADu && d.device_id == 0x0405u && d.bar0_is_io;
}

static inline int ScoreDevice(const GpuDeviceInfo& d) {
    int score = d.compatible ? 100 : 0;
    if (d.subclass_id == 0x00u) score += 10; // VGA
    if (d.subclass_id == 0x02u) score += 9;  // 3D
    if (d.mmio_bar0 != 0) score += 3;
    if (d.bar0_is_io) score += 2;
    return score;
}

} // namespace

void ProbePCI() {
    if (g_info.probed) return;
    g_info.probed = true;
    g_backend_ready = false;
    g_backend_name = "cpu-fallback";

    using namespace kos::arch::x86::hardware::pci;
    PeripheralComponentIntercontroller pci;

    GpuDeviceInfo best = g_info;
    int bestScore = -1;

    for (uint16_t bus = 0; bus < 256; ++bus) {
        for (uint16_t dev = 0; dev < 32; ++dev) {
            const uint16_t vendor=pci.Read(bus,dev,0,PCI_VENDOR_ID_OFFSET);
            if (vendor==PCI_INVALID_VENDOR_1 || vendor==PCI_INVALID_VENDOR_2) continue;
            const uint16_t fnCount = pci.DeviceHasFunctions(bus, dev) ? 8 : 1;
            for (uint16_t fn = 0; fn < fnCount; ++fn) {
                auto d = pci.GetDeviceDescriptor(bus, dev, fn);
                if (d.vendor_id == PCI_INVALID_VENDOR_1 || d.vendor_id == PCI_INVALID_VENDOR_2) {
                    if (fn == 0) break;
                    continue;
                }
                const auto read=[&](uint32_t offset){return pci.Read(bus,dev,fn,offset);};
                // Classify each BDF once into the endpoint or non-type-0
                // inventory. Only that same stable non-type-0 identity can
                // yield a bridge; matching independent counts is insufficient.
                if(g_endpoints.count>=native::EndpointLimit) {
                    g_endpoints.Reject();g_bridges.Reject();
                } else {
                    native::Device peer{};
                    native::OtherHeaderIdentity other{};
                    const auto state=native::CaptureEndpoint(read,uint8_t(bus),uint8_t(dev),uint8_t(fn),peer,&other);
                    if(state==native::EndpointState::Captured)
                        g_endpoints.Add(peer,native::CaptureEa(read,peer));
                    else if(state==native::EndpointState::OtherHeader) {
                        g_endpoints.OtherHeader();
                        native::Bridge bridge{};
                        if(native::CaptureBridge(read,uint8_t(bus),uint8_t(dev),uint8_t(fn),bridge,&other))
                            g_bridges.Add(bridge);
                        else { g_bridges.Reject();g_endpoints.Reject(); }
                    } else { g_endpoints.Reject();g_bridges.Reject(); }
                }
                if (d.class_id != 3u) continue;
                native::Device snapshot{};
                if (!native::Capture(read,uint8_t(bus),uint8_t(dev),uint8_t(fn),snapshot))
                    continue;
                if(g_inventory_count<kDisplayLimit) {
                    g_inventory[g_inventory_count]=snapshot;
                    g_ea[g_inventory_count]=native::CaptureEa(read,snapshot);
                    ++g_inventory_count;
                } else g_inventory_truncated=true;
                if (!IsDisplayClass(d.class_id, d.subclass_id)) continue;

                GpuDeviceInfo cand = {};
                cand.probed = true;
                cand.present = true;
                cand.vendor_id = d.vendor_id;
                cand.device_id = d.device_id;
                cand.class_id = d.class_id;
                cand.subclass_id = d.subclass_id;
                cand.interface_id = d.interface_id;
                cand.bus = bus;
                cand.device = dev;
                cand.function = fn;
                const auto& bar=snapshot.bars[0];
                // Preserve the legacy VMSVGA raw I/O BAR contract; never
                // truncate a 64-bit MMIO address into a 32-bit pointer.
                cand.bar0=read(0x10);
                cand.bar0_is_io=bar.kind==native::BarKind::Io && bar.base;
                if ((bar.kind==native::BarKind::Mem32 || bar.kind==native::BarKind::Mem64)
                    && bar.base<=0xffffffffull) cand.mmio_bar0=uint32_t(bar.base);
                cand.compatible = IsVmwareSvga(cand);

                const int score = ScoreDevice(cand);
                if (score > bestScore) {
                    best = cand;
                    bestScore = score;
                }
            }
        }
    }

    // Evaluate the complete bounded snapshot once, before publishing the
    // cached diagnostic. No configuration traffic or repeated topology
    // traversal occurs on the user-mode gpuinfo path.
    g_boot_exclusions_available=kos::memory::PMM::BootResourceExclusionsAvailable();
    for(unsigned n=0;n<g_inventory_count;++n) {
        const auto& d=g_inventory[n];
        const auto route=g_bridges.Route(d.bus);
        const auto& bar0=d.bars[0];
        const char* forwarding="none";
        if((bar0.kind==native::BarKind::Mem32 || bar0.kind==native::BarKind::Mem64) && bar0.base)
            forwarding=native::ForwardDescription(g_bridges.Forward(d.bus,bar0.base&~uint64_t(4095),4096,bar0.prefetchable));
        g_bridge_evidence[n]={route.state,route.depth,forwarding};
        g_conflicts[n]=g_endpoints.Inspect(d,g_ea[n]);
        g_bridge_resources[n]=native::InspectBridgeResources(g_bridges,g_endpoints.other_headers,d,g_ea[n]);
        g_peers[n]=native::InspectPeers(g_endpoints,g_bridges,d);
        g_root_checks[n]=root_check::Inspect(iommu_fw::StaticRootInformation(),g_bridges,d,
            g_ea[n],g_conflicts[n],iommu_fw::McfgInformation(),kos::memory::PMM::FirmwareMapAvailable(),
            [](uint64_t base,uint64_t size){return kos::memory::PMM::FirmwareRamOverlap(base,size);},
            [](uint64_t base,uint64_t size){return kos::memory::PMM::BootResourceOverlap(base,size);});
        g_requester[n]=iommu_fw::Requester(iommu_fw::Information(),iommu_fw::IntelSnapshot(),g_bridges,d);
        g_amd_requester[n]=iommu_amd::AmdRequester(iommu_amd::Information(),iommu_amd::AmdSnapshot(),g_bridges,d);
        const auto reserved=reservations::Inspect(iommu_fw::Information(),iommu_fw::IntelSnapshot(),
                              iommu_fw::AmdSnapshot(),g_bridges,d);
        g_reservations[n]={reserved.state,reserved.records,reserved.count};
        g_peer_units[n]=peer_units::Inspect(iommu_fw::Information(),iommu_fw::IntelSnapshot(),
                             iommu_fw::AmdSnapshot(),g_endpoints,g_bridges,d);
    }

    if (bestScore >= 0) {
        g_info = best;
        if (g_info.compatible) {
            kos::console::Logger::Log("GPU: VMSVGA candidate detected");
            kos::console::Logger::LogKV("GPU backend", "vmsvga(pending init)");
        } else {
            kos::console::Logger::Log("GPU: display controller detected (fallback compositor mode)");
            kos::console::Logger::LogKV("GPU backend", "cpu-fallback");
        }
    } else {
        kos::console::Logger::Log("GPU: no PCI display controller detected");
        kos::console::Logger::LogKV("GPU backend", "cpu-fallback");
    }
}

void DescribePciInventory(void (*sink)(void*,const char*),void* ctx) {
    char line[180];
    if(!g_info.probed) { sink(ctx,"gpuinfo: PCI display inventory: not probed"); return; }
    kos::sys::snprintf(line,sizeof line,"gpuinfo: PCI display inventory: %u device(s)%s (read-only; native MMIO/DMA not initialized)",
        g_inventory_count,g_inventory_truncated?"+":"");
    sink(ctx,line);
    sink(ctx,kos::memory::PMM::FirmwareMapAvailable()
        ? "gpuinfo: firmware RAM map available; not BAR extent authority"
        : "gpuinfo: firmware RAM map unavailable; native mapping denied");
    sink(ctx,g_boot_exclusions_available
        ? "gpuinfo: boot resource exclusions=declared; not authority"
        : "gpuinfo: boot resource exclusions=unknown; not authority");
    const auto& iommu=kos::drivers::gpu::iommu_firmware::Information();
    kos::sys::snprintf(line,sizeof line,"gpuinfo: IOMMU %s DMAR=%u IVRS=%u; native DMA disabled",
        kos::drivers::gpu::iommu_firmware::Name(iommu.state),unsigned(iommu.intel_units),unsigned(iommu.amd_units));
    sink(ctx,line);
    const auto& ecam=kos::drivers::gpu::iommu_firmware::McfgInformation();
    unsigned ecam_ram=0,ecam_unknown=0;
    for(unsigned i=0;i<ecam.count;++i) {
        const auto& a=ecam.entries[i];
        if(!kos::memory::PMM::FirmwareMapAvailable() || a.end>0x100000000ull) ++ecam_unknown;
        else if(kos::memory::PMM::FirmwareRamOverlap(a.first,a.end-a.first)) ++ecam_ram;
    }
    kos::sys::snprintf(line,sizeof line,
        "gpuinfo: PCI MCFG=%s allocations=%u RAM-overlap=%u unknown=%u; ECAM not mapped",
        kos::drivers::gpu::iommu_firmware::Name(ecam.state),ecam.count,ecam_ram,ecam_unknown);
    sink(ctx,line);
    const auto& defs=iommu_fw::DefinitionInformation();
    kos::sys::snprintf(line,sizeof line,
        "gpuinfo: ACPI definitions=%s FADT=%u DSDT-bytes=%u SSDT=%u; AML not executed",
        kos::drivers::gpu::native_acpi_def::DefinitionState(defs.state),unsigned(defs.fadt),
        unsigned(defs.dsdt_bytes),unsigned(defs.ssdt_count));
    sink(ctx,line);
    const auto& roots=iommu_fw::StaticRootInformation();
    kos::sys::snprintf(line,sizeof line,"gpuinfo: PCI static roots=%s roots=%u; not authority",
        kos::drivers::gpu::native_static_root::Name(roots.state),roots.count);
    sink(ctx,line);
    for(unsigned n=0;n<g_inventory_count;++n) {
        const auto& d=g_inventory[n];
        kos::sys::snprintf(line,sizeof line,"gpuinfo: pci %x:%x.%u id=%x:%x subsystem=%x:%x rev=%x",
            unsigned(d.bus),unsigned(d.slot),unsigned(d.function),unsigned(d.vendor),
            unsigned(d.device),unsigned(d.subsystem_vendor),unsigned(d.subsystem_device),unsigned(d.revision));
        sink(ctx,line);
        const auto& collision=g_conflicts[n];
        kos::sys::snprintf(line,sizeof line,
            "gpuinfo: PCI BAR conflicts peers=%u pairs=%u same-page=%u EA-hit=%u unknown=%u other-headers=%u type0=%s; not authority",
            collision.peer_functions,collision.compared,collision.same_page,collision.ea_hit,collision.unknown,
            g_endpoints.other_headers,collision.incomplete?"incomplete":"bounded");
        sink(ctx,line);
        kos::sys::snprintf(line,sizeof line,
            "gpuinfo: PCI type0 ROM assigned=%u enabled=%u unresolved=%u BAR-hit=%u; extents unknown; not authority",
            collision.rom_assigned,collision.rom_enabled,collision.rom_unknown,collision.rom_hits);
        sink(ctx,line);
        const auto& root_status=g_root_checks[n];
        kos::sys::snprintf(line,sizeof line,
            "gpuinfo: PCI root cross-check memory=%u root-unknown=%u extent-unknown=%u denied=%u consistent=%u; not authority",
            root_status.memory,root_status.root_unknown,root_status.extent_unknown,root_status.denied,root_status.consistent);
        sink(ctx,line);
        kos::sys::snprintf(line,sizeof line,
            "gpuinfo: PCI boot resource cross-check unknown=%u overlap=%u; not authority",
            root_status.boot_unknown,root_status.boot_overlap);
        sink(ctx,line);
        const auto& bridge_resources=g_bridge_resources[n];
        kos::sys::snprintf(line,sizeof line,
            "gpuinfo: PCI type1 resources BARs=%u ROMs=%u ROM-enabled=%u unresolved=%u BAR-hit=%u state=%s; extents unknown; not authority",
            bridge_resources.bar_assigned,bridge_resources.rom_assigned,bridge_resources.rom_enabled,
            bridge_resources.unresolved,bridge_resources.hits,bridge_resources.incomplete?"incomplete":"bounded");
        sink(ctx,line);
        const auto& bridge=g_bridge_evidence[n];
        kos::sys::snprintf(line,sizeof line,
            "gpuinfo: PCI route=%s hops=%u BAR0-page=%s; not authority",
            native::RouteDescription(bridge.route),unsigned(bridge.depth),bridge.bar0);
        sink(ctx,line);
        const auto& peers=g_peers[n];
        kos::sys::snprintf(line,sizeof line,
            "gpuinfo: PCI DMA peers=%s functions=%u same-slot=%u same-bus=%u common-bridge=%u other-path=%u shared-master=%u; ACS unverified; not isolation authority",
            native::PeerName(peers.state),peers.functions,peers.same_slot,peers.same_bus,
            peers.common_bridge,peers.other_path,peers.shared_master);
        sink(ctx,line);
        const auto& requester=g_requester[n];
        kos::sys::snprintf(line,sizeof line,"gpuinfo: IOMMU requester=%s RMRR=%u above4G=%u; not authority",
            iommu_fw::RequesterName(requester.state),unsigned(requester.reserved),unsigned(requester.above4g));
        sink(ctx,line);
        const auto& amd_requester=g_amd_requester[n];
        kos::sys::snprintf(line,sizeof line,"gpuinfo: AMD IVRS requester=%s IVMD=%u above4G=%u aliases-in=%u; not authority",
            iommu_amd::AmdRequesterName(amd_requester.state),unsigned(amd_requester.reserved),
            unsigned(amd_requester.above4g),unsigned(amd_requester.incoming_aliases));
        sink(ctx,line);
        const auto& reserved=g_reservations[n];
        kos::sys::snprintf(line,sizeof line,
            "gpuinfo: DMA reservations=%s records=%u ranges=%u; not authority",
            reservations::Name(reserved.state),reserved.records,reserved.ranges);
        sink(ctx,line);
        const auto& units=g_peer_units[n];
        kos::sys::snprintf(line,sizeof line,
            "gpuinfo: DMA peer units=%s target=%s peers=%u same=%u different=%u alias-affected=%u unknown=%u; not isolation authority",
            peer_units::Name(units.state),reservations::Name(units.target),units.peers,
            units.same,units.different,units.alias_affected,units.unknown);
        sink(ctx,line);
        if (d.vendor == 0x1002u || d.vendor == 0x10deu) {
            kos::sys::snprintf(line,sizeof line,
                "gpuinfo: native %s inventory-only; driver not started; native counters unavailable",
                d.vendor == 0x1002u ? "AMD" : "NVIDIA");
            sink(ctx,line);
        }
        kos::sys::snprintf(line,sizeof line,"gpuinfo: BARs: %s %s %s %s %s %s; extents unknown",
            native::BarDescription(d.bars[0]),native::BarDescription(d.bars[1]),
            native::BarDescription(d.bars[2]),native::BarDescription(d.bars[3]),
            native::BarDescription(d.bars[4]),native::BarDescription(d.bars[5]));
        sink(ctx,line);
        const auto& ea=g_ea[n];
        unsigned candidates=0,ea_conflicts=0,ea_unknown=0,ea_ecam=0;
        for(const auto& item:ea.bars) if(item.state==native::EaBarState::Candidate) {
            ++candidates;
            if(ecam.Overlap(item.base,item.size)==mcfg::OverlapState::Overlap) ++ea_ecam;
            if (!kos::memory::PMM::FirmwareMapAvailable()) ++ea_unknown;
            else if (kos::memory::PMM::FirmwareRamOverlap(item.base,item.size)) ++ea_conflicts;
        }
        kos::sys::snprintf(line,sizeof line,
            "gpuinfo: PCI EA=%s caps=%u entries=%u BAR0=%s candidates=%u RAM-overlap=%u unknown=%u; not authority",
            native::EaDescription(ea.state),unsigned(ea.capabilities),unsigned(ea.entries),
            native::EaBarDescription(ea.bars[0].state),candidates,ea_conflicts,ea_unknown);
        sink(ctx,line);
        unsigned checked=0,conflicts=0,unknown=0,ecam_pages=0;
        for (const auto& bar:d.bars) {
            if ((bar.kind!=native::BarKind::Mem32 && bar.kind!=native::BarKind::Mem64) || !bar.base) continue;
            if(ecam.Overlap(bar.base&~uint64_t(4095),4096)==mcfg::OverlapState::Overlap) ++ecam_pages;
            if (!kos::memory::PMM::FirmwareMapAvailable() || bar.base>=0x100000000ull) {
                ++unknown; continue;
            }
            ++checked;
            if (kos::memory::PMM::FirmwareRamOverlap(bar.base&~uint64_t(4095),4096)) ++conflicts;
        }
        kos::sys::snprintf(line,sizeof line,
            "gpuinfo: BAR base pages checked=%u RAM-overlap=%u unknown=%u (not full extents)",
            checked,conflicts,unknown);
        sink(ctx,line);
        kos::sys::snprintf(line,sizeof line,
            "gpuinfo: segment0 ECAM bus=%s BAR-page-overlap=%u EA-extent-overlap=%u; not authority",
            mcfg::BusName(ecam.Bus(0,d.bus)),ecam_pages,ea_ecam);
        sink(ctx,line);
    }
}

bool IsProbed() { return g_info.probed; }

bool HasDevice() { return g_info.present; }

bool IsAccelerationEnabled() { return g_backend_ready; }

void SetEnabled(bool enabled) { g_enabled = enabled; }
bool Enabled() { return g_enabled; }

bool InitializeBackend(uint32_t width, uint32_t height) {
    g_backend_ready = false;
    g_backend_name = "cpu-fallback";
    if (!g_enabled) {
        kos::console::Logger::LogKV("GPU backend", "disabled (gpu=off)");
        return false;
    }
    if (!g_info.present || !g_info.compatible) return false;

    if (IsVmwareSvga(g_info)) {
        if (kos::drivers::gpu::vmsvga::Initialize(g_info, width, height)) {
            g_backend_ready = true;
            g_backend_name = "vmsvga";
            kos::console::Logger::LogKV("GPU backend", "vmsvga");
            return true;
        }
        kos::console::Logger::Log("GPU: VMSVGA init failed, falling back to CPU compositor");
    }
    return false;
}

bool InstallHardwareCursor(const uint32_t* argb, uint32_t width, uint32_t height,
                           uint32_t hot_x, uint32_t hot_y) {
    g_hw_cursor = false;
    if (!g_backend_ready) return false;
    if (!kos::drivers::gpu::vmsvga::DefineCursor(argb, width, height, hot_x, hot_y)) return false;
    g_hw_cursor = true;
    kos::console::Logger::LogKV("GPU cursor", "hardware");
    return true;
}

bool HardwareCursorActive() { return g_hw_cursor || kos::drivers::gpu::virtio_display::Active(); }

void MoveHardwareCursor(int32_t x, int32_t y) {
    kos::drivers::gpu::virtio_display::MoveCursor(x, y);
    if (!g_hw_cursor) return;
    kos::drivers::gpu::vmsvga::MoveCursor(x, y, true);
}

const GpuDeviceInfo& GetDeviceInfo() { return g_info; }

const char* ActiveBackendName() {
    return g_backend_name;
}

} // namespace gpu
} // namespace gfx
} // namespace kos
