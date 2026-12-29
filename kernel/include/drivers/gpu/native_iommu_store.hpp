#pragma once
#include <drivers/gpu/native_iommu_firmware.hpp>
namespace kos::drivers::gpu::iommu_firmware {
void Capture(const void* boot, uint32_t magic);
const Result& Information();
const DmarSnapshot& IntelSnapshot();
const IvrsSnapshot& AmdSnapshot();
}
