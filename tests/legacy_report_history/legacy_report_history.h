// My reports as the launcher before Awaiting player test kept them: report_history.{h,cpp} in this folder are byte-identical
// copies of launcher/report_history.{h,cpp} at commit 3a255ef, compiled into namespace aln_legacy so both launchers' code
// run in one test. Never edit those two files.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#define aln aln_legacy
#include "report_history.h"
#undef aln

namespace aln_legacy {

// SHA-256 of the two copies with LF line ends, as stored at 3a255ef.
inline constexpr char kLegacyHeaderSha256[] = "59b259d40d2599948fe6a8e1a4ae2c24ff239c74a555f9cdfecab9b0b5e61021";
inline constexpr char kLegacySourceSha256[] = "ce72b15614a136f1b3943816c0e6255a65ac80baa2db9b9eb9b3cc346b5cf19c";

} // namespace aln_legacy
