#pragma once
#include <drivers/gpu/native_iommu_firmware.hpp>
#include <drivers/gpu/native_pci_mcfg.hpp>
namespace kos::drivers::gpu::iommu_firmware {
void Capture(const void* boot, uint32_t magic);
const Result& Information();
const DmarSnapshot& IntelSnapshot();
const IvrsSnapshot& AmdSnapshot();
const native_mcfg::Evidence& McfgInformation();
bool McfgBlocksMmio(uint64_t base,uint64_t size);
}
