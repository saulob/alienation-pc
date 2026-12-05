#include "runtime_invasion.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

namespace {

constexpr size_t kMaxSession = 0x2f;
constexpr uint64_t kUndispatchedMs = 600000, kDispatchedMs = 60000, kChainMs = 60000, kFailedMs = 120000;

enum class Phase { kDecided, kJoining, kRoom, kSent };

struct Intent {
    std::string session;
    uint64_t deadline = 0, room = 0;
    bool dispatched = false, early = false, trap_ran = false;
};

// The invader join the trap decided, followed to the lobby's answer.
struct Encounter {
    std::string session;
    Phase phase = Phase::kDecided;
    uint64_t room = 0, deadline = 0;
};

// An invasion that did not start: retries for the same squad stay refused until `until` or an explicit cooperative join.
struct Failure {
    std::string session, reason;
    uint64_t room = 0, until = 0, at = 0;
};

std::mutex g_mutex;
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
};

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

void Fail(const std::string &session, uint64_t room, const std::string &reason) {
    g_fail = Failure{session, reason, room, Now() + kFailedMs, Now()};
    g_has_fail = true;
    DropEncounter();
    if (g_intent.session == session) g_intent = Intent{};
    g_notice = "Invasion not started: " + reason + "." + (NeedsVerifiedCharacter(reason) ? kVerifiedHelp : "");
}

bool Failed(const std::string &session) {
    return g_has_fail && (g_fail.session.empty() || g_fail.session == session);
}

void Expire() {
    const uint64_t now = Now();
    if (!g_intent.session.empty() && now >= g_intent.deadline) {
        std::printf("Invasion: Invade cancelled: the game did not start the join in time; the squad is not joined\n");
        Fail(g_intent.session, 0, "the game did not start joining in time; choose Invade again");
    }
    if (g_has_enc && now >= g_enc.deadline) {
        std::printf("Invasion: the invader join did not finish in time; it is cancelled\n");
        Fail(g_enc.session, g_enc.room, "joining took too long; choose Invade again");
    }
    if (g_has_fail && now >= g_fail.until) {
        g_fail = Failure{};
        g_has_fail = false;
    }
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
    if (g_has_fail && g_fail.session == text) {
        g_fail = Failure{};
        g_has_fail = false;
    }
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

extern "C" int runtime_invasion_join(const char *session, int flag) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Expire();
    const std::string text = Clip(session);
    if (!g_intent.session.empty() && !g_intent.trap_ran) {
        g_intent.trap_ran = true;
        std::printf("Invasion: the game's join trap ran for the pending Invade (session %s, invader flag %s)\n",
                    text.empty() ? "unreadable" : text == g_intent.session ? "matches" : "differs",
                    flag == INVASION_FLAG_ABSENT ? "absent" : flag == INVASION_FLAG_TRUE ? "set" : "clear");
    }
    if (!text.empty() && Failed(text)) {
        if (flag == INVASION_FLAG_FALSE) {
            std::printf("Invasion: the game starts a cooperative join of the squad whose Invade failed; the failure is cleared\n");
            g_fail = Failure{};
            g_has_fail = false;
            return 0;
        }
        if (flag == INVASION_FLAG_ABSENT) {
            std::printf("Invasion: the game retries the join of the squad whose Invade failed (%s); it stays refused\n",
                        g_fail.reason.c_str());
            g_fail.until = Now() + kFailedMs;
            return 1;
        }
        g_fail = Failure{};
        g_has_fail = false;
    }
    const bool native = flag == INVASION_FLAG_TRUE;
    const bool asked = !g_intent.session.empty() && text == g_intent.session;
    if (!g_intent.session.empty() && !asked && !text.empty())
        std::printf("Invasion: the game joined another squad; the launcher's Invade is kept\n");
    if (!asked && !native) {
        if (g_has_enc && g_enc.phase == Phase::kDecided && g_enc.session != text) {
            std::printf("Invasion: the game started another join; the pending invader join is dropped\n");
            DropEncounter();
        }
        return 0;
    }
    if (g_has_enc && g_enc.phase == Phase::kDecided && g_enc.session == text) return 1;
    if (asked)
        std::printf("Invasion: the game's join of the Invade squad reached the trap (%s)\n",
                    flag == INVASION_FLAG_ABSENT ? "invitation, no invader flag" : native ? "invader flag set" : "invader flag clear");
    const char *blocked = g_blocker ? g_blocker() : nullptr;
    if (blocked) {
        std::printf("Invasion: refused here: %s; the squad is not joined\n", blocked);
        Fail(text, 0, blocked);
        return 1;
    }
    if (asked) g_intent = Intent{};
    std::printf("Invasion: the game joins as the invader (%s)\n", asked ? "Invade" : "chosen in game");
    Decide(text, Phase::kDecided);
    return 1;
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
    if (g_has_enc) {
        const bool known = (g_enc.phase == Phase::kRoom || g_enc.phase == Phase::kSent) && g_enc.room == room;
        if (!known) {
            std::printf("Invasion: session identifier mismatch: the game joins a room that is not the Invade squad's; "
                        "the invader join is cancelled\n");
            Fail(g_enc.session, g_enc.room, "the game ended up in another squad; choose Invade again");
            return INVASION_ROLE_REFUSED;
        }
        g_enc.phase = Phase::kSent;
        return INVASION_ROLE_INVADER;
    }
    if (room && !g_intent.session.empty() && g_intent.room == room) {
        const std::string session = g_intent.session;
        std::printf("Invasion: the game joins the room of the Invade squad without an invader decision (join trap %s); "
                    "the launcher's Invade decides it\n",
                    g_intent.trap_ran ? "ran without a decision" : "did not run");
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
    std::printf("Invasion: the lobby refused the invader join: %s\n", reason.c_str());
    Fail(session, room, reason);
}

extern "C" int runtime_invasion_after_failure(const char *what) {
    std::lock_guard<std::mutex> lock(g_mutex);
    Expire();
    if (!g_has_fail) return 0;
    std::printf("Invasion: %s, %.1f s after the invader join failed\n", what, double(Now() - g_fail.at) / 1000.0);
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

extern "C" const char *runtime_invasion_refusal(const char *code) {
    if (!code) return nullptr;
    for (const Refusal &r : kRefusals)
        if (!std::strcmp(code, r.code)) return r.text;
    return nullptr;
}

extern "C" void runtime_invasion_reset(void) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_intent = Intent{};
    DropEncounter();
    g_fail = Failure{};
    g_has_fail = false;
    g_active_room = 0;
    g_request_room = 0;
    g_mission_room = 0;
    std::memset(g_native, 0, sizeof(g_native));
    std::memset(g_native_logged, 0, sizeof(g_native_logged));
    g_available = false;
    g_blocker = nullptr;
    g_clock = nullptr;
    g_notice.clear();
}
