// aln: device address ranges of the Vulkan buffers, recorded when they are created and destroyed,
// to place a VK_EXT_device_fault address. Images and driver-internal memory have no recorded address.
#pragma once
#include <cstddef>
#include "common/types.h"

namespace Common::GpuAddressMap {

constexpr u32 Capacity = 512;

// `guest_address` is the guest address the buffer's first byte stands for, or 0.
void Register(u64 device_address, u64 size, u64 guest_address, const char* label) noexcept;
void Retire(u64 device_address) noexcept;

// VK_EXT_device_fault read, write and execute addresses; instruction pointers are shader code.
bool IsDataAddressType(u32 fault_address_type) noexcept;

// Where [address, address + precision) lies among the recorded buffers, as one line.
void Describe(u64 address, u64 precision, char* out, size_t size) noexcept;

struct Counts {
    u32 alive;
    u32 retired;
    u64 overwritten_alive;
};
Counts Snapshot() noexcept;

} // namespace Common::GpuAddressMap
