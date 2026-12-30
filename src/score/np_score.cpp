#include "score/np_score.h"

#include <algorithm>
#include <chrono>
#include <cstring>

namespace aln::score {
namespace {

constexpr uint64_t kTicksAtUnixEpoch = 62135596800000000ull; // microseconds from 0001-01-01 to 1970-01-01
constexpr size_t kRankLimit = 1000;

template <typename T>
void Put(uint8_t* base, size_t offset, T value) {
    std::memcpy(base + offset, &value, sizeof(T));
}

template <typename T>
T Get(const void* base, size_t offset) {
    T value;
    std::memcpy(&value, static_cast<const uint8_t*>(base) + offset, sizeof(T));
    return value;
}

// One rank entry and its game info, from a Worker entry: {rank, name, score, info (base64), time (ms)}.
void WriteEntry(uint8_t* rank, uint8_t* info, const net::Json& entry, int32_t serial) {
    const std::string& name = entry["name"].as_string();
    std::memset(rank + layout::kOnlineId, 0, layout::kOnlineIdChars + 1);
    std::memcpy(rank + layout::kOnlineId, name.data(), std::min(name.size(), layout::kOnlineIdChars));
    Put<int32_t>(rank, layout::kSerialRank, serial);
    Put<int32_t>(rank, layout::kRank, int32_t(entry["rank"].as_int()));
    Put<int64_t>(rank, layout::kScore, entry["score"].as_int());
    Put<uint64_t>(rank, layout::kRecordTick, uint64_t(entry["time"].as_int()) * 1000 + kTicksAtUnixEpoch);
    if (!info) return;
    const size_t size = Base64Decode(entry["info"].as_string(), info + 8, kInfoData);
    Put<uint64_t>(info, 0, size);
}

} // namespace

std::string Base64Encode(const uint8_t* data, size_t size) {
    static const char digits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (size_t i = 0; i < size; i += 3) {
        const uint32_t chunk = uint32_t(data[i]) << 16 | (i + 1 < size ? uint32_t(data[i + 1]) << 8 : 0) | (i + 2 < size ? data[i + 2] : 0);
        out += digits[chunk >> 18 & 63];
        out += digits[chunk >> 12 & 63];
        out += i + 1 < size ? digits[chunk >> 6 & 63] : '=';
        out += i + 2 < size ? digits[chunk & 63] : '=';
    }
    return out;
}

size_t Base64Decode(const std::string& text, uint8_t* out, size_t capacity) {
    size_t size = 0;
    uint32_t bits = 0;
    int have = 0;
    for (const char c : text) {
        int v;
        if (c >= 'A' && c <= 'Z') v = c - 'A';
        else if (c >= 'a' && c <= 'z') v = c - 'a' + 26;
        else if (c >= '0' && c <= '9') v = c - '0' + 52;
        else if (c == '+') v = 62;
        else if (c == '/') v = 63;
        else break;
        bits = bits << 6 | uint32_t(v);
        if (++have == 4) {
            for (int shift = 16; shift >= 0; shift -= 8) {
                if (size < capacity) out[size] = uint8_t(bits >> shift);
                ++size;
            }
            bits = 0, have = 0;
        }
    }
    if (have == 2) {
        if (size < capacity) out[size] = uint8_t(bits >> 4);
        ++size;
    } else if (have == 3) {
        for (int shift = 10; shift >= 2; shift -= 8) {
            if (size < capacity) out[size] = uint8_t(bits >> shift);
            ++size;
        }
    }
    return std::min(size, capacity);
}

NpScore::NpScore(Backend backend, std::function<bool(const char*)> is_local, std::function<uint64_t()> now_ms)
    : backend_(std::move(backend)), is_local_(std::move(is_local)), now_ms_(std::move(now_ms)) {}

NpScore::~NpScore() {
    for (auto& [id, request] : requests_)
        if (request.op && request.op->thread.joinable()) request.op->thread.join();
}

uint64_t NpScore::NowTick() const { return now_ms_() * 1000 + kTicksAtUnixEpoch; }

int32_t NpScore::CreateRequest() {
    std::lock_guard<std::mutex> lock(mutex_);
    const int32_t id = next_++;
    requests_[id] = Request{};
    return id;
}

int32_t NpScore::DeleteRequest(int32_t request) {
    std::unique_ptr<Op> op;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = requests_.find(request);
        if (it == requests_.end()) return kInvalidArgument;
        op = std::move(it->second.op);
        requests_.erase(it);
    }
    if (op && op->thread.joinable()) op->thread.join();
    return 0;
}

