#include "runtime_invasion.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace {

constexpr size_t kMaxSession = 0x2f;
constexpr uint64_t kUndispatchedMs = 600000, kDispatchedMs = 60000, kChainMs = 60000, kFailedMs = 120000;

enum class Phase { kDecided, kJoining, kRoom, kSent };

struct Intent {
    std::string session;
    uint64_t deadline = 0, room = 0;
    bool dispatched = false, early = false;
};

// A decided invader join, followed to the lobby's answer. `direct`: the game's Invade Mission named its room by
// its room-list entry, not by a session, so the Network_Manager's next room join is this one.
struct Encounter {
    std::string session;
    Phase phase = Phase::kDecided;
    uint64_t room = 0, deadline = 0;
    bool direct = false;
};

// An invasion that did not start: retries for the same squad stay refused until `until` or a player's own new join of it.
// `direct`: an Invade Mission's failure, bound to its room (or to the next room join when it failed before one), not
// to a session.
// `gone`: the squad stopped being invadable (another invader, invasion off, full): the game's own failed-join screen
// says so, and no notice repeats it.
struct Failure {
    std::string session, reason;
    uint64_t room = 0, until = 0, at = 0;
    bool direct = false, screen_ended = false, gone = false;
};

// The squad of the player's latest cooperative join request: an earlier invasion's refusal never applies to its room.
struct Cooperative {
    std::string session;
    uint64_t room = 0, deadline = 0;
};

std::mutex g_mutex;
Cooperative g_coop;
Intent g_intent;
Encounter g_enc;
Failure g_fail;
bool g_has_enc = false, g_has_fail = false;
uint64_t g_active_room = 0, g_request_room = 0, g_mission_room = 0;
constexpr unsigned kNativeLogLines = 8;
unsigned g_native[INVASION_NATIVE_COUNT] = {}, g_native_logged[INVASION_NATIVE_COUNT] = {};
bool g_available = false;
std::string g_notice;
const char *(*g_blocker)(void) = nullptr;
uint64_t (*g_clock)(void) = nullptr;

// What the Battles map showed of online missions, for the log.
struct MapState {
    bool viewing = false;
    int64_t world_level = -1;
    unsigned searches = 0, finished = 0, rooms = 0;
    std::vector<std::string> listed;
    unsigned listed_more = 0;
    std::vector<std::string> missions;
    unsigned missions_more = 0;
    unsigned refused[INVASION_MISSION_REFUSAL_COUNT] = {};
};
MapState g_map;
constexpr size_t kListedLogged = 32;

constexpr const char *kUnxStageNames[INVASION_UNX_COUNT] = {
    "event read",    "response read",  "event dispatched", "is_table(Data)", "user_idx",      "helper entered",
    "platform",      "test_mode prop", "test_mode record", "base_id",         "base_type",     "dropped: not a table",
    "dropped: test_mode", "dropped: platform", "dropped: base", "sent to Data", "Data add",     "Data duplicate", "dropped: unknown base mission",
    "map new_mission", "map no type"};
constexpr unsigned kUnxStageLogLines = 24;
unsigned g_unx_count[INVASION_UNX_COUNT] = {}, g_unx_logged[INVASION_UNX_COUNT] = {};
std::string g_unx_last[INVASION_UNX_COUNT];
uint64_t g_unx_t0 = 0;

struct Refusal {
    const char *code, *text;
};

// The Worker's codes (server/lobby/src/invasion.js INVASION_REFUSALS).
constexpr Refusal kRefusals[] = {
    {"invasion_unknown", "this squad does not say whether it allows invasion"},
    {"invasion_disabled", "the host does not allow invasion"},
    {"invader_present", "the squad already has an invader"},
    {"mode_mismatch", "the squad plays another game mode (Normal and Hardcore never mix)"},
    {"not_public", "the squad is not public"},
    {"not_eligible", "only a verified character without cheats may invade"},
    {"not_normal", "only a Normal mode character may invade"},
    {"squad_size", "this game version lets an invader enter only a squad of one or two players"},
    {"host_unknown", "the online service does not know the host's level"},
    {"level_gap", "the invader may be at most one level above the host"},
};

