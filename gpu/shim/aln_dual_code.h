// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>

namespace aln {

// Generated host code is written through a read-write view and run from a read-execute view of the same pages, so no
// page of it is ever writable and executable at once.
class DualCodeBuffer {
public:
    explicit DualCodeBuffer(std::size_t size);
    ~DualCodeBuffer();
    DualCodeBuffer(const DualCodeBuffer&) = delete;
    DualCodeBuffer& operator=(const DualCodeBuffer&) = delete;

    bool Valid() const {
        return writable_ != nullptr;
    }
    std::size_t Size() const {
        return size_;
    }
    std::uint8_t* Writable() const {
        return writable_;
    }
    const std::uint8_t* Executable() const {
        return executable_;
    }
    // nullptr outside the buffer.
    const std::uint8_t* ToExecutable(const std::uint8_t* writable) const;
    std::uint8_t* ToWritable(const void* executable) const;
    // Call after writing code that may run next.
    void Publish(const void* executable, std::size_t bytes) const;

private:
    std::uint8_t* writable_ = nullptr;
    const std::uint8_t* executable_ = nullptr;
    std::size_t size_ = 0;
};

} // namespace aln