int32_t NpScore::AbortRequest(int32_t request) { return DeleteRequest(request) == 0 ? 0 : kInvalidArgument; }

int32_t NpScore::Start(int32_t request, net::Json body, std::function<int32_t(const net::Json&, bool)> finish) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = requests_.find(request);
    if (it == requests_.end() || it->second.op) return kInvalidArgument;
    auto op = std::make_unique<Op>();
    op->finish = std::move(finish);
    Op* raw = op.get();
    raw->thread = std::thread([this, raw, body = std::move(body)] {
        raw->answered = backend_(body, &raw->answer);
        raw->finished = true;
    });
    it->second.op = std::move(op);
    return 0;
}

int32_t NpScore::Poll(int32_t request, int32_t* result) {
    if (!result) return kInvalidArgument;
    std::unique_ptr<Op> op;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = requests_.find(request);
        if (it == requests_.end() || !it->second.op) return kInvalidArgument;
        if (!it->second.op->finished) return 1;
        op = std::move(it->second.op);
    }
    if (op->thread.joinable()) op->thread.join();
    *result = op->finish(op->answer, op->answered);
    return 0;
}

// The Worker's `result` of an answered `ok`, or null; the caller turns "no answer" and refusals into kFailed.
int32_t NpScore::Result(const net::Json& answer, bool answered, const std::function<int32_t(const net::Json&)>& use) {
    if (!answered || answer["status"].as_string() != "ok") return kFailed;
    return use(answer["result"]);
}

const char* RecordOutcome(const net::Json& answer) {
    const net::Json& result = answer["result"];
    if (answer["status"].as_string() != "ok" || !result.is_object()) return "";
    if (result["recorded"].as_bool()) return "stored";
    if (result["excluded"].as_bool() && !result["reason"].is_null()) return "not stored: the mission did not begin after the character's recovery";
    if (result["excluded"].as_bool()) return "not stored: this character is excluded from the boards";
    if (!result["encounter"].is_null() && !result["encounter"].as_bool())
        return "not stored: the online service admitted no invasion of this side";
    if (result["private"].as_bool()) return "not stored: ranking statistics are private";
    return "not stored: the board already holds a score at least as high";
}

int32_t NpScore::RecordScore(int32_t request, int32_t board, int64_t score, const void* game_info, uint32_t* tmp_rank) {
    if (board < 0 || score < 0) return kInvalidArgument;
    std::string info;
    if (game_info) {
        const uint64_t size = std::min<uint64_t>(Get<uint64_t>(game_info, 0), kInfoData);
        info = Base64Encode(static_cast<const uint8_t*>(game_info) + 8, size_t(size));
    }
    net::Json body = net::Json::Object();
    body.set("req", "score.record");
    body.set("board", board);
    body.set("score", score);
    body.set("info", info);
    return Start(request, std::move(body), [this, tmp_rank](const net::Json& answer, bool answered) {
        return Result(answer, answered, [&](const net::Json& result) -> int32_t {
            if (result["recorded"].as_bool()) {
                if (tmp_rank) *tmp_rank = uint32_t(std::max<int64_t>(result["rank"].as_int(), 1));
                return 0;
            }
            if (result["excluded"].as_bool() || result["private"].as_bool()) return 0;
            return kNotBest;
        });
    });
}

int32_t NpScore::GetRange(int32_t request, int32_t board, int32_t start_serial, void* ranks, uint64_t ranks_size, void* infos,
                          uint64_t infos_size, uint64_t count, uint64_t* last_sort, uint32_t* total) {
    count = std::min<uint64_t>({count, kMaxEntries, ranks_size / kRankBytes, infos ? infos_size / kInfoBytes : kMaxEntries});
    if (board < 0 || start_serial < 1 || !ranks || !count) return kInvalidArgument;
    net::Json body = net::Json::Object();
    body.set("req", "score.range");
    body.set("board", board);
    body.set("start", start_serial - 1);
    body.set("count", int64_t(count));
    body.set("friends", false);
    return Start(request, std::move(body), [=, this](const net::Json& answer, bool answered) {
        return Result(answer, answered, [&](const net::Json& result) -> int32_t {
            if (last_sort) *last_sort = NowTick();
            if (total) *total = uint32_t(result["total"].as_int());
            const auto& entries = result["entries"].items();
            int32_t written = 0;
            for (const net::Json& entry : entries) {
                if (uint64_t(written) >= count) break;
                WriteEntry(static_cast<uint8_t*>(ranks) + size_t(written) * kRankBytes,
                           infos ? static_cast<uint8_t*>(infos) + size_t(written) * kInfoBytes : nullptr, entry, start_serial + written);
                ++written;
            }
            return written ? written : kNoRecord;
        });
    });
}