// The squad stopped being invadable since it was listed: the game's own failed-join screen says enough. Every other
// code (the invader's eligibility, this build's rule, a service error) needs the notice.
bool SquadGone(const char *code) {
    for (const char *c : {"invasion_unknown", "invasion_disabled", "invader_present", "mode_mismatch", "not_public", "full",
                          "closed", "not_found"})
        if (code && !std::strcmp(code, c)) return true;
    return false;
}

constexpr const char *kVerifiedHelp = " Use a verified character: one created on this PC with Online play on and no cheats.";

uint64_t Now() {
    if (g_clock) return g_clock();
    return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

std::string Clip(const char *text) {
    return text ? std::string(text, strnlen(text, kMaxSession)) : std::string();
}

bool NeedsVerifiedCharacter(const std::string &reason) {
    return reason.find("character") != std::string::npos || reason.find("verified") != std::string::npos ||
           reason.find("cheat") != std::string::npos;
}

void Decide(const std::string &session, Phase phase) {
    g_enc = Encounter{session, phase, 0, Now() + kChainMs};
    g_has_enc = true;
}

void DropEncounter() {
    g_enc = Encounter{};
    g_has_enc = false;
}

void ClearFailure() {
    g_fail = Failure{};
    g_has_fail = false;
}

void Fail(const std::string &session, uint64_t room, const std::string &reason, bool direct = false, bool gone = false) {
    g_fail = Failure{session, reason, room, Now() + kFailedMs, Now(), direct, false, gone};
    g_has_fail = true;
    DropEncounter();
    if (g_intent.session == session) g_intent = Intent{};
    if (gone) return;
    g_notice = "Invasion not started: " + reason + "." + (NeedsVerifiedCharacter(reason) ? kVerifiedHelp : "");
}

bool Failed(const std::string &session) {
    return g_has_fail && !g_fail.direct && g_fail.session == session;
}

void Expire() {
    const uint64_t now = Now();
    if (!g_intent.session.empty() && now >= g_intent.deadline) {
        std::printf("Invasion: Invade cancelled: the game did not start the join in time; the squad is not joined\n");
        Fail(g_intent.session, 0, "the game did not start joining in time; choose Invade again");
    }
    if (g_has_enc && now >= g_enc.deadline) {
        std::printf("Invasion: the invader join did not finish in time; it is cancelled\n");
        Fail(g_enc.session, g_enc.room, "joining took too long; choose Invade again", g_enc.direct);
    }
    if (g_has_fail && now >= g_fail.until) ClearFailure();
    if (!g_coop.session.empty() && now >= g_coop.deadline) g_coop = Cooperative{};
}

} // namespace

extern "C" void runtime_invasion_set_available(int available) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_available = available != 0;
}

extern "C" int runtime_invasion_available(void) {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_available ? 1 : 0;
}

extern "C" void runtime_invasion_set_intent(const char *session) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_intent = Intent{};
    const std::string text = Clip(session);
    if (text.empty()) return;
    g_coop = Cooperative{};
    if (g_has_fail && g_fail.session == text) ClearFailure();
    g_intent = Intent{text, Now() + kUndispatchedMs, 0, false, false};
    std::printf("Invasion: Invade chosen in the launcher; waiting for the game's join\n");
}

extern "C" int runtime_invasion_pending(void) {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_intent.session.empty() ? 0 : 1;
}

extern "C" void runtime_invasion_dispatched(void) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_intent.session.empty() || g_intent.dispatched) return;
    g_intent.dispatched = true;
    g_intent.deadline = Now() + kDispatchedMs;
}

extern "C" void runtime_invasion_cancel(const char *why) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_intent.session.empty()) return;
    std::printf("Invasion: Invade cancelled: %s; the squad is not joined\n", why ? why : "cancelled");
    g_intent = Intent{};
}

extern "C" void runtime_invasion_set_blocker(const char *(*blocker)(void)) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_blocker = blocker;
}

extern "C" void runtime_invasion_set_clock(uint64_t (*now_ms)(void)) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_clock = now_ms;
}

