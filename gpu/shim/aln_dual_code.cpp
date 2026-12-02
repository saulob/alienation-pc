// SPDX-License-Identifier: GPL-2.0-or-later
#ifdef _WIN32
#include "aln_dual_code.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace aln {

namespace {

void* MapView(HANDLE section, std::size_t size, ULONG protection) {
    return MapViewOfFile3(section, GetCurrentProcess(), nullptr, 0, size, 0, protection, nullptr, 0);
}

} // namespace

// The same section and view calls as the guest memory (src/runtime_memory.c).
DualCodeBuffer::DualCodeBuffer(std::size_t size) {
    const HANDLE section = CreateFileMapping2(INVALID_HANDLE_VALUE, nullptr, FILE_MAP_ALL_ACCESS,
                                              PAGE_EXECUTE_READWRITE, SEC_COMMIT, size, nullptr, nullptr, 0);
    if (!section) {
        return;
    }
    void* writable = MapView(section, size, PAGE_READWRITE);
    void* executable = MapView(section, size, PAGE_EXECUTE_READ);
    CloseHandle(section);
    if (!writable || !executable) {
        if (writable) UnmapViewOfFile2(GetCurrentProcess(), writable, 0);
        if (executable) UnmapViewOfFile2(GetCurrentProcess(), executable, 0);
        return;
    }
    writable_ = static_cast<std::uint8_t*>(writable);
    executable_ = static_cast<const std::uint8_t*>(executable);
    size_ = size;
}

DualCodeBuffer::~DualCodeBuffer() {
    if (writable_) UnmapViewOfFile2(GetCurrentProcess(), writable_, 0);
    if (executable_) UnmapViewOfFile2(GetCurrentProcess(), const_cast<std::uint8_t*>(executable_), 0);
}

const std::uint8_t* DualCodeBuffer::ToExecutable(const std::uint8_t* writable) const {
    if (!writable_ || writable < writable_ || writable > writable_ + size_) {
        return nullptr;
    }
    return executable_ + (writable - writable_);
}

std::uint8_t* DualCodeBuffer::ToWritable(const void* executable) const {
    const auto* code = static_cast<const std::uint8_t*>(executable);
    if (!executable_ || code < executable_ || code >= executable_ + size_) {
        return nullptr;
    }
    return writable_ + (code - executable_);
}

void DualCodeBuffer::Publish(const void* executable, std::size_t bytes) const {
    FlushInstructionCache(GetCurrentProcess(), executable, bytes);
}

} // namespace aln
#endif
