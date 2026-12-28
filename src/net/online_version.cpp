#include "net/online_version.h"

#include <fstream>

#ifndef ALN_PORT_VERSION
#error "ALN_PORT_VERSION comes from the CMake project VERSION"
#endif

namespace aln::net {
#ifndef _WIN32
namespace {

std::string FirstLine(const char* path) {
    std::ifstream in(path);
    std::string line;
    std::getline(in, line);
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
    return line;
}

} // namespace
#endif

int online_protocol(std::string_view game_build, Simulation simulation) {
    const bool completed = game_build == "CUSA00062-1.00" || game_build == "CUSA04430-1.00";
    if (!completed || (!simulation.corrections && !simulation.levels)) return kOnlineProtocolVersion;
    if (!simulation.levels) return kCorrectionsOnlyProtocolVersion;
    return simulation.corrections ? kCompletedBuildProtocolVersion : kLevelsOnlyProtocolVersion;
}

bool online_compatible(int remote_protocol, std::string_view game_build) { return remote_protocol == online_protocol(game_build); }

const std::string& port_version() {
    static const std::string version = ALN_PORT_VERSION;
    return version;
}

std::string platform_name(bool windows, const std::string& dmi_vendor, const std::string& dmi_product) {
    if (windows) return "Windows";
    if (dmi_vendor == "Valve" && (dmi_product == "Jupiter" || dmi_product == "Galileo")) return "Steam Deck";
    return "Linux";
}

const std::string& host_platform() {
#ifdef _WIN32
    static const std::string platform = platform_name(true, "", "");
#else
    static const std::string platform =
        platform_name(false, FirstLine("/sys/class/dmi/id/sys_vendor"), FirstLine("/sys/class/dmi/id/product_name"));
#endif
    return platform;
}

std::string system_type_text(const std::string& platform, const std::string& version) {
    return version.empty() ? platform : platform + " \xC2\xB7 v" + version;
}

} // namespace aln::net