extern "C" void runtime_invasion_choose(int invade) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Expire();
    g_coop = Cooperative{};
    if (!invade) {
        // Enter Mission: the room list may not name a session, so it ends a failed or waiting invasion of any squad.
        if (g_has_fail) {
            std::printf("Invasion: the game starts a cooperative join; the earlier invasion failure is cleared\n");
            ClearFailure();
        }
        if (g_has_enc) {
            std::printf("Invasion: the game starts a cooperative join; the pending invader join is dropped\n");
            DropEncounter();
        }
        return;
    }
    const char *blocked = g_blocker ? g_blocker() : nullptr;
    if (blocked) {
        std::printf("Invasion: refused here: %s; the squad is not joined\n", blocked);
        Fail(std::string(), 0, blocked, true);
        return;
    }
    std::printf("Invasion: the game joins as the invader (Invade Mission, the room it names is joined next)\n");
    Decide(std::string(), Phase::kDecided);
    g_enc.direct = true;
}

extern "C" void runtime_invasion_cooperative_request(const char *session) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Expire();
    const std::string text = Clip(session);
    if (text.empty()) return;
    g_coop = Cooperative{text, 0, Now() + kChainMs};
    // Choosing another squad abandons an unfinished Invade; its late retries still must not join cooperatively.
    constexpr const char *kElsewhere = "the player joined another squad";
    if (g_has_enc && g_enc.session == text) {
        std::printf("Invasion: the player's cooperative join replaces the unfinished invader join of the squad\n");
        DropEncounter();
    } else if (g_has_enc) {
        std::printf("Invasion: the player joins another squad; the unfinished invader join is dropped\n");
        Fail(g_enc.session, g_enc.room, kElsewhere, g_enc.direct, true);
    }
    if (g_intent.session == text) {
        std::printf("Invasion: the player's cooperative join replaces the launcher's Invade of the squad\n");
        g_intent = Intent{};
    } else if (!g_intent.session.empty()) {
        std::printf("Invasion: the player joins another squad; the launcher's Invade is dropped\n");
        Fail(g_intent.session, g_intent.room, kElsewhere, false, true);
    }
    if (g_has_fail && g_fail.session == text) {
        std::printf("Invasion: the player's cooperative join of the squad ends its failed invasion, %.1f s after: %s\n",
                    double(Now() - g_fail.at) / 1000.0, g_fail.reason.c_str());
        ClearFailure();
    }
}

extern "C" int runtime_invasion_session_join(const char *session) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Expire();
    const std::string text = Clip(session);
    if (g_has_enc && (g_enc.session.empty() || g_enc.session == text)) {
        if (g_enc.phase == Phase::kDecided) g_enc.phase = Phase::kJoining;
        if (g_enc.session.empty()) g_enc.session = text;
        return 1;
    }
    if (Failed(text)) {
        std::printf("Invasion: the join of the squad is refused, %.1f s after the invader join failed: %s\n",
                    double(Now() - g_fail.at) / 1000.0, g_fail.reason.c_str());
        return 0;
    }
    if (!g_intent.session.empty() && g_intent.session == text && !g_intent.early) {
        g_intent.early = true;
        std::printf("Invasion: the game joined the Invade squad's session before its invader join; waiting for the invader join\n");
    }
    return 1;
}

extern "C" void runtime_invasion_session_room(const char *session, uint64_t room) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Expire();
    const std::string text = Clip(session);
    if (!text.empty() && g_coop.session == text) {
        g_coop.room = room;
        g_coop.deadline = Now() + kChainMs;
    }
    if (g_has_enc && g_enc.session == text && (g_enc.phase == Phase::kJoining || g_enc.phase == Phase::kDecided)) {
        g_enc.phase = Phase::kRoom;
        g_enc.room = room;
    } else if (!g_intent.session.empty() && g_intent.session == text) {
        g_intent.room = room;
    } else if (Failed(text)) {
        g_fail.room = room;
    }
}

