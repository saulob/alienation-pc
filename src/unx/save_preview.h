// Removes the assignments of the retired development preview from a save file's bytes (saves written while it existed): strings and table
// entries whose id is `t9dddddd-d`, and entries carrying the preview marker field, wherever they sit in a list. Everything else is
// copied byte for byte, the file keeps its size and its checksum is made again. Nothing is returned for a file it does not
// fully understand, so such a file is never touched.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace aln::unx {

struct PreviewStrip {
    std::vector<uint8_t> bytes;
    int removed = 0;
};

std::optional<PreviewStrip> strip_preview_assignments(const uint8_t* data, size_t size);

} // namespace aln::unx
