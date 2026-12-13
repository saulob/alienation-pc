// The game's NpScore library served from the lobby Worker (docs/UNX.md, "Score boards"): the request lifecycle of
// sceNpScoreCreateRequest, the *Async calls and sceNpScorePollAsync, and the entries the game's own code reads back.
// The layouts below are the ones that code reads (identical in the three supported builds); no other field is written.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "net/json.h"

namespace aln::score {

inline constexpr int32_t kSignedOut = int32_t(0x80550006);
inline constexpr int32_t kInvalidArgument = int32_t(0x80550003);
// Results the game's own code treats as "no such record" and "not a better score"; any other negative result is a failure.
inline constexpr int32_t kNoRecord = int32_t(0x80550812);
inline constexpr int32_t kNotBest = int32_t(0x80550815);
inline constexpr int32_t kFailed = int32_t(0x80550800);

inline constexpr size_t kRankBytes = 0x80;       // SceNpScoreRankData
inline constexpr size_t kPlayerRankBytes = 0x88; // hasData, then a rank entry at +8
inline constexpr size_t kInfoBytes = 0xc8;       // u64 size, 189 data bytes
inline constexpr size_t kInfoData = 189;
inline constexpr size_t kMaxEntries = 100;
inline constexpr size_t kNpIdBytes = 36;

namespace layout { // inside a rank entry
inline constexpr size_t kOnlineId = 0x00, kOnlineIdChars = 16;
inline constexpr size_t kSerialRank = 0x5c, kRank = 0x60, kScore = 0x70, kRecordTick = 0x78;
} // namespace layout

// One Worker call: the operation's fields in, the Worker's answer out; false when it could not be asked.
using Backend = std::function<bool(const net::Json& request, net::Json* answer)>;

// What an accepted score.record stored: the Worker answers "ok" also when it kept nothing. Empty for an unreadable answer.
const char* RecordOutcome(const net::Json& answer);

class NpScore {
public:
    NpScore(Backend backend, std::function<bool(const char* online_id)> is_local, std::function<uint64_t()> now_ms);
    ~NpScore();

    int32_t CreateRequest();
    int32_t DeleteRequest(int32_t request);
    int32_t AbortRequest(int32_t request);
    // 0: finished, `*result` is the operation's result (a count or a negative error); 1: still running; negative: no such request.
    int32_t Poll(int32_t request, int32_t* result);

    int32_t RecordScore(int32_t request, int32_t board, int64_t score, const void* game_info, uint32_t* tmp_rank);
    int32_t GetRange(int32_t request, int32_t board, int32_t start_serial, void* ranks, uint64_t ranks_size, void* infos,
                     uint64_t infos_size, uint64_t count, uint64_t* last_sort, uint32_t* total);
    // `option` is the game's {u64 size, int* startSerialRank, int* hits}.
    int32_t GetFriends(int32_t request, int32_t board, void* ranks, uint64_t ranks_size, void* infos, uint64_t infos_size,
                       uint64_t count, uint64_t* last_sort, uint32_t* total, const void* option);
    int32_t GetByNpId(int32_t request, int32_t board, const void* np_ids, uint64_t np_ids_size, void* ranks, uint64_t ranks_size,
                      void* infos, uint64_t infos_size, uint64_t count, uint64_t* last_sort, uint32_t* total);
    int32_t GetBoardInfo(int32_t request, int32_t board, void* info);

private:
    struct Op {
        std::thread thread;
        std::atomic<bool> finished{false};
        net::Json answer;
        bool answered = false;
        std::function<int32_t(const net::Json& answer, bool answered)> finish;
    };
    struct Request {
        std::unique_ptr<Op> op;
    };

    int32_t Start(int32_t request, net::Json body, std::function<int32_t(const net::Json&, bool)> finish);
    int32_t Result(const net::Json& answer, bool answered, const std::function<int32_t(const net::Json& result)>& use);
    uint64_t NowTick() const;

    Backend backend_;
    std::function<bool(const char*)> is_local_;
    std::function<uint64_t()> now_ms_;
    std::mutex mutex_;
    std::map<int32_t, Request> requests_;
    int32_t next_ = 0x7000;
};

std::string Base64Encode(const uint8_t* data, size_t size);
size_t Base64Decode(const std::string& text, uint8_t* out, size_t capacity);

} // namespace aln::score