extern "C" int runtime_invasion_take_role(uint64_t room) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Expire();
    if (room && room == g_coop.room) {
        if (g_has_fail && g_fail.room == room) ClearFailure();
        return INVASION_ROLE_COOPERATIVE;
    }
    if (g_has_enc) {
        if (g_enc.direct && g_enc.phase == Phase::kDecided && room) {
            std::printf("Invasion: the game's Invade Mission joins room %llu\n", static_cast<unsigned long long>(room));
            g_enc.phase = Phase::kRoom;
            g_enc.room = room;
        }
        const bool known = (g_enc.phase == Phase::kRoom || g_enc.phase == Phase::kSent) && g_enc.room == room;
        if (!known) {
            std::printf("Invasion: session identifier mismatch: the game joins a room that is not the Invade squad's; "
                        "the invader join is cancelled\n");
            Fail(g_enc.session, g_enc.room, "the game ended up in another squad; choose Invade again", g_enc.direct);
            return INVASION_ROLE_REFUSED;
        }
        g_enc.phase = Phase::kSent;
        return INVASION_ROLE_INVADER;
    }
    if (room && !g_intent.session.empty() && g_intent.room == room) {
        const std::string session = g_intent.session;
        std::printf("Invasion: the game joins the room of the Invade squad; the launcher's Invade decides it\n");
        const char *blocked = g_blocker ? g_blocker() : nullptr;
        if (blocked) {
            std::printf("Invasion: refused here: %s; the squad is not joined\n", blocked);
            Fail(session, room, blocked);
            return INVASION_ROLE_REFUSED;
        }
        g_intent = Intent{};
        std::printf("Invasion: the game joins as the invader (Invade)\n");
        Decide(session, Phase::kSent);
        g_enc.room = room;
        return INVASION_ROLE_INVADER;
    }
    if (room && g_has_fail && g_fail.direct && !g_fail.room) {
        std::printf("Invasion: room %llu, which the failed Invade Mission named, is not joined cooperatively\n",
                    static_cast<unsigned long long>(room));
        g_fail.room = room;
        return INVASION_ROLE_REFUSED;
    }
    if (room && g_has_fail && g_fail.room == room) {
        std::printf("Invasion: the room of the squad whose Invade failed is not joined cooperatively\n");
        return INVASION_ROLE_REFUSED;
    }
    return INVASION_ROLE_COOPERATIVE;
}

extern "C" void runtime_invasion_room_result(uint64_t room, int admitted, const char *code) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_has_enc || g_enc.phase != Phase::kSent || g_enc.room != room) return;
    const std::string session = g_enc.session;
    const bool direct = g_enc.direct;
    if (admitted) {
        DropEncounter();
        g_has_fail = false;
        g_active_room = room;
        std::printf("Invasion: admitted to the squad as the invader\n");
        return;
    }
    std::string reason = code && *code ? std::string("the online service refused it (") + code + ")" : "the online service did not answer";
    for (const Refusal &r : kRefusals)
        if (code && !std::strcmp(code, r.code)) reason = r.text;
    if (code && !std::strcmp(code, "full")) reason = "the squad is full";
    const bool gone = SquadGone(code);
    std::printf("Invasion: the lobby refused the invader join: %s%s\n", reason.c_str(),
                gone ? " (the game's own failed-join screen tells the player)" : "");
    Fail(session, room, reason, direct, gone);
}

extern "C" int runtime_invasion_join_wanted(uint64_t room) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Expire();
    return g_has_enc && g_enc.phase == Phase::kSent && g_enc.room == room ? 1 : 0;
}

extern "C" void runtime_invasion_join_abandoned(uint64_t room) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_has_enc || g_enc.phase != Phase::kSent || (room && g_enc.room != room)) return;
    std::printf("Invasion: the game gave up the unanswered invader join; its retries stay refused\n");
    Fail(g_enc.session, g_enc.room, "the game gave up joining", g_enc.direct, true);
}

extern "C" int runtime_invasion_after_failure(const char *what) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Expire();
    if (!g_has_fail) return 0;
    std::printf("Invasion: %s, %.1f s after the invader join failed\n", what, double(Now() - g_fail.at) / 1000.0);
    return 1;
}

