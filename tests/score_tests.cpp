// The NpScore library served from the Worker: the layouts the game's code reads, the request lifecycle and the results the game
// treats specially, on a fake Worker. No game, no window.
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#include "score/np_score.h"

using namespace aln;
using namespace aln::score;

namespace {

std::atomic<int> g_checks{0};
int g_failures = 0;
#define CHECK(cond)                                                          \
    do {                                                                     \
        ++g_checks;                                                          \
        if (!(cond)) {                                                       \
            std::printf("FAIL line %d: %s\n", __LINE__, #cond);              \
            ++g_failures;                                                    \
        }                                                                    \
    } while (0)

struct Fake {
    std::mutex m;
    std::condition_variable cv;
    bool hold = false, answers = true;
    net::Json reply;
    net::Json last;
    int calls = 0;
    Backend backend() {
        return [this](const net::Json& request, net::Json* answer) {
            std::unique_lock<std::mutex> lock(m);
            ++calls;
            last = request;
            cv.wait(lock, [&] { return !hold; });
            if (!answers) return false;
            *answer = reply;
            return true;
        };
    }
    void release() {
        std::lock_guard<std::mutex> lock(m);
        hold = false;
        cv.notify_all();
    }
};

NpScore Make(Fake& fake) {
    return NpScore(fake.backend(), [](const char* id) { return std::strncmp(id, "Me", 2) == 0; }, [] { return uint64_t(1700000000000ull); });
}

int32_t Finish(NpScore& np, int32_t request, int32_t* result) {
    for (int i = 0; i < 2000; ++i) {
        const int32_t r = np.Poll(request, result);
        if (r != 1) return r;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return 1;
}

net::Json Entry(const char* name, int rank, int64_t score, const char* info, int64_t time) {
    net::Json e = net::Json::Object();
    e.set("name", name);
    e.set("rank", rank);
    e.set("score", score);
    e.set("info", info);
    e.set("time", time);
    return e;
}

net::Json Ok(net::Json result) {
    net::Json r = net::Json::Object();
    r.set("status", "ok");
    r.set("result", std::move(result));
    return r;
}

template <typename T>
T At(const std::vector<uint8_t>& bytes, size_t offset) {
    T v;
    std::memcpy(&v, bytes.data() + offset, sizeof(T));
    return v;
}

void TestBase64() {
    const uint8_t data[] = {0, 1, 2, 250, 251, 252, 253};
    for (size_t n = 0; n <= sizeof(data); ++n) {
        uint8_t back[16] = {0};
        const std::string text = Base64Encode(data, n);
        CHECK(Base64Decode(text, back, sizeof(back)) == n && std::memcmp(back, data, n) == 0);
    }
    uint8_t small[2];
    CHECK(Base64Decode(Base64Encode(data, 7), small, 2) == 2);
}

void TestRange() {
    Fake fake;
    NpScore np = Make(fake);
    net::Json entries = net::Json::Array();
    entries.push(Entry("Ann", 1, 900, "AQID", 1700000000000ll));
    entries.push(Entry("A very long online name", 2, 5000000000ll, "", 1700000100000ll));
    net::Json result = net::Json::Object();
    result.set("entries", std::move(entries));
    result.set("total", 7);
    fake.reply = Ok(std::move(result));

    // the arrays carry guard bytes: nothing outside the requested entries may change
    std::vector<uint8_t> ranks(kRankBytes * 4, 0xAB), infos(kInfoBytes * 4, 0xCD);
    uint64_t last_sort = 0;
    uint32_t total = 0;
    const int32_t request = np.CreateRequest();
    CHECK(np.GetRange(request, 3, 11, ranks.data(), kRankBytes * 3, infos.data(), kInfoBytes * 3, 3, &last_sort, &total) == 0);
    int32_t result_code = -1;
    CHECK(Finish(np, request, &result_code) == 0 && result_code == 2);
    CHECK(fake.last["req"].as_string() == "score.range" && fake.last["board"].as_int() == 3 && fake.last["start"].as_int() == 10 &&
          fake.last["count"].as_int() == 3 && !fake.last["friends"].as_bool(true));
    CHECK(total == 7 && last_sort == 1700000000000ull * 1000 + 62135596800000000ull);
    CHECK(std::memcmp(ranks.data(), "Ann", 4) == 0 && At<int32_t>(ranks, layout::kSerialRank) == 11 && At<int32_t>(ranks, layout::kRank) == 1 &&
          At<int64_t>(ranks, layout::kScore) == 900 &&
          At<uint64_t>(ranks, layout::kRecordTick) == 1700000000000ull * 1000 + 62135596800000000ull);
    const size_t second = kRankBytes;
    CHECK(std::memcmp(ranks.data() + second, "A very long onlin", 16) == 0 && ranks[second + 16] == 0 &&
          At<int32_t>(ranks, second + layout::kSerialRank) == 12 && At<int64_t>(ranks, second + layout::kScore) == 5000000000ll);
    CHECK(At<uint64_t>(infos, 0) == 3 && infos[8] == 1 && infos[9] == 2 && infos[10] == 3 && At<uint64_t>(infos, kInfoBytes) == 0);
    CHECK(ranks[kRankBytes * 2 + 5] == 0xAB && ranks[kRankBytes * 3] == 0xAB && infos[kInfoBytes * 2] == 0xCD && infos[kInfoBytes * 3] == 0xCD);
    CHECK(np.Poll(request, &result_code) == kInvalidArgument); // the request finished and holds nothing now
    CHECK(np.DeleteRequest(request) == 0 && np.DeleteRequest(request) == kInvalidArgument);

    // an empty board is the result the game takes for "no entries"
    fake.reply = Ok([] { net::Json r = net::Json::Object(); r.set("entries", net::Json::Array()); r.set("total", 0); return r; }());
    const int32_t empty = np.CreateRequest();
    CHECK(np.GetRange(empty, 0, 1, ranks.data(), kRankBytes, infos.data(), kInfoBytes, 1, &last_sort, &total) == 0);
    CHECK(Finish(np, empty, &result_code) == 0 && result_code == kNoRecord && total == 0);

    // more entries than the game asked for are never written
    net::Json many = net::Json::Array();
    for (int i = 0; i < 5; ++i) many.push(Entry("X", i + 1, i, "", 0));
    net::Json big = net::Json::Object();
    big.set("entries", std::move(many));
    big.set("total", 5);
    fake.reply = Ok(std::move(big));
    std::vector<uint8_t> one(kRankBytes * 2, 0xEE);
    const int32_t capped = np.CreateRequest();
    CHECK(np.GetRange(capped, 0, 1, one.data(), kRankBytes, nullptr, 0, 5, nullptr, nullptr) == 0);
    CHECK(Finish(np, capped, &result_code) == 0 && result_code == 1 && one[kRankBytes] == 0xEE);
}

void TestLifecycle() {
    Fake fake;
    fake.hold = true;
    NpScore np = Make(fake);
    fake.reply = Ok(net::Json::Object());
    const int32_t request = np.CreateRequest();
    uint32_t rank = 0;
    uint8_t info[kInfoBytes] = {0};
    CHECK(np.RecordScore(request, 2, 1234, info, &rank) == 0);
    int32_t result = -5;
    CHECK(np.Poll(request, &result) == 1 && result == -5); // still running: nothing is written
    CHECK(np.RecordScore(request, 2, 1, info, &rank) == kInvalidArgument); // one operation at a time
    fake.release();
    CHECK(Finish(np, request, &result) == 0);
    CHECK(np.Poll(9999, &result) == kInvalidArgument && np.Poll(request, nullptr) == kInvalidArgument);
    CHECK(np.RecordScore(7, 2, 1, info, &rank) == kInvalidArgument && np.GetRange(request, -1, 1, info, 1, nullptr, 0, 1, nullptr, nullptr) == kInvalidArgument);
    CHECK(np.GetRange(request, 0, 0, info, kRankBytes, nullptr, 0, 1, nullptr, nullptr) == kInvalidArgument);

    // deleting a running request waits for its Worker call and discards it
    fake.hold = true;
    const int32_t aborted = np.CreateRequest();
    CHECK(np.RecordScore(aborted, 2, 5, info, &rank) == 0);
    std::thread release([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        fake.release();
    });
    CHECK(np.AbortRequest(aborted) == 0);
    release.join();
    CHECK(np.Poll(aborted, &result) == kInvalidArgument);
}

void TestRecord() {
    Fake fake;
    NpScore np = Make(fake);
    uint8_t info[kInfoBytes] = {0};
    const uint8_t blob[] = {9, 8, 7, 6};
    uint64_t size = sizeof(blob);
    std::memcpy(info, &size, 8);
    std::memcpy(info + 8, blob, sizeof(blob));
    uint32_t rank = 0;
    int32_t result = 0;

    net::Json recorded = net::Json::Object();
    recorded.set("recorded", true);
    recorded.set("rank", 4);
    fake.reply = Ok(std::move(recorded));
    int32_t request = np.CreateRequest();
    CHECK(np.RecordScore(request, 13, 77, info, &rank) == 0 && Finish(np, request, &result) == 0 && result == 0 && rank == 4);
    CHECK(fake.last["req"].as_string() == "score.record" && fake.last["board"].as_int() == 13 && fake.last["score"].as_int() == 77 &&
          fake.last["info"].as_string() == Base64Encode(blob, 4));

    uint64_t huge = 100000;
    std::vector<uint8_t> big(kInfoBytes, 0x41);
    std::memcpy(big.data(), &huge, 8);
    request = np.CreateRequest();
    CHECK(np.RecordScore(request, 0, 1, big.data(), &rank) == 0 && Finish(np, request, &result) == 0);
    CHECK(Base64Encode(big.data() + 8, kInfoData) == fake.last["info"].as_string());

    net::Json worse = net::Json::Object();
    worse.set("recorded", false);
    fake.reply = Ok(std::move(worse));
    request = np.CreateRequest();
    CHECK(np.RecordScore(request, 0, 1, info, &rank) == 0 && Finish(np, request, &result) == 0 && result == kNotBest);

    net::Json excluded = net::Json::Object();
    excluded.set("recorded", false);
    excluded.set("excluded", true);
    fake.reply = Ok(std::move(excluded));
    request = np.CreateRequest();
    CHECK(np.RecordScore(request, 0, 1, info, &rank) == 0 && Finish(np, request, &result) == 0 && result == 0);

    const auto outcome = [](const char* flag, bool value) {
        net::Json body = net::Json::Object();
        body.set("recorded", std::string(flag) == "recorded" && value);
        if (std::string(flag) != "recorded") body.set(flag, value);
        return std::string(RecordOutcome(Ok(std::move(body))));
    };
    CHECK(outcome("recorded", true) == "stored");
    CHECK(outcome("encounter", false) == "not stored: the online service admitted no invasion of this side");
    CHECK(outcome("excluded", true) == "not stored: this character is excluded from the boards");
    CHECK(outcome("private", true) == "not stored: ranking statistics are private");
    CHECK(outcome("recorded", false) == "not stored: the board already holds a score at least as high");

    net::Json refused = net::Json::Object();
    refused.set("status", "bad_req");
    CHECK(std::string(RecordOutcome(refused)).empty());
    fake.reply = refused;
    request = np.CreateRequest();
    CHECK(np.RecordScore(request, 0, 1, info, &rank) == 0 && Finish(np, request, &result) == 0 && result == kFailed);
    fake.answers = false;
    request = np.CreateRequest();
    CHECK(np.RecordScore(request, 0, 1, info, &rank) == 0 && Finish(np, request, &result) == 0 && result == kFailed);
}

void TestFriendsAndOwn() {
    Fake fake;
    NpScore np = Make(fake);
    net::Json entries = net::Json::Array();
    entries.push(Entry("Bob", 1, 300, "", 1000));
    net::Json result = net::Json::Object();
    result.set("entries", std::move(entries));
    result.set("total", 2);
    fake.reply = Ok(std::move(result));
    std::vector<uint8_t> ranks(kRankBytes * 2, 0), infos(kInfoBytes * 2, 0);
    int32_t start = 2, hits = -1;
    struct Option {
        uint64_t size;
        int32_t* start;
        int32_t* hits;
    } option{0x18, &start, &hits};
    uint32_t total = 0;
    const int32_t request = np.CreateRequest();
    CHECK(np.GetFriends(request, 5, ranks.data(), ranks.size(), infos.data(), infos.size(), 2, nullptr, &total, &option) == 0);
    int32_t code = 0;
    CHECK(Finish(np, request, &code) == 0 && code == 1 && hits == 1 && total == 2 && At<int32_t>(ranks, layout::kSerialRank) == 2);
    CHECK(fake.last["friends"].as_bool() && fake.last["start"].as_int() == 1);

    // by player id: only the signed-in player's own entry is answered, in a 0x88 entry that starts with hasData
    net::Json own = net::Json::Object();
    own.set("rank", 3);
    own.set("name", "Me");
    own.set("score", 640);
    own.set("info", "");
    own.set("time", 2000);
    net::Json board = net::Json::Object();
    board.set("entry_count", 9);
    board.set("own_index", 4);
    board.set("own", std::move(own));
    fake.reply = Ok(std::move(board));
    std::vector<uint8_t> ids(kNpIdBytes * 2, 0);
    std::memcpy(ids.data(), "Someone", 7);
    std::memcpy(ids.data() + kNpIdBytes, "Me", 2);
    std::vector<uint8_t> players(kPlayerRankBytes * 2, 0);
    const int32_t by_id = np.CreateRequest();
    CHECK(np.GetByNpId(by_id, 1, ids.data(), ids.size(), players.data(), players.size(), nullptr, 0, 2, nullptr, &total) == 0);
    CHECK(Finish(np, by_id, &code) == 0 && code == 0 && total == 9);
    CHECK(At<int32_t>(players, 0) == 0 && At<int32_t>(players, kPlayerRankBytes) == 1);
    CHECK(std::memcmp(players.data() + kPlayerRankBytes + 8, "Me", 3) == 0 &&
          At<int64_t>(players, kPlayerRankBytes + 8 + layout::kScore) == 640 &&
          At<int32_t>(players, kPlayerRankBytes + 8 + layout::kSerialRank) == 5 && At<int32_t>(players, kPlayerRankBytes + 8 + layout::kRank) == 3);
    // nobody of ours in the list: no record
    std::vector<uint8_t> strangers(kNpIdBytes, 0);
    std::memcpy(strangers.data(), "Other", 5);
    const int32_t none = np.CreateRequest();
    CHECK(np.GetByNpId(none, 1, strangers.data(), strangers.size(), players.data(), kPlayerRankBytes, nullptr, 0, 1, nullptr, nullptr) == 0);
    CHECK(Finish(np, none, &code) == 0 && code == kNoRecord);
}

void TestBoardInfo() {
    Fake fake;
    NpScore np = Make(fake);
    fake.reply = Ok(net::Json::Object());
    uint32_t info[6] = {7, 7, 7, 7, 7, 7};
    const int32_t request = np.CreateRequest();
    CHECK(np.GetBoardInfo(request, 4, info) == 0);
    int32_t code = -1;
    CHECK(Finish(np, request, &code) == 0 && code == 0 && info[0] == 1000 && info[1] == 0 && info[2] == 0 && info[3] == 64 &&
          info[4] == 6144 && info[5] == 7);
    CHECK(np.GetBoardInfo(request, -1, info) == kInvalidArgument && np.GetBoardInfo(request, 1, nullptr) == kInvalidArgument);
}

} // namespace

int main() {
    TestBase64();
    TestRange();
    TestLifecycle();
    TestRecord();
    TestFriendsAndOwn();
    TestBoardInfo();
    if (g_failures) {
        std::printf("FAILED (%d checks, %d failures)\n", g_checks.load(), g_failures);
        return 1;
    }
    std::printf("score tests OK (%d checks, 0 failures)\n", g_checks.load());
    return 0;
}
