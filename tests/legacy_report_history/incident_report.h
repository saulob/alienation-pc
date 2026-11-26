// What the 3a255ef report_history.cpp beside this file takes from launcher/incident_report.h.
#pragma once

#include <cstddef>
#include <string_view>

namespace aln {

size_t BytesOfCharacters(std::string_view text, size_t most);

} // namespace aln