extern "C" int runtime_invasion_invite_failed(const char *session) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Expire();
    const std::string text = Clip(session);
    if (text.empty() || !g_has_fail || g_fail.session != text) return 0;
    if (!g_fail.screen_ended) {
        g_fail.screen_ended = true;
        std::printf("Invasion: the invitation screen ends its wait %.1f s after the invader join failed (the game's own join "
                    "timeout)\n", double(Now() - g_fail.at) / 1000.0);
    }
    return 1;
}

extern "C" int runtime_invasion_request(int native) {
    std::lock_guard<std::mutex> lock(g_mutex);
    const bool sent = g_has_enc && g_enc.phase == Phase::kSent;
    const uint64_t room = g_active_room ? g_active_room : sent ? g_enc.room : 0;
    if (!room) return 0;
    if (g_request_room != room) {
        g_request_room = room;
        std::printf("Invasion: the join request to the host %s\n",
                    native ? "carries the invader flag (set by the game)" : "now carries the invader flag (the invitation's request has none)");
    }
    return 1;
}

static const char *FlagText(int flag) {
    return flag == INVASION_FLAG_TRUE ? "true" : flag == INVASION_FLAG_FALSE ? "false" : "absent";
}

extern "C" int runtime_invasion_mission(int invited, int invade, const char *mode) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_active_room) return 0;
    const bool take = invited && invade == INVASION_FLAG_ABSENT;
    if (g_mission_room != g_active_room) {
        g_mission_room = g_active_room;
        if (take)
            std::printf("Invasion: room %llu: the invitation's mission becomes the game's Invade (selected_mission.invade = true, "
                        "game mode %s)\n", static_cast<unsigned long long>(g_active_room), mode && *mode ? mode : "unknown");
        else
            std::printf("Invasion: room %llu: the game's mission is left as it is (is_invited %s, invade %s)\n",
                        static_cast<unsigned long long>(g_active_room), invited ? "true" : "not true", FlagText(invade));
    }
    return take ? 1 : 0;
}

extern "C" void runtime_invasion_native(int event, int flag) {
    if (event < 0 || event >= INVASION_NATIVE_COUNT) return;
    std::lock_guard<std::mutex> lock(g_mutex);
    ++g_native[event];
    const bool valued = event == INVASION_NATIVE_REQUEST || event == INVASION_NATIVE_GAME_INIT ||
                        event == INVASION_NATIVE_HOST_ADMISSION || event == INVASION_NATIVE_PERMISSION;
    if (valued && flag != INVASION_FLAG_TRUE && !g_active_room) return;
    if (g_native_logged[event] >= kNativeLogLines) return;
    ++g_native_logged[event];
    char room[48] = "no invader room here";
    if (g_active_room) std::snprintf(room, sizeof(room), "invader of room %llu", static_cast<unsigned long long>(g_active_room));
    const char *v = FlagText(flag);
    switch (event) {
    case INVASION_NATIVE_REQUEST: std::printf("Invasion: native: join request built, is_invader %s (%s)\n", v, room); break;
    case INVASION_NATIVE_GAME_INIT:
        std::printf("Invasion: native: mission start, selected_mission.invade %s: the local character spawns as %s (%s)\n", v,
                    flag == INVASION_FLAG_TRUE ? "the invader" : "a co-op player", room);
        break;
    case INVASION_NATIVE_HOST_ADMISSION: std::printf("Invasion: native: host: join request with is_invader %s\n", v); break;
    case INVASION_NATIVE_HOST_PRESENT: std::printf("Invasion: native: host: refused an invader, the squad already has one\n"); break;
    case INVASION_NATIVE_HOST_DISABLED: std::printf("Invasion: native: host: refused an invader, invasion is not allowed\n"); break;
    case INVASION_NATIVE_PERMISSION:
        std::printf("Invasion: native: the host %s the join (%s)\n", flag == INVASION_FLAG_TRUE ? "accepted" : "refused", room);
        break;
    case INVASION_NATIVE_KILLED_INVADER: std::printf("Invasion: native: a killed invader is counted (inc_killed_invaders, %s)\n", room); break;
    case INVASION_NATIVE_KILLED_DEFENDER:
        std::printf("Invasion: native: a defender killed by the invader is counted (inc_killed_defenders, %s)\n", room);
        break;
    case INVASION_NATIVE_INVADER_DIED: std::printf("Invasion: native: the invader died (%s)\n", room); break;
    case INVASION_NATIVE_DEFENDER_DIED: std::printf("Invasion: native: host: a defender died to the invader\n"); break;
    }
    if (g_native_logged[event] == kNativeLogLines) std::printf("Invasion: native: further lines of this step are counted only\n");
}

