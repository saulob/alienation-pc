// The game's NpScore library served by the lobby Worker (src/score/np_score.h): the hooks runtime_services.c calls for the
// Ark Ship and Invasion boards. Online play must be on and the lobby must offer the UNX service; otherwise every call is
// answered "signed out" as before.
#include <chrono>
#include <cstdio>
#include <memory>

#include "net/lobby_link.h"
#include "runtime.h"
#include "runtime_online.h"
#include "runtime_unx.h"
#include "score/np_score.h"
#include "unx/mission_clock.h"

namespace aln::online {
namespace {

constexpr int kScoreTimeoutMs = 8000;

score::NpScore& Engine() {
    static score::NpScore engine(
        [](const net::Json& request, net::Json* answer) {
            net::Json body = request;
            net::Json reply;
            std::string code;
            const std::string req = request["req"].as_string();
            if (req == "score.record") {
                if (const std::string character = unx_character(); !character.empty()) body.set("character", character);
                unx::GameMission().Tell(body, unx::GameMission().began());
            }
            if (!lobby_call("unx.request", std::move(body), &reply, &code, kScoreTimeoutMs)) {
                std::printf("NpScore: %s failed (%s)\n", req.c_str(), code.empty() ? "no answer" : code.c_str());
                return false;
            }
            const char* outcome = req == "score.record" ? score::RecordOutcome(reply) : "";
            std::printf("NpScore: %s board %lld -> %s%s%s\n", req.c_str(), (long long)request["board"].as_int(-1),
                        reply["status"].as_string().c_str(), *outcome ? ", " : "", outcome);
            *answer = std::move(reply);
            return true;
        },
        [](const char* online_id) { return runtime_np_is_local_online_id(online_id) != 0; },
        [] {
            return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::system_clock::now().time_since_epoch()).count());
        });
    return engine;
}

bool Ready() { return unx_service_ready(); }

int32_t Create() { return Engine().CreateRequest(); }
int32_t Delete(int32_t request) { return Engine().DeleteRequest(request); }
int32_t Abort(int32_t request) { return Engine().AbortRequest(request); }
int32_t Poll(int32_t request, int32_t* result) { return Engine().Poll(request, result); }

int32_t Record(int32_t request, int32_t board, int64_t score, const void* info, uint32_t* tmp_rank) {
    return Ready() ? Engine().RecordScore(request, board, score, info, tmp_rank) : score::kSignedOut;
}
int32_t Range(int32_t request, int32_t board, int32_t start, void* ranks, uint64_t ranks_size, void* infos, uint64_t infos_size,
              uint64_t count, uint64_t* last_sort, uint32_t* total) {
    return Ready() ? Engine().GetRange(request, board, start, ranks, ranks_size, infos, infos_size, count, last_sort, total)
                   : score::kSignedOut;
}
int32_t Friends(int32_t request, int32_t board, void* ranks, uint64_t ranks_size, void* infos, uint64_t infos_size, uint64_t count,
                uint64_t* last_sort, uint32_t* total, const void* option) {
    return Ready() ? Engine().GetFriends(request, board, ranks, ranks_size, infos, infos_size, count, last_sort, total, option)
                   : score::kSignedOut;
}
int32_t ByNpId(int32_t request, int32_t board, const void* np_ids, uint64_t np_ids_size, void* ranks, uint64_t ranks_size,
               void* infos, uint64_t infos_size, uint64_t count, uint64_t* last_sort, uint32_t* total) {
    return Ready() ? Engine().GetByNpId(request, board, np_ids, np_ids_size, ranks, ranks_size, infos, infos_size, count, last_sort,
                                        total)
                   : score::kSignedOut;
}
int32_t BoardInfo(int32_t request, int32_t board, void* info) {
    return Ready() ? Engine().GetBoardInfo(request, board, info) : score::kSignedOut;
}

} // namespace

void score_install() {
    static const NpScoreHooks hooks = {Create, Delete, Abort, Poll, Record, Range, Friends, ByNpId, BoardInfo};
    runtime_services_set_score_hooks(&hooks);
}

} // namespace aln::online
