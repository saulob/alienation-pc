#include "legacy_report_history.h"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <optional>
#include <system_error>

#include "../../launcher/incident_report.h"
#include "localization/ui_text.h"
#include "net/json.h"

namespace aln_legacy {
namespace net = ::aln::net;
using ::aln::Tr;
} // namespace aln_legacy

#define aln aln_legacy
#include "report_history.cpp"
#undef aln

namespace aln_legacy {

size_t BytesOfCharacters(std::string_view text, size_t most) { return ::aln::BytesOfCharacters(text, most); }

} // namespace aln_legacy