extern "C" unsigned runtime_invasion_native_count(int event) {
    std::lock_guard<std::mutex> lock(g_mutex);
    return event >= 0 && event < INVASION_NATIVE_COUNT ? g_native[event] : 0u;
}

extern "C" void runtime_invasion_room_left(uint64_t room) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_coop.room == room) g_coop = Cooperative{};
    if (g_request_room == room) g_request_room = 0;
    if (g_mission_room == room) g_mission_room = 0;
    if (g_active_room && g_active_room == room) {
        g_active_room = 0;
        std::printf("Invasion: the invader slot is released\n");
    }
}

extern "C" int runtime_invasion_take_notice(char *text, size_t size) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_notice.empty() || !text || !size) return 0;
    std::snprintf(text, size, "%s", g_notice.c_str());
    g_notice.clear();
    return 1;
}

static std::string WorldText(int64_t level) {
    return level < 0 ? std::string("unknown") : std::to_string(level);
}

// Every stage of the event path that ran since startup, in path order: the first one missing is where a mission stopped.
static void PrintUnxSummary() {
    std::string text;
    for (int i = 0; i < INVASION_UNX_COUNT; ++i)
        if (g_unx_count[i]) text += std::string(text.empty() ? "" : "; ") + kUnxStageNames[i] + " " + std::to_string(g_unx_count[i]);
    std::printf("Invasion: UNX online mission path so far: %s\n", text.empty() ? "no stage ran" : text.c_str());
}

extern "C" void runtime_invasion_map_viewing(int viewing, int64_t world_level) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (viewing) g_map.world_level = world_level;
    if (g_map.viewing == (viewing != 0)) return;
    g_map.viewing = viewing != 0;
    if (!viewing) {
        std::printf("Invasion: the Battles map no longer shows online missions (%zu listed by the game; %u room searches, "
                    "%u answered, last %u room(s); %zu squad(s) from them; refused %u too many, %u Matching2 while UNX "
                    "is connected, %u broken)\n",
                    g_map.missions.size() + g_map.missions_more, g_map.searches, g_map.finished, g_map.rooms,
                    g_map.listed.size() + g_map.listed_more, g_map.refused[INVASION_MISSION_TOO_MANY],
                    g_map.refused[INVASION_MISSION_PSN_REFUSED], g_map.refused[INVASION_MISSION_BROKEN]);
        PrintUnxSummary();
        return;
    }
    const int64_t level = g_map.world_level;
    g_map = MapState{};
    g_map.viewing = true;
    g_map.world_level = level;
    std::printf("Invasion: the Battles map shows online missions (world level %s)\n", WorldText(g_map.world_level).c_str());
}

extern "C" void runtime_invasion_map_mission(const char *id, const char *host, const char *level, int psn) {
    std::lock_guard<std::mutex> lock(g_mutex);
    const std::string key = std::string(id ? id : "?") + '\n' + (host ? host : "?");
    if (std::find(g_map.missions.begin(), g_map.missions.end(), key) != g_map.missions.end()) return;
    if (g_map.missions.size() >= kListedLogged) {
        if (++g_map.missions_more == 1) std::printf("Invasion: the game lists more online missions; further ones are not logged\n");
        return;
    }
    g_map.missions.push_back(key);
    std::printf("Invasion: the game lists online mission %s on the Battles map: host %s, level %s, %s\n", id ? id : "unreadable",
                host ? host : "unreadable", level ? level : "unreadable",
                psn == INVASION_FLAG_TRUE ? "a Matching2 room" : "from UNX");
}