int32_t NpScore::GetFriends(int32_t request, int32_t board, void* ranks, uint64_t ranks_size, void* infos, uint64_t infos_size,
                            uint64_t count, uint64_t* last_sort, uint32_t* total, const void* option) {
    count = std::min<uint64_t>({count, kMaxEntries, ranks_size / kRankBytes, infos ? infos_size / kInfoBytes : kMaxEntries});
    if (board < 0 || !ranks || !count) return kInvalidArgument;
    int32_t* start_ptr = option ? Get<int32_t*>(option, 8) : nullptr;
    int32_t* hits_ptr = option ? Get<int32_t*>(option, 16) : nullptr;
    const int32_t start_serial = start_ptr && *start_ptr > 0 ? *start_ptr : 1;
    net::Json body = net::Json::Object();
    body.set("req", "score.range");
    body.set("board", board);
    body.set("start", start_serial - 1);
    body.set("count", int64_t(count));
    body.set("friends", true);
    return Start(request, std::move(body), [=, this](const net::Json& answer, bool answered) {
        return Result(answer, answered, [&](const net::Json& result) -> int32_t {
            if (last_sort) *last_sort = NowTick();
            if (total) *total = uint32_t(result["total"].as_int());
            int32_t written = 0;
            for (const net::Json& entry : result["entries"].items()) {
                if (uint64_t(written) >= count) break;
                WriteEntry(static_cast<uint8_t*>(ranks) + size_t(written) * kRankBytes,
                           infos ? static_cast<uint8_t*>(infos) + size_t(written) * kInfoBytes : nullptr, entry, start_serial + written);
                ++written;
            }
            if (hits_ptr) *hits_ptr = written;
            return written ? written : kNoRecord;
        });
    });
}

int32_t NpScore::GetByNpId(int32_t request, int32_t board, const void* np_ids, uint64_t np_ids_size, void* ranks, uint64_t ranks_size,
                           void* infos, uint64_t infos_size, uint64_t count, uint64_t* last_sort, uint32_t* total) {
    count = std::min<uint64_t>({count, kMaxEntries, np_ids_size / kNpIdBytes, ranks_size / kPlayerRankBytes,
                                infos ? infos_size / kInfoBytes : kMaxEntries});
    if (board < 0 || !np_ids || !ranks || !count) return kInvalidArgument;
    std::vector<bool> own(size_t(count), false);
    bool any = false;
    for (size_t i = 0; i < count; ++i) {
        const char* id = static_cast<const char*>(np_ids) + i * kNpIdBytes;
        own[i] = is_local_(id);
        any = any || own[i];
    }
    net::Json body = net::Json::Object();
    body.set("req", "score.board");
    body.set("board", board);
    body.set("friends", false);
    return Start(request, std::move(body), [=, this](const net::Json& answer, bool answered) {
        return Result(answer, answered, [&](const net::Json& result) -> int32_t {
            if (last_sort) *last_sort = NowTick();
            if (total) *total = uint32_t(result["entry_count"].as_int());
            const net::Json& mine = result["own"];
            if (!any || !mine.is_object()) return kNoRecord;
            for (size_t i = 0; i < count; ++i) {
                if (!own[i]) continue;
                uint8_t* player = static_cast<uint8_t*>(ranks) + i * kPlayerRankBytes;
                Put<int32_t>(player, 0, 1);
                WriteEntry(player + 8, infos ? static_cast<uint8_t*>(infos) + i * kInfoBytes : nullptr, mine,
                           int32_t(result["own_index"].as_int()) + 1);
            }
            return 0;
        });
    });
}

int32_t NpScore::GetBoardInfo(int32_t request, int32_t board, void* info) {
    if (board < 0 || !info) return kInvalidArgument;
    net::Json body = net::Json::Object();
    body.set("req", "score.board");
    body.set("board", board);
    body.set("friends", false);
    return Start(request, std::move(body), [info](const net::Json& answer, bool answered) -> int32_t {
        if (!answered || answer["status"].as_string() != "ok") return kFailed;
        // rankLimit, updateMode (keep the best), sortMode (highest first), uploadNumLimit, uploadSizeLimit
        const uint32_t values[5] = {uint32_t(kRankLimit), 0, 0, 64, 6144};
        std::memcpy(info, values, sizeof(values));
        return 0;
    });
}

} // namespace aln::score
