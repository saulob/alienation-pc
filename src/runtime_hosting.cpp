#include "runtime_hosting.h"

#include <cstdio>
#include <mutex>

#include "net/hosting.h"

namespace {

std::mutex g_mutex;
aln::net::HostVisibility g_visibility = aln::net::HostVisibility::kGame;
aln::net::HostInvasion g_invasion = aln::net::HostInvasion::kGame;
bool g_touched[3] = {}, g_applied[3] = {};

const char *Name(int field) {
    return field == HOSTING_FIELD_VISIBILITY ? "Default Visibility" : "Allow Invasion";
}

aln::net::HostMode ModeOf(int mode) {
    return mode == HOSTING_MODE_NORMAL ? aln::net::HostMode::kNormal
           : mode == HOSTING_MODE_HARDCORE ? aln::net::HostMode::kHardcore
                                           : aln::net::HostMode::kUnknown;
}

} // namespace

extern "C" void runtime_hosting_configure(const char *visibility, const char *invasion) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_visibility = aln::net::ParseHostVisibility(visibility ? visibility : "");
    g_invasion = aln::net::ParseHostInvasion(invasion ? invasion : "");
    for (int i = 0; i < 3; ++i) g_touched[i] = g_applied[i] = false;
}

extern "C" int runtime_hosting_wanted(void) {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_visibility != aln::net::HostVisibility::kGame || g_invasion != aln::net::HostInvasion::kGame ? 1 : 0;
}

extern "C" int runtime_hosting_start(int mode, AlnHostingStart *start) {
    std::lock_guard<std::mutex> lock(g_mutex);
    *start = AlnHostingStart{};
    const aln::net::HostingStart wanted = aln::net::HostingStartOf(g_visibility, g_invasion, ModeOf(mode));
    start->visibility = wanted.visibility_set && !g_touched[HOSTING_FIELD_VISIBILITY];
    start->friends_only = wanted.friends_only;
    start->is_private = wanted.is_private;
    start->invasion = wanted.invasion_set && !g_touched[HOSTING_FIELD_INVASION];
    start->invasion_allowed = wanted.invasion_allowed;
    return start->visibility || start->invasion ? 1 : 0;
}

extern "C" void runtime_hosting_applied(int field) {
    if (field != HOSTING_FIELD_VISIBILITY && field != HOSTING_FIELD_INVASION) return;
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_applied[field]) return;
    g_applied[field] = true;
    std::printf("Hosting Preferences: %s starts the mission screen until you change it in the game\n", Name(field));
}

extern "C" void runtime_hosting_touched(int field) {
    if (field != HOSTING_FIELD_VISIBILITY && field != HOSTING_FIELD_INVASION) return;
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_touched[field]) return;
    g_touched[field] = true;
    const bool chosen = field == HOSTING_FIELD_VISIBILITY ? g_visibility != aln::net::HostVisibility::kGame
                                                          : g_invasion != aln::net::HostInvasion::kGame;
    if (chosen) std::printf("Hosting Preferences: %s changed in the game; the game's own value stays\n", Name(field));
}

extern "C" void runtime_hosting_reset(void) {
    runtime_hosting_configure(nullptr, nullptr);
}