extern "C" void runtime_invasion_map_mission_refused(int why) {
    static const char *const kWhy[] = {"more than 50 of its base mission listed", "a Matching2 room while UNX is connected",
                                       "a broken record from the server"};
    if (why < 0 || why >= INVASION_MISSION_REFUSAL_COUNT) return;
    std::lock_guard<std::mutex> lock(g_mutex);
    if (++g_map.refused[why] == 1) std::printf("Invasion: the game refused an online mission: %s\n", kWhy[why]);
}

extern "C" void runtime_invasion_unx_stage(int stage, const char *mission, const char *detail) {
    if (stage < 0 || stage >= INVASION_UNX_COUNT) return;
    std::lock_guard<std::mutex> lock(g_mutex);
    ++g_unx_count[stage];
    const std::string key = std::string(mission ? mission : "?") + '\n' + (detail ? detail : "");
    if (key == g_unx_last[stage] || g_unx_logged[stage] >= kUnxStageLogLines) return;
    g_unx_last[stage] = key;
    ++g_unx_logged[stage];
    const uint64_t now = Now();
    if (!g_unx_t0) g_unx_t0 = now;
    std::printf("Invasion: UNX online mission %s: %s, %s (t+%llu ms, #%u)\n", mission ? mission : "unidentified",
                kUnxStageNames[stage], detail && detail[0] ? detail : "-", (unsigned long long)(now - g_unx_t0), g_unx_count[stage]);
}

extern "C" unsigned runtime_invasion_unx_stage_count(int stage) {
    if (stage < 0 || stage >= INVASION_UNX_COUNT) return 0;
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_unx_count[stage];
}

extern "C" void runtime_invasion_map_world(int64_t world_level) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_map.world_level = world_level;
}

extern "C" void runtime_invasion_map_searched(void) {
    std::lock_guard<std::mutex> lock(g_mutex);
    ++g_map.searches;
}

extern "C" void runtime_invasion_map_search_done(unsigned rooms) {
    std::lock_guard<std::mutex> lock(g_mutex);
    ++g_map.finished;
    g_map.rooms = rooms;
}

extern "C" void runtime_invasion_map_listed(const char *owner, const char *level, int invasion) {
    std::lock_guard<std::mutex> lock(g_mutex);
    const char *allowed = invasion == INVASION_FLAG_TRUE ? "allowed" : invasion == INVASION_FLAG_FALSE ? "not allowed" : "not said";
    const std::string key = std::string(owner ? owner : "?") + '\n' + (level ? level : "?") + '\n' + allowed;
    if (std::find(g_map.listed.begin(), g_map.listed.end(), key) != g_map.listed.end()) return;
    if (g_map.listed.size() >= kListedLogged) {
        if (++g_map.listed_more == 1) std::printf("Invasion: the Battles map lists more public squads; further ones are not logged\n");
        return;
    }
    g_map.listed.push_back(key);
    std::printf("Invasion: the Battles map lists a public squad: host %s, mission %s, invasion %s\n", owner ? owner : "unreadable",
                level ? level : "unreadable", allowed);
}

extern "C" const char *runtime_invasion_refusal(const char *code) {
    if (!code) return nullptr;
    for (const Refusal &r : kRefusals)
        if (!std::strcmp(code, r.code)) return r.text;
    return nullptr;
}

extern "C" void runtime_invasion_reset(void) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_coop = Cooperative{};
    g_intent = Intent{};
    DropEncounter();
    ClearFailure();
    g_active_room = 0;
    g_request_room = 0;
    g_mission_room = 0;
    std::memset(g_native, 0, sizeof(g_native));
    std::memset(g_native_logged, 0, sizeof(g_native_logged));
    g_available = false;
    g_blocker = nullptr;
    g_clock = nullptr;
    g_notice.clear();
    g_map = MapState{};
    std::memset(g_unx_count, 0, sizeof(g_unx_count));
    std::memset(g_unx_logged, 0, sizeof(g_unx_logged));
    for (std::string &last : g_unx_last) last.clear();
    g_unx_t0 = 0;
}
