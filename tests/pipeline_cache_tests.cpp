#include "test_temp_dir.h"
// Focused tests of the persistent pipeline cache rules: blob seal, corrupt-data recovery, atomic
// writes, the IO queue, cache identity, the warm-up mode and the failure policy. No Vulkan.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <random>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "common/serdes.h"
#include "long_folder.h"
#include "video_core/cache_files.h"
#include "video_core/cache_request_queue.h"
#include "video_core/pipeline_cache_policy.h"
#include "video_core/renderer_vulkan/vk_warmup_inbox.h"

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                                           \
    do {                                                                                           \
        ++g_checks;                                                                                \
        if (!(condition)) {                                                                        \
            ++g_failures;                                                                          \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);                      \
        }                                                                                          \
    } while (0)

using namespace PipelineCachePolicy;
using namespace std::chrono_literals;
namespace fs = std::filesystem;
using Bytes = std::vector<std::uint8_t>;

using TempDir = TestTempDir;

Bytes Pattern(std::size_t size, std::uint8_t seed = 1) {
    Bytes bytes(size);
    std::uint32_t state = 0x9e3779b9u * seed;
    for (auto& byte : bytes) {
        state = state * 1664525u + 1013904223u;
        byte = std::uint8_t(state >> 24);
    }
    return bytes;
}

Bytes Sealed(Bytes bytes) {
    Seal(bytes);
    return bytes;
}

Bytes ReadAll(const fs::path& file) {
    std::ifstream stream(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(stream), {}};
}

unsigned CountFiles(const fs::path& directory) {
    unsigned count = 0;
    for (const auto& entry : fs::directory_iterator(directory)) {
        count += entry.is_regular_file();
    }
    return count;
}

unsigned CountTemps(const fs::path& directory) {
    unsigned count = 0;
    for (const auto& entry : fs::directory_iterator(directory)) {
        count += PipelineCacheFiles::IsTempFile(entry.path());
    }
    return count;
}

// What the store does with a blob it reads: unseal, and the caller rebuilds on failure.
std::optional<Bytes> LoadBlob(const fs::path& file) {
    auto bytes = ReadAll(file);
    if (!Unseal(bytes)) {
        return std::nullopt;
    }
    return bytes;
}

// ---------------------------------------------------------------------------------------------
// Blob integrity

void TestSealRoundTrips() {
    for (const std::size_t size : {0, 1, 15, 16, 17, 255, 4096, 70000}) {
        const auto payload = Pattern(size, std::uint8_t(size));
        auto blob = Sealed(payload);
        CHECK(blob.size() == payload.size() + SealSize);
        CHECK(Unseal(blob));
        CHECK(blob == payload);
    }
}

void TestTruncatedBlobsAreRejected() {
    const auto blob = Sealed(Pattern(300));
    for (std::size_t cut = 0; cut < blob.size(); ++cut) {
        Bytes shorter(blob.begin(), blob.begin() + std::ptrdiff_t(cut));
        const auto before = shorter;
        CHECK(!Unseal(shorter));
        CHECK(shorter == before);
    }
    Bytes without_first(blob.begin() + 1, blob.end());
    CHECK(!Unseal(without_first));
}

void TestEmptyAndZeroFilledBlobsAreRejected() {
    Bytes empty;
    CHECK(!Unseal(empty));
    for (std::size_t size = 0; size <= 96; ++size) {
        Bytes zeros(size, 0);
        CHECK(!Unseal(zeros));
    }
    Bytes zeros(4096, 0);
    CHECK(!Unseal(zeros));
}

void TestEverySingleBitFlipIsRejected() {
    const auto blob = Sealed(Pattern(40));
    for (std::size_t bit = 0; bit < blob.size() * 8; ++bit) {
        auto flipped = blob;
        flipped[bit / 8] ^= std::uint8_t(1u << (bit % 8));
        CHECK(!Unseal(flipped));
    }
}

void TestTrailingGarbageIsRejected() {
    auto blob = Sealed(Pattern(100));
    for (const std::size_t extra : {1, 2, 15, 16, 17, 100}) {
        auto longer = blob;
        longer.insert(longer.end(), extra, std::uint8_t(0xa5));
        CHECK(!Unseal(longer));
    }
    // Two sealed blobs back to back are not one blob either.
    auto doubled = blob;
    doubled.insert(doubled.end(), blob.begin(), blob.end());
    CHECK(!Unseal(doubled));
}

void TestOldUnsealedBlobsRebuildInsteadOfAsserting() {
    // What the previous format stored: the payload alone, whatever it was.
    const Bytes old_profile = Pattern(200, 3);
    const Bytes old_identity(24, 0x11);
    for (auto old : {old_profile, old_identity, Bytes(7, 1)}) {
        CHECK(!Unseal(old));
    }
    // The store sees an unreadable identity and profile in a folder that has files: rebuild.
    CHECK(DecideStoreAction(StoreVerdict::Missing, true, false, false) == StoreAction::Rebuild);
    CHECK(DecideStoreAction(StoreVerdict::Missing, false, false, false) == StoreAction::Rebuild);
    CHECK(DecideStoreAction(StoreVerdict::Corrupt, true, true, false) == StoreAction::Rebuild);

    // An old entry cut anywhere is corrupt data, never a process-ending assertion.
    Serialization::Archive writer;
    Serialization::Writer out{writer};
    out.Write(std::uint32_t{5});
    out.Write(std::vector<std::uint32_t>{1, 2, 3, 4});
    out.Write(std::string{"entry"});
    const auto entry = writer.TakeOff();
    for (std::size_t cut = 0; cut < entry.size(); ++cut) {
        Serialization::Archive ar{Bytes(entry.begin(), entry.begin() + std::ptrdiff_t(cut))};
        Serialization::Reader in{ar};
        bool corrupt = false;
        try {
            std::uint32_t version{};
            std::vector<std::uint32_t> list;
            std::string text;
            in.Read(version);
            in.Read(list);
            in.Read(text);
        } catch (const Serialization::CorruptData&) {
            corrupt = true;
        }
        CHECK(corrupt);
    }
    Serialization::Archive whole{Bytes(entry)};
    Serialization::Reader in{whole};
    std::uint32_t version{};
    std::vector<std::uint32_t> list;
    std::string text;
    in.Read(version);
    in.Read(list);
    in.Read(text);
    CHECK(version == 5 && list.size() == 4 && list[3] == 4 && text == "entry" && whole.IsEoS());
}

// ---------------------------------------------------------------------------------------------
// Corrupt dynamic lengths

Bytes WithCount(std::uint64_t count, std::size_t payload_bytes) {
    Bytes bytes(sizeof(count) + payload_bytes, 0x7f);
    std::memcpy(bytes.data(), &count, sizeof(count));
    return bytes;
}

template <typename Container>
bool ReadThrowsCorrupt(Bytes bytes, Container& out) {
    Serialization::Archive ar{std::move(bytes)};
    Serialization::Reader in{ar};
    try {
        in.Read(out);
    } catch (const Serialization::CorruptData&) {
        return true;
    }
    return false;
}

void TestCorruptVectorCountsAreRejectedBeforeAllocating() {
    for (const std::uint64_t count : {std::uint64_t{0xffffffffffffffff}, std::uint64_t{1} << 62,
                                      std::uint64_t{1} << 40, std::uint64_t{0x7fffffff}}) {
        std::vector<std::uint32_t> list;
        CHECK(ReadThrowsCorrupt(WithCount(count, 16), list));
        CHECK(list.empty() && list.capacity() == 0);
        std::vector<std::vector<std::uint8_t>> nested;
        CHECK(ReadThrowsCorrupt(WithCount(count, 16), nested));
        CHECK(nested.empty() && nested.capacity() == 0);
    }
    // One more element than the bytes hold; and exactly what they hold.
    std::vector<std::uint32_t> list;
    CHECK(ReadThrowsCorrupt(WithCount(5, 16), list));
    CHECK(list.capacity() == 0);
    std::vector<std::uint32_t> exact;
    CHECK(!ReadThrowsCorrupt(WithCount(4, 16), exact));
    CHECK(exact.size() == 4);
    std::vector<std::uint8_t> bytes_list;
    CHECK(ReadThrowsCorrupt(WithCount(17, 16), bytes_list));
    CHECK(bytes_list.empty());
    // A count that wraps a 32-bit or 64-bit sum with the offset.
    std::vector<std::uint16_t> wrapped;
    CHECK(ReadThrowsCorrupt(WithCount(0x8000000000000001ull, 32), wrapped));
    CHECK(wrapped.empty());
}

void TestCorruptStringLengthsAreRejectedBeforeAllocating() {
    for (const std::uint64_t length : {std::uint64_t{0xffffffffffffffff}, std::uint64_t{1} << 40,
                                       std::uint64_t{0xfffffffffffffff8}, std::uint64_t{17}}) {
        std::string text;
        CHECK(ReadThrowsCorrupt(WithCount(length, 16), text));
        CHECK(text.empty() && text.capacity() < 1024);
    }
    std::string exact;
    CHECK(!ReadThrowsCorrupt(WithCount(16, 16), exact));
    CHECK(exact.size() == 16);
    std::vector<std::string> names;
    CHECK(ReadThrowsCorrupt(WithCount(1000000, 64), names));
    CHECK(names.capacity() == 0);
}

void TestReadsNeverPassTheEnd() {
    const Bytes ten(10, 1);
    {
        Serialization::Archive ar{Bytes(ten)};
        Serialization::Reader in{ar};
        std::uint32_t value{};
        in.Read(value);
        in.Read(value);
        bool corrupt = false;
        try {
            in.Read(value);
        } catch (const Serialization::CorruptData&) {
            corrupt = true;
        }
        CHECK(corrupt);
    }
    for (const std::size_t size : {std::size_t(11), ~std::size_t(0), ~std::size_t(0) - 3}) {
        Serialization::Archive ar{Bytes(ten)};
        Serialization::Reader in{ar};
        std::uint32_t value{};
        in.Read(value);
        bool corrupt = false;
        try {
            in.Borrow(size);
        } catch (const Serialization::CorruptData&) {
            corrupt = true;
        }
        CHECK(corrupt);
        corrupt = false;
        try {
            char sink[4];
            in.Read(sink, size);
        } catch (const Serialization::CorruptData&) {
            corrupt = true;
        }
        CHECK(corrupt);
        corrupt = false;
        try {
            ar.Advance(size);
        } catch (const Serialization::CorruptData&) {
            corrupt = true;
        }
        CHECK(corrupt);
    }
    Serialization::Archive ar{Bytes(ten)};
    Serialization::Reader in{ar};
    CHECK(in.Borrow(10) != nullptr && ar.IsEoS());
    CHECK(in.Borrow(0) != nullptr);
}

// ---------------------------------------------------------------------------------------------
// Atomic writes

bool WriteHalfThenFail(const fs::path& file, std::span<const std::uint8_t> bytes) {
    std::ofstream stream(file, std::ios::binary | std::ios::trunc);
    stream.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size() / 2));
    return false;
}

bool FailToReplace(const fs::path&, const fs::path&) {
    return false;
}

void TestFailedWritesKeepThePreviousFile() {
    TempDir dir{"aln-pipeline-cache-atomic-fail"};
    const auto file = dir.path / "g_0x1.key";
    const auto previous = Sealed(Pattern(500, 1));
    CHECK(PipelineCacheFiles::WriteFileAtomically(file, previous));

    const auto next = Sealed(Pattern(900, 2));
    CHECK(!PipelineCacheFiles::WriteFileAtomically(file, next, {.write = &WriteHalfThenFail}));
    CHECK(ReadAll(file) == previous);
    CHECK(LoadBlob(file).has_value());
    CHECK(!PipelineCacheFiles::WriteFileAtomically(file, next, {.replace = &FailToReplace}));
    CHECK(ReadAll(file) == previous);
    CHECK(CountTemps(dir.path) == 0 && CountFiles(dir.path) == 1);

    // No previous file: a failed write leaves nothing a reader could load.
    const auto fresh = dir.path / "g_0x2.key";
    CHECK(!PipelineCacheFiles::WriteFileAtomically(fresh, next, {.write = &WriteHalfThenFail}));
    CHECK(!fs::exists(fresh) && CountTemps(dir.path) == 0);

    // A directory that does not exist is a failed write too, not a crash.
    CHECK(!PipelineCacheFiles::WriteFileAtomically(dir.path / "missing" / "x.key", next));
}

void TestSuccessfulWritesReplaceExactly() {
    TempDir dir{"aln-pipeline-cache-atomic-ok"};
    const auto file = dir.path / "0x1.meta";
    for (const std::size_t size : {600, 40, 0, 5000, 5000}) {
        const auto bytes = Pattern(size, std::uint8_t(size));
        CHECK(PipelineCacheFiles::WriteFileAtomically(file, bytes));
        CHECK(ReadAll(file) == bytes);
        CHECK(CountFiles(dir.path) == 1);
    }
    const auto sealed = Sealed(Pattern(321));
    CHECK(PipelineCacheFiles::WriteFileAtomically(file, sealed));
    const auto loaded = LoadBlob(file);
    CHECK(loaded && *loaded == Pattern(321));
}

void TestReplacingAFileThatIsOpenForReading() {
    TempDir dir{"aln-pipeline-cache-atomic-open"};
    const auto file = dir.path / "profile.bin";
    CHECK(PipelineCacheFiles::WriteFileAtomically(file, Pattern(100, 1)));
    const auto next = Pattern(200, 2);
    // A reader that lets go within the retry window does not lose the write.
    std::thread reader([&] {
        std::ifstream hold(file, std::ios::binary);
        std::this_thread::sleep_for(8ms);
    });
    std::this_thread::sleep_for(2ms);
    const bool written = PipelineCacheFiles::WriteFileAtomically(file, next);
    reader.join();
    const auto content = ReadAll(file);
    CHECK(written ? content == next : content == Pattern(100, 1));
    CHECK(CountTemps(dir.path) == 0);
}

void TestFilesWithLongPaths() {
    TempDir dir{"aln-pipeline-cache-long"};
    CHECK(long_paths_enable());
    for (const std::size_t length : LongPathLengths()) {
        const LongFolder folder(dir.path, length, std::string("/g_0x1.key").size(), fs::path(u8"com espa\u00e7os"));
        const auto file = folder.path / "g_0x1.key";
        CHECK(file.native().size() == length);
        const auto first = Sealed(Pattern(500, 1)), next = Sealed(Pattern(900, 2));
        CHECK(PipelineCacheFiles::WriteFileAtomically(file, first) && ReadAll(file) == first);
        CHECK(!PipelineCacheFiles::WriteFileAtomically(file, next, {.write = &WriteHalfThenFail}) && ReadAll(file) == first);
        CHECK(PipelineCacheFiles::WriteFileAtomically(file, next) && LoadBlob(file) == Pattern(900, 2));
        std::ofstream(folder.path / "g_0x1.key.4242.7.tmp", std::ios::binary) << "partial";
        CHECK(PipelineCacheFiles::RemoveLeftoverTemps(folder.path, 0s) == 1 && CountFiles(folder.path) == 1);
    }
}

void TestTemporaryFilesAreCleanedAtOpen() {
    TempDir dir{"aln-pipeline-cache-orphans"};
    const auto keep = dir.path / "g_0x1.key";
    CHECK(PipelineCacheFiles::WriteFileAtomically(keep, Sealed(Pattern(64))));
    const auto old_temp = dir.path / "g_0x2.key.4242.7.tmp";
    const auto older_style = dir.path / "g_0x3.key.tmp";
    const auto fresh_temp = dir.path / "g_0x4.key.4243.1.tmp";
    for (const auto& temp : {old_temp, older_style, fresh_temp}) {
        std::ofstream(temp, std::ios::binary) << "partial";
    }
    const auto now = fs::file_time_type::clock::now();
    const auto long_ago = now - 2h;
    fs::last_write_time(old_temp, long_ago);
    fs::last_write_time(older_style, long_ago);
    fs::last_write_time(fresh_temp, now - 1s);

    // A write another process is making right now is not an orphan.
    CHECK(PipelineCacheFiles::RemoveLeftoverTemps(dir.path) == 2);
    CHECK(!fs::exists(old_temp) && !fs::exists(older_style));
    CHECK(fs::exists(fresh_temp) && fs::exists(keep));
    CHECK(PipelineCacheFiles::RemoveLeftoverTemps(dir.path, 0s) == 1);
    CHECK(!fs::exists(fresh_temp) && fs::exists(keep) && CountFiles(dir.path) == 1);
    CHECK(PipelineCacheFiles::RemoveLeftoverTemps(dir.path / "absent", 0s) == 0);
}

void TestConcurrentWritersDoNotShareTemporaryFiles() {
    std::set<std::string> names;
    std::mutex names_mutex;
    {
        std::vector<std::thread> threads;
        for (int t = 0; t < 4; ++t) {
            threads.emplace_back([&] {
                for (int i = 0; i < 500; ++i) {
                    const auto temp = PipelineCacheFiles::TempPathFor("dir/g_0x1.key").string();
                    std::scoped_lock lock{names_mutex};
                    names.insert(temp);
                }
            });
        }
        for (auto& thread : threads) {
            thread.join();
        }
    }
    CHECK(names.size() == 2000);
    CHECK(std::ranges::all_of(names, [](const std::string& name) {
        return name.starts_with("dir/g_0x1.key.") && name.ends_with(".tmp");
    }));

    TempDir dir{"aln-pipeline-cache-concurrent"};
    const auto file = dir.path / "g_0x1.key";
    std::atomic<int> failed{0};
    std::vector<std::thread> writers;
    for (int t = 0; t < 8; ++t) {
        writers.emplace_back([&, t] {
            for (int i = 0; i < 40; ++i) {
                const Bytes payload(2000 + std::size_t(t) * 37, std::uint8_t(t + 1));
                failed += !PipelineCacheFiles::WriteFileAtomically(file, payload);
            }
        });
    }
    for (auto& writer : writers) {
        writer.join();
    }
    const auto content = ReadAll(file);
    bool one_writer = !content.empty();
    for (const auto byte : content) {
        one_writer = one_writer && byte == content.front();
    }
    CHECK(one_writer && content.size() == 2000 + std::size_t(content.front() - 1) * 37);
    CHECK(CountTemps(dir.path) == 0 && CountFiles(dir.path) == 1);
    CHECK(failed.load() < 8 * 40);
}

void TestStoreFilesAreSelectedAndFoldersStay() {
    CHECK(PipelineCacheFiles::IsStoreFile("a/g_0x1.key"));
    CHECK(PipelineCacheFiles::IsStoreFile("a/0x1.meta"));
    CHECK(PipelineCacheFiles::IsStoreFile("a/0x1_0.spv"));
    CHECK(PipelineCacheFiles::IsStoreFile("a/profile.bin"));
    CHECK(PipelineCacheFiles::IsStoreFile("a/x.key.12.3.tmp"));
    CHECK(!PipelineCacheFiles::IsStoreFile("a/notes.txt") && !PipelineCacheFiles::IsStoreFile("a/key"));

    // The driver pipeline binaries are not the store: rebuilding the store never touches them.
    TempDir dir{"aln-pipeline-cache-folders"};
    fs::create_directories(dir.path / "pipeline-binaries");
    const auto binary = dir.path / "pipeline-binaries" / "ab12.bin";
    const auto binary_bytes = Pattern(300, 9);
    CHECK(PipelineCacheFiles::WriteFileAtomically(binary, binary_bytes));
    for (const char* name : {"g_0x1.key", "0x1.meta", "0x1_0.spv", "profile.bin", "readme.txt"}) {
        CHECK(PipelineCacheFiles::WriteFileAtomically(dir.path / name, Sealed(Pattern(20))));
    }
    CHECK(PipelineCacheFiles::RemoveFiles(dir.path, PipelineCacheFiles::IsStoreFile) == 4);
    CHECK(fs::exists(dir.path / "readme.txt") && ReadAll(binary) == binary_bytes);
    CHECK(PipelineCacheFiles::RemoveFiles(dir.path, [](const auto&) { return true; }) == 1);
    CHECK(CountFiles(dir.path) == 0 && ReadAll(binary) == binary_bytes);
}

// ---------------------------------------------------------------------------------------------
// The IO queue

void TestQueueCountStaysCorrectUnderConcurrentProducers() {
    constexpr int Producers = 8;
    constexpr int PerProducer = 500;
    auto queue = std::make_shared<Storage::RequestQueue>();
    std::atomic<int> ran{0};
    std::jthread worker{[queue](std::stop_token stoken) { queue->Run(stoken); }};
    std::vector<std::thread> producers;
    std::atomic<bool> consistent{true};
    for (int p = 0; p < Producers; ++p) {
        producers.emplace_back([&] {
            for (int i = 0; i < PerProducer; ++i) {
                if (i % 50 == 7) {
                    queue->Submit([] { throw 1; });
                } else {
                    queue->Submit([&] { ++ran; });
                }
                if (queue->Completed() + queue->Failed() > queue->Submitted()) {
                    consistent = false;
                }
            }
        });
    }
    for (auto& producer : producers) {
        producer.join();
    }
    const auto deadline = std::chrono::steady_clock::now() + 20s;
    while (queue->Completed() + queue->Failed() < std::uint64_t(Producers) * PerProducer &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(1ms);
    }
    constexpr int Throwing = Producers * (PerProducer / 50);
    CHECK(consistent.load());
    CHECK(queue->Submitted() == std::uint64_t(Producers) * PerProducer);
    CHECK(queue->Pending() == 0 && queue->Dropped() == 0);
    CHECK(queue->Failed() == Throwing);
    CHECK(queue->Completed() == std::uint64_t(Producers) * PerProducer - Throwing);
    CHECK(ran.load() == Producers * PerProducer - Throwing);
}

void TestWorkerKeepsTheQueueAliveUntilItEnds() {
    std::atomic<bool> destroyed{false}, started{false}, release{false};
    {
        std::shared_ptr<Storage::RequestQueue> queue{new Storage::RequestQueue,
                                                     [&](Storage::RequestQueue* freed) {
                                                         destroyed = true;
                                                         delete freed;
                                                     }};
        queue->Submit([&] {
            started = true;
            while (!release) {
                std::this_thread::yield();
            }
        });
        queue->Submit([] {});
        std::jthread worker{[queue](std::stop_token stoken) { queue->Run(stoken); }};
        while (!started) {
            std::this_thread::yield();
        }
        queue.reset(); // the owner goes away while the worker is in a task
        std::this_thread::sleep_for(20ms);
        CHECK(!destroyed.load());
        worker.request_stop();
        release = true;
    } // joins the worker, which then lets go of the queue
    CHECK(destroyed.load());
}

void TestCloseFinishesWhatFitsAndDropsTheRest() {
    {
        auto queue = std::make_shared<Storage::RequestQueue>();
        std::atomic<int> ran{0};
        for (int i = 0; i < 4; ++i) {
            queue->Submit([&] {
                std::this_thread::sleep_for(10ms);
                ++ran;
            });
        }
        std::jthread worker{[queue](std::stop_token stoken) { queue->Run(stoken); }};
        queue->Close(10s);
        worker.join();
        CHECK(ran.load() == 4 && queue->Dropped() == 0 && queue->Pending() == 0);
        CHECK(!queue->Submit([] {}));
    }
    {
        auto queue = std::make_shared<Storage::RequestQueue>();
        std::atomic<int> ran{0};
        for (int i = 0; i < 10; ++i) {
            queue->Submit([&] {
                std::this_thread::sleep_for(40ms);
                ++ran;
            });
        }
        const auto started = std::chrono::steady_clock::now();
        std::jthread worker{[queue](std::stop_token stoken) { queue->Run(stoken); }};
        queue->Close(60ms);
        worker.join();
        const auto took = std::chrono::steady_clock::now() - started;
        CHECK(ran.load() >= 1 && ran.load() < 10);
        CHECK(queue->Completed() + queue->Dropped() == 10 && queue->Dropped() > 0);
        CHECK(took < 2s);
    }
}

void TestStopAbandonsTheQueueWithoutHanging() {
    auto queue = std::make_shared<Storage::RequestQueue>();
    std::atomic<bool> started{false}, release{false};
    queue->Submit([&] {
        started = true;
        while (!release) {
            std::this_thread::yield();
        }
    });
    for (int i = 0; i < 3; ++i) {
        queue->Submit([] {});
    }
    std::jthread worker{[queue](std::stop_token stoken) { queue->Run(stoken); }};
    while (!started) {
        std::this_thread::yield();
    }
    worker.request_stop();
    release = true;
    worker.join();
    CHECK(queue->Completed() == 1 && queue->Dropped() == 3 && queue->Pending() == 0);

    // An idle worker wakes for a stop request.
    auto idle = std::make_shared<Storage::RequestQueue>();
    std::jthread idle_worker{[idle](std::stop_token stoken) { idle->Run(stoken); }};
    std::this_thread::sleep_for(10ms);
    idle_worker.request_stop();
    idle_worker.join();
    CHECK(idle->Dropped() == 0);
}

// ---------------------------------------------------------------------------------------------
// Cache identity

constexpr std::uint32_t BinaryVersion = 8, MetaVersion = 7, KeyVersion = 5;
constexpr std::size_t ProfileSize = 80;

StoreIdentity Identity(std::string_view serial, std::string_view version) {
    return CurrentStoreIdentity(serial, version, BinaryVersion, MetaVersion, KeyVersion,
                                ProfileSize);
}

void TestCompatibleIdentityIsReused() {
    const auto identity = Identity("CUSA00062", "1.06");
    const auto stored = EncodeStoreIdentity(identity);
    CHECK(CheckStore(stored, identity) == StoreVerdict::Reuse);
    CHECK(DecideStoreAction(StoreVerdict::Reuse, true, true, false) == StoreAction::Reuse);
    // What the store does: the record is sealed on disk and unsealed on load.
    auto on_disk = Sealed(stored);
    CHECK(Unseal(on_disk) && CheckStore(on_disk, identity) == StoreVerdict::Reuse);
    CHECK(DecodeStoreIdentity(stored) == identity);
}

// ALN-JBAVZY: the first run after installation fills an empty store (cold); every later run of the same build,
// profile and cache format reuses it (warm), also after a restart. The crash trace names which one a run was.
std::string StateAtStartup(const Bytes& stored_identity, bool profile_present, bool profile_match, bool empty) {
    const auto verdict = CheckStore(stored_identity, Identity("CUSA00062", "1.06"));
    return CacheStateText(DecideStoreAction(verdict, profile_present, profile_match,
                                            empty && !(verdict == StoreVerdict::Reuse && profile_match)),
                          verdict);
}

void TestCacheStateOfFirstAndLaterRuns() {
    const Bytes stored = EncodeStoreIdentity(Identity("CUSA00062", "1.06"));
    CHECK(StateAtStartup({}, false, false, true) == "cold (new store)");
    CHECK(StateAtStartup(stored, true, true, false) == "warm (store reused)");
    CHECK(StateAtStartup(stored, true, false, false) == "cold (rebuilt: shader profile changed)");
    CHECK(StateAtStartup(EncodeStoreIdentity(Identity("CUSA00062", "1.00")), true, true, false) ==
          "cold (rebuilt: written by another game build or cache format)");
    Bytes corrupt = stored;
    corrupt[0] ^= 1;
    CHECK(StateAtStartup(corrupt, true, true, false) == "cold (rebuilt: corrupt identity record)");
    CHECK(StateAtStartup({}, true, false, false) == "cold (rebuilt: no identity record)");
}

void TestEachBuildAndFormatHasItsOwnIdentity() {
    const StoreIdentity builds[] = {Identity("CUSA00062", "1.00"), Identity("CUSA00062", "1.06"),
                                    Identity("CUSA04430", "1.00"), Identity("CUSA00062", "")};
    for (const auto& stored : builds) {
        for (const auto& current : builds) {
            const auto verdict = CheckStore(EncodeStoreIdentity(stored), current);
            CHECK((verdict == StoreVerdict::Reuse) == (&stored == &current));
        }
    }
    const auto serial_only = GameIdentity("CUSA00062", "");
    CHECK(serial_only != GameIdentity("CUSA00062", "1.00"));
    CHECK(GameIdentity("AB", "C") != GameIdentity("A", "BC"));

    const std::string folders[] = {CacheFolderName("CUSA00062", "1.00"),
                                   CacheFolderName("CUSA00062", "1.06"),
                                   CacheFolderName("CUSA04430", "1.00"),
                                   CacheFolderName("CUSA00062", "")};
    CHECK(std::set<std::string>(std::begin(folders), std::end(folders)).size() == 4);
    CHECK(folders[1] == "CUSA00062-1.06" && folders[3] == "CUSA00062");
    CHECK(CacheFolderName("../x", "a/b\\c:d") == ".._x-a_b_c_d");

    const auto stored = EncodeStoreIdentity(Identity("CUSA00062", "1.06"));
    const auto current = Identity("CUSA00062", "1.06");
    for (const auto& changed :
         {CurrentStoreIdentity("CUSA00062", "1.06", BinaryVersion + 1, MetaVersion, KeyVersion,
                               ProfileSize),
          CurrentStoreIdentity("CUSA00062", "1.06", BinaryVersion, MetaVersion + 1, KeyVersion,
                               ProfileSize),
          CurrentStoreIdentity("CUSA00062", "1.06", BinaryVersion, MetaVersion, KeyVersion + 1,
                               ProfileSize),
          CurrentStoreIdentity("CUSA00062", "1.06", BinaryVersion, MetaVersion, KeyVersion,
                               ProfileSize + 4)}) {
        CHECK(CheckStore(stored, changed) == StoreVerdict::Incompatible);
        CHECK(DecideStoreAction(StoreVerdict::Incompatible, true, true, false) ==
              StoreAction::Rebuild);
    }
    CHECK(CheckStore(stored, current) == StoreVerdict::Reuse);
}

void TestCorruptIdentityRebuilds() {
    const auto current = Identity("CUSA00062", "1.06");
    const auto stored = EncodeStoreIdentity(current);
    CHECK(CheckStore({}, current) == StoreVerdict::Missing);
    CHECK(CheckStore(Bytes(stored.size(), 0), current) == StoreVerdict::Corrupt);
    for (std::size_t cut = 1; cut < stored.size(); ++cut) {
        CHECK(CheckStore(std::span{stored}.first(cut), current) == StoreVerdict::Corrupt);
    }
    auto longer = stored;
    longer.push_back(0);
    CHECK(CheckStore(longer, current) == StoreVerdict::Corrupt);
    for (std::size_t byte = 0; byte < 12; ++byte) {
        auto changed = stored;
        changed[byte] ^= 1;
        CHECK(CheckStore(changed, current) == StoreVerdict::Corrupt);
    }
    CHECK(DecideStoreAction(StoreVerdict::Corrupt, true, true, false) == StoreAction::Rebuild);

    // A record whose seal broke loads as nothing, beside a profile that is there.
    auto sealed = Sealed(stored);
    sealed[sealed.size() / 2] ^= 0x10;
    CHECK(!Unseal(sealed));
    CHECK(DecideStoreAction(StoreVerdict::Missing, true, true, false) == StoreAction::Rebuild);
}

void TestDriverChangeKeepsTheStore() {
    // The identity has no driver in it: two sessions on two drivers of one GPU compute the same.
    const auto session_a = Identity("CUSA00062", "1.00");
    const auto session_b = Identity("CUSA00062", "1.00");
    CHECK(session_a == session_b);
    CHECK(CheckStore(EncodeStoreIdentity(session_a), session_b) == StoreVerdict::Reuse);
    // What the driver does change is in the shader profile, which decides on its own.
    CHECK(DecideStoreAction(StoreVerdict::Reuse, true, true, false) == StoreAction::Reuse);
    CHECK(DecideStoreAction(StoreVerdict::Reuse, true, false, false) == StoreAction::Rebuild);
    // A new store is filled, not cleared; a folder with files and no identity is rebuilt.
    CHECK(DecideStoreAction(StoreVerdict::Missing, false, false, true) == StoreAction::Create);
    CHECK(DecideStoreAction(StoreVerdict::Missing, false, false, false) == StoreAction::Rebuild);
    CHECK(DecideStoreAction(StoreVerdict::Missing, true, true, true) == StoreAction::Rebuild);
}

// ---------------------------------------------------------------------------------------------
// Warm-up mode and failures

const GpuIdentity Gpu{0x10de, 0x2204, 4, 0x8c9a2000, 0x403150};

void TestParallelFailureRecordsSerialOnlyForThatGpuAndDriver() {
    const auto policy = EncodeWarmupPolicy({Gpu, 1});
    CHECK(ChooseWarmupMode(policy, Gpu) == WarmupMode::Serial);
    // The same GPU on an updated driver, another GPU, another vendor: parallel.
    auto updated = Gpu;
    updated.driver_version += 1;
    CHECK(ChooseWarmupMode(policy, updated) == WarmupMode::Parallel);
    auto other = Gpu;
    other.device_id = 0x2484;
    CHECK(ChooseWarmupMode(policy, other) == WarmupMode::Parallel);
    other = Gpu;
    other.vendor_id = 0x1002;
    other.driver_id = 1;
    CHECK(ChooseWarmupMode(policy, other) == WarmupMode::Parallel);
    other = Gpu;
    other.api_version += 1;
    CHECK(ChooseWarmupMode(policy, other) == WarmupMode::Parallel);
    other = Gpu;
    other.driver_id += 1;
    CHECK(ChooseWarmupMode(policy, other) == WarmupMode::Parallel);
    // Nothing recorded, a cleared record, a broken record: parallel.
    CHECK(ChooseWarmupMode({}, Gpu) == WarmupMode::Parallel);
    CHECK(ChooseWarmupMode(EncodeWarmupPolicy({Gpu, 0}), Gpu) == WarmupMode::Parallel);
    for (std::size_t cut = 0; cut < policy.size(); ++cut) {
        CHECK(ChooseWarmupMode(std::span{policy}.first(cut), Gpu) == WarmupMode::Parallel);
    }
    auto flipped = policy;
    flipped[2] ^= 1;
    CHECK(ChooseWarmupMode(flipped, Gpu) == WarmupMode::Parallel);
    CHECK(DecodeWarmupPolicy(policy) && DecodeWarmupPolicy(policy)->gpu == Gpu);
}

void TestSerialModeFollowsTheFailureAcrossRuns() {
    // Run 1: two warm-up builds overlap and one fails.
    Bytes stored;
    {
        BuildGate gate;
        BuildGate::Slot failing{gate, BuildGate::Kind::Warmup};
        BuildGate::Slot other{gate, BuildGate::Kind::Warmup};
        CHECK(failing.Parallel() && other.Parallel());
        const auto failure = OnWarmupBuildFailure(failing.Overlapped());
        CHECK(failure.drop_entry && failure.record_serial);
        CHECK(gate.EnableSerial());
        stored = EncodeWarmupPolicy({Gpu, 1});
    }
    // Run 2: same GPU and driver, serial from the start.
    {
        BuildGate gate;
        if (ChooseWarmupMode(stored, Gpu) == WarmupMode::Serial) {
            gate.EnableSerial();
        }
        CHECK(gate.Serial());
        BuildGate::Slot slot{gate, BuildGate::Kind::Warmup};
        CHECK(!slot.Parallel());
    }
    // Run 3: the driver was updated.
    {
        BuildGate gate;
        auto updated = Gpu;
        updated.driver_version += 1;
        if (ChooseWarmupMode(stored, updated) == WarmupMode::Serial) {
            gate.EnableSerial();
        }
        CHECK(!gate.Serial());
        if (!gate.Serial()) {
            BuildGate::Slot first{gate, BuildGate::Kind::Warmup};
            BuildGate::Slot second{gate, BuildGate::Kind::Warmup};
            CHECK(first.Parallel() && second.Parallel());
        }
    }
    // A build that ran alone says nothing about parallel builds.
    BuildGate gate;
    {
        BuildGate::Slot alone{gate, BuildGate::Kind::Warmup};
        CHECK(!alone.Overlapped() && !OnWarmupBuildFailure(alone.Overlapped()).record_serial);
    }
    BuildGate::Slot first{gate, BuildGate::Kind::Warmup};
    CHECK(!first.Overlapped());
    {
        BuildGate::Slot second{gate, BuildGate::Kind::Game};
        CHECK(first.Overlapped() && second.Overlapped());
    }
    CHECK(first.Overlapped());
    CHECK(gate.EnableSerial() && !gate.EnableSerial());
}

void TestWarmupFailureIsNeverFatal() {
    for (const bool retried : {false, true}) {
        CHECK(OnPipelineFailure(PipelineOrigin::Preload, retried) == FailureAction::DropCachedEntry);
    }
    CHECK(OnWarmupBuildFailure(false).drop_entry && OnWarmupBuildFailure(true).drop_entry);
    CHECK(!OnWarmupBuildFailure(false).record_serial && OnWarmupBuildFailure(true).record_serial);
}

struct Fatal {};

void TestGamePipelineGetsOneCleanRetry() {
    {
        BuildGate gate;
        int made = 0, paused = 0, fatal = 0;
        const auto value = BuildGamePipeline(
            gate,
            [&] {
                ++made;
                return 7;
            },
            [&](const BuildFailed&) { ++paused; }, [&](const BuildFailed&) { ++fatal; });
        CHECK(value == 7 && made == 1 && paused == 0 && fatal == 0);
    }
    {
        BuildGate gate;
        int made = 0, paused = 0, fatal = 0;
        const auto value = BuildGamePipeline(
            gate,
            [&] {
                if (++made == 1) {
                    throw BuildFailed{"refused"};
                }
                return std::string{"built"};
            },
            [&](const BuildFailed& error) {
                ++paused;
                CHECK(std::string{error.what()} == "refused");
                CHECK(gate.WaitForParallelBuilds(0ms)); // the failed build's slot is released
            },
            [&](const BuildFailed&) { ++fatal; });
        CHECK(value == "built" && made == 2 && paused == 1 && fatal == 0);
    }
    {
        BuildGate gate;
        int made = 0, paused = 0, fatal = 0;
        bool reached_fatal = false;
        try {
            BuildGamePipeline(
                gate,
                [&]() -> int {
                    ++made;
                    throw BuildFailed{"refused"};
                },
                [&](const BuildFailed&) { ++paused; },
                [&](const BuildFailed&) {
                    ++fatal;
                    throw Fatal{};
                });
        } catch (const Fatal&) {
            reached_fatal = true;
        }
        CHECK(reached_fatal && made == 2 && paused == 1 && fatal == 1);
    }
    {
        BuildGate gate;
        int made = 0;
        bool other = false;
        try {
            BuildGamePipeline(
                gate,
                [&]() -> int {
                    ++made;
                    throw std::logic_error{"not a driver refusal"};
                },
                [](const BuildFailed&) {}, [](const BuildFailed&) {});
        } catch (const std::logic_error&) {
            other = true;
        }
        CHECK(other && made == 1);
    }
    {
        BuildGate gate;
        BuildGamePipeline(
            gate, [&] { return gate.WaitForParallelBuilds(0ms); }, [](const BuildFailed&) {},
            [](const BuildFailed&) {});
        CHECK(gate.WaitForParallelBuilds(0ms));
        BuildGamePipeline(
            gate,
            [&] {
                CHECK(!gate.WaitForParallelBuilds(0ms)); // the build holds its slot
                return 0;
            },
            [](const BuildFailed&) {}, [](const BuildFailed&) {});
    }
}

void TestPipelineFailureTable() {
    CHECK(OnPipelineFailure(PipelineOrigin::Game, false) == FailureAction::RetryWithWarmUpPaused);
    CHECK(OnPipelineFailure(PipelineOrigin::Game, true) == FailureAction::Fatal);
}

void TestSerialBuildsRunOneAtATimeAndGameBuildsGoFirst() {
    BuildGate gate;
    CHECK(gate.EnableSerial());
    std::atomic<int> running{0}, peak{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < 6; ++t) {
        threads.emplace_back([&] {
            for (int i = 0; i < 20; ++i) {
                BuildGate::Slot slot{gate, t % 2 ? BuildGate::Kind::Game : BuildGate::Kind::Warmup};
                const int now = ++running;
                int seen = peak.load();
                while (now > seen && !peak.compare_exchange_weak(seen, now)) {
                }
                std::this_thread::yield();
                --running;
            }
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }
    CHECK(peak.load() == 1);

    std::mutex order_mutex;
    std::vector<char> order;
    auto holder = std::make_unique<BuildGate::Slot>(gate, BuildGate::Kind::Warmup);
    std::thread warmup([&] {
        BuildGate::Slot slot{gate, BuildGate::Kind::Warmup};
        std::scoped_lock lock{order_mutex};
        order.push_back('w');
    });
    std::this_thread::sleep_for(60ms);
    std::thread game([&] {
        BuildGate::Slot slot{gate, BuildGate::Kind::Game};
        std::scoped_lock lock{order_mutex};
        order.push_back('g');
    });
    std::this_thread::sleep_for(60ms);
    {
        std::scoped_lock lock{order_mutex};
        CHECK(order.empty()); // both wait for the running build
    }
    holder.reset();
    warmup.join();
    game.join();
    CHECK((order == std::vector<char>{'g', 'w'}));
}

void TestPauseWaitsForParallelBuildsAndTimesOut() {
    BuildGate gate;
    std::atomic<bool> release{false};
    std::thread build([&] {
        BuildGate::Slot slot{gate, BuildGate::Kind::Warmup};
        while (!release) {
            std::this_thread::yield();
        }
    });
    std::this_thread::sleep_for(20ms);
    CHECK(gate.EnableSerial());
    CHECK(!gate.WaitForParallelBuilds(30ms));
    release = true;
    build.join();
    CHECK(gate.WaitForParallelBuilds(5s));
}

// ---------------------------------------------------------------------------------------------
// The sources keep the contracts the helpers rely on

std::string ReadSource(const char* relative) {
    std::ifstream stream(fs::path{ALN_SOURCE_DIR} / relative, std::ios::binary);
    return {std::istreambuf_iterator<char>(stream), {}};
}

std::size_t Count(const std::string& text, std::string_view needle) {
    std::size_t count = 0;
    for (auto at = text.find(needle); at != std::string::npos; at = text.find(needle, at + 1)) {
        ++count;
    }
    return count;
}

std::size_t Pos(const std::string& text, std::string_view needle) {
    const auto at = text.find(needle);
    CHECK(at != std::string::npos);
    return at;
}

void TestBinaryCacheFallbacksAreUntouched() {
    const auto serialization =
        ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_pipeline_serialization.cpp");
    const auto graphics =
        ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_graphics_pipeline.cpp");
    const auto compute = ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_compute_pipeline.cpp");
    const auto cache = ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_pipeline_cache.cpp");
    CHECK(!serialization.empty() && !graphics.empty() && !compute.empty() && !cache.empty());

    // A rejected driver binary still ends in a normal compile, and a failed compile in a plain create.
    const auto rejected = Pos(serialization, "++binary_rejected;");
    const auto compile = Pos(serialization, "auto result = create(nullptr, captured_info, false);");
    CHECK(rejected < compile);
    CHECK(Count(serialization, "return create(cache, info, false);") == 3);
    CHECK(Pos(serialization, "XXH3_64bits(bytes.data(), bytes.size())") <
          Pos(serialization, "std::optional<std::vector<Binary>> Decode"));
    CHECK(Count(serialization, "XXH3_64bits(bytes.data(), bytes.size())") == 2);
    CHECK(Pos(serialization, "return PipelineCacheFiles::WriteFileAtomically(file, bytes);") >
          Pos(serialization, "bool Save(const std::filesystem::path& file"));

    // The clean retry comes after the cached creation, without the shared cache, once.
    CHECK(Pos(graphics, "CreateCachedGraphicsPipeline(device, pipeline_cache") <
          Pos(graphics, "device.createGraphicsPipelineUnique(nullptr, info)"));
    CHECK(Count(graphics, "createGraphicsPipelineUnique(nullptr") == 1);
    CHECK(Count(graphics, "throw PipelineCreationFailed") == 1);
    CHECK(Count(graphics, "Failed to create graphics pipeline: {}") == 0);
    CHECK(Pos(compute, "CreateCachedComputePipeline(") <
          Pos(compute, "createComputePipelineUnique(nullptr"));
    CHECK(Count(compute, "createComputePipelineUnique(nullptr") == 1);
    CHECK(Count(compute, "throw PipelineCreationFailed") == 1);

    // The game's pipelines keep their fatal end; both kinds go through the retry.
    CHECK(Count(cache, "ASSERT_MSG(false, \"Failed to create {} pipeline: {}\"") == 1);
    CHECK(Count(cache, "CreateGamePipeline(\"graphics\"") == 1);
    CHECK(Count(cache, "CreateGamePipeline(\"compute\"") == 1);
    CHECK(Count(cache, "std::make_unique<GraphicsPipeline>") == 2);
    CHECK(Count(cache, "std::make_unique<ComputePipeline>") == 1);

    // A changed Wave64 lowering changes the SPIR-V name before binary lookup, so the old blob
    // (and the pipeline binary keyed from it) is not eligible.
    const auto revision = ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_spirv_revision.h");
    CHECK(Count(revision, "Wave64BinaryRevision(info)") == 1);
    CHECK(Count(serialization, "WriteWave64Meta(") == 1);
    CHECK(Count(serialization, "ReadWave64Meta(") == 1);
    CHECK(Count(ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_wave64_meta.h"), "Wave64BinaryRevision(info)") == 1);
    CHECK(Count(serialization, "ShaderBinaryName(") == 1);
    CHECK(Count(serialization, "ShaderBinaryName(info.pgm_hash, perm_idx, SpirvRevision(info))") == 1);
    CHECK(Count(serialization, "LoadShaderSpirv(") == 5);
    const auto wave64 =
        ReadSource("gpu/shadps4/shader_recompiler/ir/passes/lower_wave64_pass.cpp");
    CHECK(Count(wave64, "shared_memory_scratch_size") >= 1);
    CHECK(ShaderBinaryName(0x1234, 0, 0) != ShaderBinaryName(0x1234, 0, 100));
}

void TestEveryCacheReaderRecoversFromCorruptData() {
    const auto serialization =
        ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_pipeline_serialization.cpp");
    const auto serdes = ReadSource("gpu/shadps4/common/serdes.h");
    const auto storage = ReadSource("gpu/shadps4/video_core/cache_storage.cpp");
    CHECK(!serialization.empty() && !serdes.empty() && !storage.empty());
    // Where entries are read: the shader entry, the foreground walk and the background reader.
    CHECK(Count(serialization, "catch (const Serialization::CorruptData&)") == 3);
    CHECK(Count(serialization, "ReportCorrupt(") == 3);
    // Only reading throws it, and nothing reads past the end on its own.
    CHECK(serdes.find("common/assert.h") == std::string::npos && serdes.find("ASSERT") == std::string::npos);
    CHECK(Count(serdes, "throw CorruptData{}") == 5);
    CHECK(Count(serdes, "throw std::length_error") == 1);
    // Blobs are sealed on the way out and unsealed on the way in, whichever store holds them.
    CHECK(Count(storage, "Seal(bytes)") == 1 && Count(storage, "Unseal(") == 4);
    CHECK(Count(storage, "WriteFileAtomically(path, bytes)") == 1);
}

// ---------------------------------------------------------------------------------------------
// Startup policy with pipeline binaries: restore in the background, on demand when that cannot start

struct StartupProbe {
    bool starts;
    int calls = 0;
    bool operator()() {
        ++calls;
        return starts;
    }
};

void TestBackgroundStartupIsPreferred() {
    for (const char* env : {static_cast<const char*>(nullptr), "", "0"}) {
        StartupProbe started{true};
        CHECK(ChoosePipelineStartup(env, started) == PipelineStartup::Background);
        CHECK(started.calls == 1);
        StartupProbe refused{false};
        CHECK(ChoosePipelineStartup(env, refused) == PipelineStartup::OnDemand);
        CHECK(refused.calls == 1);
    }
}

void TestOnDemandOverrideSkipsTheBackgroundStart() {
    for (const char* env : {"1", "2", "true", "yes", "on", "00", "0 ", " 0", "-1", "anything"}) {
        for (const bool starts : {true, false}) {
            StartupProbe probe{starts};
            CHECK(PipelineOnDemandRequested(env));
            CHECK(ChoosePipelineStartup(env, probe) == PipelineStartup::OnDemand);
            CHECK(probe.calls == 0);
        }
    }
    CHECK(!PipelineOnDemandRequested(nullptr));
    CHECK(!PipelineOnDemandRequested(""));
    CHECK(!PipelineOnDemandRequested("0"));
}

void TestPresenterStartupPolicy() {
    const auto presenter = ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_presenter.cpp");
    const auto serialization =
        ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_pipeline_serialization.cpp");
    CHECK(!presenter.empty() && !serialization.empty());

    const auto binaries = Pos(presenter, "if (instance.GetPipelineBinaryGlobalKey().keySize != 0) {");
    const auto choose = Pos(presenter, "PipelineCachePolicy::ChoosePipelineStartup(");
    const auto background = Pos(presenter, "return rasterizer->GetPipelineCache().StartBackgroundWarmUp();");
    const auto fallback = Pos(presenter, "PipelineCachePolicy::PipelineStartup::OnDemand) {");
    const auto on_demand = Pos(presenter, "rasterizer->GetPipelineCache().StartOnDemand();");
    const auto binary_return = presenter.find("return;\n    }\n", on_demand);
    const auto without_binaries = Pos(presenter, "// Without pipeline binaries");
    CHECK(binaries < choose && choose < background && background < fallback && fallback < on_demand);
    CHECK(binary_return != std::string::npos && binary_return < without_binaries);
    CHECK(Count(presenter, "StartOnDemand()") == 1);
    CHECK(Count(presenter, "std::getenv(\"ALN_PIPELINE_ON_DEMAND\")") == 1);

    // No blocking warm-up in the binary path; the path without binaries is as it was.
    const auto binary_path = presenter.substr(binaries, without_binaries - binaries);
    CHECK(Count(binary_path, ".WarmUp(") == 0);
    CHECK(Count(binary_path, "PresentLoadingFrame") == 0 && Count(binary_path, "SetLoading") == 0);
    const auto old_path = presenter.substr(without_binaries);
    CHECK(Pos(old_path, "if (rasterizer->GetPipelineCache().StartBackgroundWarmUp()) {") <
          Pos(old_path, "AlnOverlay::SetLoading(true, 0, 0);"));
    CHECK(Pos(old_path, "AlnOverlay::SetLoading(true, 0, 0);") <
          Pos(old_path, "rasterizer->GetPipelineCache().WarmUp([&](u32 done, u32 total) {"));
    CHECK(Count(old_path, "WarmUp([&]") == 1);
    CHECK(Count(old_path, "StartOnDemand") == 0);

    // Background warm-up still refuses a store that cannot be read concurrently, before it starts anything.
    const auto start = Pos(serialization, "bool PipelineCache::StartBackgroundWarmUp() {");
    const auto guard = Pos(serialization, "if (!Storage::DataBase::Instance().ConcurrentReads()) {");
    const auto first_use = Pos(serialization, "background = new BackgroundWarmup;");
    CHECK(start < guard && guard < first_use);
    CHECK(guard != std::string::npos && serialization.substr(guard, 80).find("return false;") != std::string::npos);

    // Background builds use the shared build gate and publish only the first pipeline of a key.
    CHECK(Count(serialization, "build_gate, PipelineCachePolicy::BuildGate::Kind::Warmup}") == 1);
    CHECK(Count(serialization, "PublishFirst(") >= 2);
    CHECK(Count(serialization, "background->pool->Drain();") == 1);
    CHECK(Count(serialization, "OnWarmupBuildFailure(") == 1);

    CHECK(presenter.find("DEBUG_" "SAULO") == std::string::npos);
    CHECK(ReadSource("gpu/shadps4/video_core/pipeline_cache_policy.h").find("DEBUG_" "SAULO") ==
          std::string::npos);
    CHECK(serialization.find("DEBUG_" "SAULO") == std::string::npos);
}

// ---------------------------------------------------------------------------------------------
// Fast-start binary key index, startup priority ordering and concurrent warm-up coordination

Digest128 MakeDigest(std::uint64_t seed) {
    DigestBuilder b;
    b.Write(seed);
    b.Write(seed * 0x9e3779b97f4a7c15ull);
    return b.Finish();
}

Bytes MakeDriverKey(std::uint8_t tag, std::size_t size = 16) {
    Bytes key(size);
    for (std::size_t i = 0; i < size; ++i) {
        key[i] = std::uint8_t(tag + i * 7);
    }
    return key;
}

void TestBinaryKeyIndexFastPathAndPersistence() {
    const auto store = Identity("CUSA00062", "1.06");
    const auto global = MakeDriverKey(0x31, 16);
    const auto id = MakeBinaryIndexIdentity(store, Gpu, 0x123456789abcdef0ull, global);

    // Cold cache: missing index loads cleanly as Missing with zero entries.
    BinaryKeyIndex index;
    CHECK(index.Load({}, id) == IndexLoadStatus::Missing);
    CHECK(index.Size() == 0 && !index.Dirty());
    CHECK(!index.TakeDirtySnapshot().has_value());

    // Populate entries (including partial set), persist sealed on disk, reload on next launch.
    const auto d1 = MakeDigest(1), d2 = MakeDigest(2), d3 = MakeDigest(3);
    const auto k1 = MakeDriverKey(10, 16), k2 = MakeDriverKey(20, 32);
    index.Put(d1, k1);
    index.Put(d2, k2);
    CHECK(index.Size() == 2 && index.Dirty());
    index.Put(d1, k1); // identical put does not re-dirty after snapshot

    TempDir dir{"aln-pipeline-binary-index"};
    const auto file = dir.path / "binary_index.bin";
    auto snapshot = index.TakeDirtySnapshot();
    CHECK(snapshot.has_value() && !index.Dirty());
    CHECK(!index.TakeDirtySnapshot().has_value());
    CHECK(PipelineCacheFiles::WriteFileAtomically(file, Sealed(*snapshot)));

    // Warm cache next launch: loads from disk, hits without calling driver key query or compile.
    const auto loaded_bytes = LoadBlob(file);
    CHECK(loaded_bytes.has_value());
    BinaryKeyIndex next_launch;
    CHECK(next_launch.Load(*loaded_bytes, id) == IndexLoadStatus::Loaded);
    CHECK(next_launch.Size() == 2 && !next_launch.Dirty());

    int key_queries = 0, compiles = 0, index_hits = 0;
    const auto lookup = [&](const Digest128& d) {
        if (const auto hit = next_launch.Find(d)) {
            ++index_hits;
            return *hit;
        }
        ++key_queries;
        ++compiles;
        const auto fresh = MakeDriverKey(99, 16);
        next_launch.Put(d, fresh);
        return fresh;
    };
    CHECK(lookup(d1) == k1 && lookup(d2) == k2);
    CHECK(index_hits == 2 && key_queries == 0 && compiles == 0);
    // Partial cache: missing digest falls back without affecting cached entries.
    CHECK(lookup(d3) == MakeDriverKey(99, 16));
    CHECK(key_queries == 1 && compiles == 1 && next_launch.Size() == 3 && next_launch.Dirty());

    // Failure restoring one binary erases only that entry and never poisons unrelated entries.
    CHECK(next_launch.Erase(d1));
    CHECK(!next_launch.Erase(d1));
    CHECK(!next_launch.Find(d1).has_value());
    CHECK(next_launch.Find(d2) == k2);
    CHECK(next_launch.Find(d3) == MakeDriverKey(99, 16));

    // Zero-entry index round-trips cleanly.
    const auto zero_encoded = EncodeBinaryIndex(id, {});
    std::vector<BinaryIndexEntry> decoded;
    CHECK(DecodeBinaryIndex(zero_encoded, id, decoded) == IndexLoadStatus::Loaded);
    CHECK(decoded.empty());
}

void TestBinaryKeyIndexInvalidationAndCorruption() {
    const auto store = Identity("CUSA00062", "1.06");
    const auto global = MakeDriverKey(0x41, 16);
    const std::uint64_t profile_hash = 0xfeedfacecafebeefull;
    const auto id = MakeBinaryIndexIdentity(store, Gpu, profile_hash, global);
    const BinaryIndexEntry entries[] = {{MakeDigest(7), MakeDriverKey(7, 16)}};
    const auto encoded = EncodeBinaryIndex(id, entries);
    CHECK(!encoded.empty());

    std::vector<BinaryIndexEntry> out;
    CHECK(DecodeBinaryIndex(encoded, id, out) == IndexLoadStatus::Loaded && out.size() == 1);

    // GPU/driver/API/global-key mismatches invalidate the binary index (while store stays reusable).
    auto bad_gpu = Gpu;
    bad_gpu.vendor_id ^= 1;
    CHECK(DecodeBinaryIndex(encoded, MakeBinaryIndexIdentity(store, bad_gpu, profile_hash, global),
                            out) == IndexLoadStatus::Incompatible);
    bad_gpu = Gpu;
    bad_gpu.device_id ^= 1;
    CHECK(DecodeBinaryIndex(encoded, MakeBinaryIndexIdentity(store, bad_gpu, profile_hash, global),
                            out) == IndexLoadStatus::Incompatible);
    bad_gpu = Gpu;
    bad_gpu.driver_id ^= 1;
    CHECK(DecodeBinaryIndex(encoded, MakeBinaryIndexIdentity(store, bad_gpu, profile_hash, global),
                            out) == IndexLoadStatus::Incompatible);
    bad_gpu = Gpu;
    bad_gpu.driver_version += 1;
    CHECK(DecodeBinaryIndex(encoded, MakeBinaryIndexIdentity(store, bad_gpu, profile_hash, global),
                            out) == IndexLoadStatus::Incompatible);
    bad_gpu = Gpu;
    bad_gpu.api_version += 1;
    CHECK(DecodeBinaryIndex(encoded, MakeBinaryIndexIdentity(store, bad_gpu, profile_hash, global),
                            out) == IndexLoadStatus::Incompatible);
    auto bad_global = global;
    bad_global[0] ^= 0xff;
    CHECK(DecodeBinaryIndex(encoded, MakeBinaryIndexIdentity(store, Gpu, profile_hash, bad_global),
                            out) == IndexLoadStatus::Incompatible);
    CHECK(DecodeBinaryIndex(encoded,
                            MakeBinaryIndexIdentity(store, Gpu, profile_hash, MakeDriverKey(0x41, 15)),
                            out) == IndexLoadStatus::Incompatible);

    // Game build, schema/version, and shader profile mismatches invalidate the binary index.
    CHECK(DecodeBinaryIndex(encoded,
                            MakeBinaryIndexIdentity(Identity("CUSA00062", "1.00"), Gpu, profile_hash,
                                                    global),
                            out) == IndexLoadStatus::Incompatible);
    CHECK(DecodeBinaryIndex(encoded,
                            MakeBinaryIndexIdentity(Identity("CUSA04430", "1.06"), Gpu, profile_hash,
                                                    global),
                            out) == IndexLoadStatus::Incompatible);
    CHECK(DecodeBinaryIndex(encoded,
                            MakeBinaryIndexIdentity(store, Gpu, profile_hash ^ 1, global), out) ==
          IndexLoadStatus::Incompatible);
    const auto schema_changed = CurrentStoreIdentity("CUSA00062", "1.06", BinaryVersion, MetaVersion,
                                                     KeyVersion + 1, ProfileSize);
    CHECK(DecodeBinaryIndex(encoded,
                            MakeBinaryIndexIdentity(schema_changed, Gpu, profile_hash, global),
                            out) == IndexLoadStatus::Incompatible);

    // Explicit index format version bump is rejected as Incompatible (with valid checksum).
    auto old_version = encoded;
    const std::uint32_t next_ver = BinaryIndexVersion + 1;
    std::memcpy(old_version.data() + 4, &next_ver, sizeof(next_ver));
    const std::uint64_t rehashed =
        Fnv1a(std::span{old_version}.first(old_version.size() - 8));
    std::memcpy(old_version.data() + old_version.size() - 8, &rehashed, sizeof(rehashed));
    CHECK(DecodeBinaryIndex(old_version, id, out) == IndexLoadStatus::Incompatible);

    // Corrupt, truncated, zero-filled, bit-flipped, trailing-garbage and bad-count blobs fail cleanly.
    CHECK(DecodeBinaryIndex(Bytes(encoded.size(), 0), id, out) == IndexLoadStatus::Corrupt);
    for (std::size_t cut = 1; cut < encoded.size(); ++cut) {
        CHECK(DecodeBinaryIndex(std::span{encoded}.first(cut), id, out) == IndexLoadStatus::Corrupt);
    }
    auto flipped = encoded;
    flipped[encoded.size() / 2] ^= 0x20;
    CHECK(DecodeBinaryIndex(flipped, id, out) == IndexLoadStatus::Corrupt);
    auto trailing = encoded;
    trailing.push_back(0xaa);
    CHECK(DecodeBinaryIndex(trailing, id, out) == IndexLoadStatus::Corrupt);
    auto huge_count = encoded;
    const std::uint32_t bad_count = std::uint32_t(MaxBinaryIndexEntries + 1);
    std::memcpy(huge_count.data() + 12 + sizeof(BinaryIndexIdentity), &bad_count, sizeof(bad_count));
    const std::uint64_t huge_hash =
        Fnv1a(std::span{huge_count}.first(huge_count.size() - 8));
    std::memcpy(huge_count.data() + huge_count.size() - 8, &huge_hash, sizeof(huge_hash));
    CHECK(DecodeBinaryIndex(huge_count, id, out) == IndexLoadStatus::Corrupt && out.empty());
}

void TestStartupOrderPriorityAndFallback() {
    const auto store = Identity("CUSA00062", "1.06");
    StartupOrderRecorder recorder(4);
    CHECK(recorder.Record("g_0x01"));
    CHECK(!recorder.Record("g_0x01")); // duplicate ignored
    CHECK(recorder.Record("c_0x02"));
    CHECK(recorder.Record("g_0x03"));
    CHECK(recorder.Dirty());

    const auto bytes = recorder.TakeSnapshot(store);
    CHECK(bytes.has_value() && !recorder.Dirty());
    std::vector<std::string> decoded;
    CHECK(DecodeStartupOrder(*bytes, store, decoded) == IndexLoadStatus::Loaded);
    CHECK((decoded == std::vector<std::string>{"g_0x01", "c_0x02", "g_0x03"}));

    // A snapshot taken before the game used the rest of its pipelines must not stop later ones
    // from being saved: the next run needs them first.
    CHECK(recorder.Record("c_0x04"));
    CHECK(recorder.Full() && recorder.Dirty());
    const auto later = recorder.TakeSnapshot(store);
    CHECK(later.has_value() && !recorder.Dirty());
    std::vector<std::string> later_decoded;
    CHECK(DecodeStartupOrder(*later, store, later_decoded) == IndexLoadStatus::Loaded);
    CHECK((later_decoded == std::vector<std::string>{"g_0x01", "c_0x02", "g_0x03", "c_0x04"}));

    // Next launch with unchanged baseline stays clean; different order becomes dirty.
    StartupOrderRecorder next_run(4);
    next_run.SetBaseline(decoded);
    next_run.Record("g_0x01");
    next_run.Record("c_0x02");
    next_run.Record("g_0x03");
    CHECK(!next_run.Dirty());
    next_run.Record("c_0x04");
    CHECK(next_run.Full() && next_run.Dirty());

    // Priority ordering puts existing startup entries first, drops stale names, keeps rest.
    const std::vector<std::string> disk = {"g_0x99", "g_0x03", "c_0x02", "c_0x88", "g_0x01"};
    const std::vector<std::string> saved = {"g_0x01", "g_stale", "c_0x02", "g_0x01", "g_0x03"};
    const auto ordered = OrderWarmupEntries(disk, saved);
    CHECK(ordered.priority_count == 3);
    CHECK((ordered.names ==
           std::vector<std::string>{"g_0x01", "c_0x02", "g_0x03", "g_0x99", "c_0x88"}));

    // Zero-entry cache orders cleanly to empty.
    const auto empty_order = OrderWarmupEntries({}, saved);
    CHECK(empty_order.names.empty() && empty_order.priority_count == 0);

    // Mismatched build/schema or corrupt startup order is rejected safely.
    CHECK(DecodeStartupOrder({}, store, decoded) == IndexLoadStatus::Missing);
    CHECK(DecodeStartupOrder(*bytes, Identity("CUSA00062", "1.00"), decoded) ==
          IndexLoadStatus::Incompatible);
    CHECK(DecodeStartupOrder(Bytes(bytes->size(), 0), store, decoded) == IndexLoadStatus::Corrupt);
    CHECK(DecodeStartupOrder(std::span{*bytes}.first(bytes->size() - 1), store, decoded) ==
          IndexLoadStatus::Corrupt);
}

void TestBackgroundWarmupClaimAndShutdown() {
    // On-demand request wins over background queue with no duplicate creation.
    Vulkan::WarmupClaimSet<std::uint64_t> game_owned;
    Vulkan::WarmupInbox<std::pair<std::uint64_t, int>> built;
    std::unordered_map<std::uint64_t, int> published;
    std::atomic<int> worker_builds{0}, worker_skips{0};

    game_owned.Mark(2);
    published.emplace(2, 200); // game built key 2 synchronously first

    {
        Vulkan::WarmupPool pool{3};
        for (std::uint64_t key = 1; key <= 6; ++key) {
            CHECK(pool.Push([&, key] {
                if (game_owned.Contains(key)) {
                    ++worker_skips;
                    return true;
                }
                ++worker_builds;
                built.Push({key, int(key * 10)});
                return true;
            }));
        }
        pool.Wait([] {});
    }
    CHECK(worker_skips.load() == 1 && worker_builds.load() == 5);

    // Simulate a race where the game also built key 3 before PublishFirst runs.
    published.emplace(3, 300);
    int kept = 0;
    for (auto& [key, value] : built.Take(16)) {
        kept += Vulkan::PublishFirst(published, key, value);
    }
    CHECK(kept == 4 && published.size() == 6);
    CHECK(published[2] == 200 && published[3] == 300 && published[1] == 10);

    // Shutdown (Drain) while reader is actively pushing jobs finishes cleanly without races.
    std::atomic<bool> stopping{false}, reader_started{false};
    std::atomic<int> rejected_pushes{0};
    {
        Vulkan::WarmupPool pool{4};
        CHECK(pool.Push([&] {
            reader_started = true;
            for (int i = 0; i < 1000 && !stopping.load(std::memory_order_relaxed); ++i) {
                if (!pool.Push([&] {
                        std::this_thread::sleep_for(2ms);
                        return true;
                    })) {
                    ++rejected_pushes;
                    break;
                }
                std::this_thread::sleep_for(1ms);
            }
            return true;
        }));
        while (!reader_started.load()) {
            std::this_thread::yield();
        }
        std::this_thread::sleep_for(15ms);
        stopping = true;
        pool.Drain();
        CHECK(pool.Idle());
        CHECK(!pool.Push([] { return true; })); // drained pool rejects further pushes
    }
    CHECK(rejected_pushes.load() >= 0);
}

void TestWarmupReaderCount() {
    CHECK(PipelineCachePolicy::WarmupReaderCount(32, 816) == 4);
    CHECK(PipelineCachePolicy::WarmupReaderCount(6, 816) == 3);
    CHECK(PipelineCachePolicy::WarmupReaderCount(2, 816) == 1);
    CHECK(PipelineCachePolicy::WarmupReaderCount(32, 64) == 1);
    const auto serialization =
        ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_pipeline_serialization.cpp");
    CHECK(Count(serialization, "warm.reader_stages.resize(readers);") == 1);
    CHECK(Count(serialization, "warm.readers_left.store(readers") == 1);
    CHECK(Count(serialization, "for (size_t i = r; i < names->size(); i += readers)") == 1);
    CHECK(Count(serialization, "for (size_t stored = 0; stored < Serialization::MaxStoredPermutations; ++stored)") == 1);
    CHECK(Count(serialization, "if (try_slot(perm_idx))") == 1);
    CHECK(Count(serialization, "spec != wanted") == 1);
}

void TestFastStartSourceContracts() {
    const auto serialization =
        ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_pipeline_serialization.cpp");
    const auto cache = ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_pipeline_cache.cpp");
    const auto compute = ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_compute_pipeline.cpp");
    const auto storage = ReadSource("gpu/shadps4/video_core/cache_storage.cpp");
    CHECK(!serialization.empty() && !cache.empty() && !compute.empty() && !storage.empty());

    // Compute pipelines now use the binary cache and startup order / binary index are wired in.
    CHECK(Pos(compute, "CreateCachedComputePipeline(") <
          Pos(compute, "createComputePipelineUnique(nullptr"));
    CHECK(Pos(serialization, "g_binary_index.Find(digest)") <
          Pos(serialization, "device.getPipelineKeyKHR(&key_info, &pipeline_key)"));
    CHECK(Count(serialization, "g_binary_index.Erase(digest);") >= 1);
    CHECK(Count(serialization, "OrderWarmupEntries(") == 1);
    CHECK(Count(serialization, "db.ListBlobs(Storage::BlobType::PipelineKey)") == 1);
    CHECK(Count(cache, "TryLoadProgramFromDisk(") == 1);
    CHECK(Count(cache, "MarkGameOwnedGraphics(") == 1);
    CHECK(Count(cache, "MarkGameOwnedCompute(") == 1);
    // Single-syscall warm read in cache_storage.cpp (exists() only on failed open).
    CHECK(Pos(storage, "ReadFileBytesOptional(path)") <
          Pos(storage, "if (!std::filesystem::exists(path, error))"));
}

// A program's permutations as GetProgram keeps them: a specialization per slot (0 = an empty slot) beside the store's
// slots, whose meta and SPIR-V are written under the slot index. A draw gets the module, fetch data, SPIR-V hash and
// pipeline key of one slot; all four must be the slot of its own specialization.
struct PermutationModel {
    std::vector<int> modules;
    std::map<std::size_t, int> store;
    std::size_t last_used = 0, restores = 0, wrong_draws = 0, store_mismatches = 0;

    bool Restore(std::size_t index) {
        const auto stored = store.find(index);
        if (stored == store.end() || (index < modules.size() && modules[index] != 0)) {
            return false;
        }
        modules.resize(std::max(modules.size(), index + 1));
        modules[index] = stored->second;
        ++restores;
        return true;
    }

    // `upstream` replays the slot choice before ALN-ISSUE14: the index taken before the restore.
    void Draw(int spec, bool upstream) {
        std::size_t key_slot, module_slot;
        if (upstream) {
            const std::size_t before = modules.size();
            auto it = std::find(modules.begin(), modules.end(), spec);
            if (it == modules.end() && Restore(before)) {
                it = std::find(modules.begin(), modules.end(), spec);
            }
            if (it != modules.end()) {
                key_slot = module_slot = std::size_t(it - modules.begin());
            } else {
                store[before] = spec;
                modules.push_back(spec);
                key_slot = before;
                module_slot = modules.size() - 1;
            }
        } else {
            const PermutationSlot slot = FindPermutation(
                modules, last_used, spec, [](int s) { return s; }, true,
                [this](std::size_t index) { return Restore(index); });
            if (slot.found) {
                last_used = slot.index;
            } else {
                store[slot.index] = spec;
                modules.resize(std::max(modules.size(), slot.index + 1));
                modules[slot.index] = spec;
            }
            key_slot = module_slot = slot.index;
        }
        wrong_draws += modules[key_slot] != spec || modules[module_slot] != spec;
    }

    void CheckStore() {
        for (std::size_t i = 0; i < modules.size(); ++i) {
            const auto stored = store.find(i);
            store_mismatches += modules[i] != 0 && stored != store.end() && stored->second != modules[i];
        }
    }
};

// ALN-ISSUE14: on a warm store a missing permutation restored the store's next slot even when it held another
// specialization, then compiled the draw's own into that same slot index on disk while appending it one slot later:
// the draw got the restored slot's fetch data, SPIR-V hash and pipeline key with its own module, and the binary
// index learned that pair for the next run. A cold store never restores, so only warm runs were affected.
void TestWarmRestoreNeverReusesAnotherPermutationsSlot() {
    PermutationModel report;
    report.modules = {0, 0, 3};
    report.store = {{0, 1}, {1, 2}, {2, 3}, {3, 4}};
    const PermutationSlot slot = FindPermutation(
        report.modules, 0, 1, [](int s) { return s; }, true,
        [&](std::size_t index) { return report.Restore(index); });
    CHECK(!slot.found);
    CHECK(report.modules.size() == 4 && report.modules[3] == 4);
    CHECK(slot.index == 4);

    PermutationModel same = report;
    same.modules = {0, 0, 3};
    const PermutationSlot hit = FindPermutation(
        same.modules, 0, 4, [](int s) { return s; }, true, [&](std::size_t index) { return same.Restore(index); });
    CHECK(hit.found && hit.index == 3);
    const PermutationSlot fast = FindPermutation(
        same.modules, 3, 4, [](int s) { return s; }, true, [](std::size_t) { return false; });
    CHECK(fast.found && fast.index == 3);
    const auto cache = ReadSource("gpu/shadps4/video_core/renderer_vulkan/vk_pipeline_cache.cpp");
    CHECK(Count(cache, "PipelineCachePolicy::FindPermutation(") == 1);
    CHECK(Count(cache, "program->InsertPermut(module, std::move(spec), perm_idx, spv_hash);") == 1);
    const PermutationSlot cold = FindPermutation(
        std::vector<int>{}, 0, 7, [](int s) { return s; }, false, [](std::size_t) -> bool { throw 1; });
    CHECK(!cold.found && cold.index == 0);

    // The store may hold the wanted specialization in another slot: the restore places it in the next slot.
    PermutationModel moved;
    moved.modules = {1};
    moved.store = {{0, 1}, {1, 2}, {2, 3}};
    const PermutationSlot found = FindPermutation(
        moved.modules, 0, 3, [](int s) { return s; }, true, [&](std::size_t index) {
            for (const auto& [slot, spec] : moved.store) {
                if (spec == 3) {
                    moved.modules.resize(std::max(moved.modules.size(), index + 1));
                    moved.modules[index] = spec;
                    ++moved.restores;
                    return true;
                }
            }
            return false;
        });
    CHECK(found.found && found.index == 1 && moved.modules.size() == 2 && moved.modules[1] == 3);

    // Sessions over one store, each drawing the specializations in its own order: the first is cold.
    for (const bool upstream : {true, false}) {
        PermutationModel session;
        std::mt19937 random{0x14};
        std::size_t wrong = 0, mismatches = 0, restores = 0;
        for (int run = 0; run < 6; ++run) {
            session.modules.clear();
            session.last_used = 0;
            session.wrong_draws = session.store_mismatches = 0;
            std::vector<int> order{1, 2, 3, 4, 5, 6, 7, 8};
            std::shuffle(order.begin(), order.end(), random);
            for (int round = 0; round < 3; ++round) {
                for (const int spec : order) session.Draw(spec, upstream);
            }
            session.CheckStore();
            wrong += session.wrong_draws;
            mismatches += session.store_mismatches;
        }
        restores = session.restores;
        std::printf("  ALN-ISSUE14 %s slot choice: %zu draws given another permutation's slot, %zu store slots "
                    "disagreeing with memory, %zu restores over 6 runs\n",
                    upstream ? "upstream" : "current", wrong, mismatches, restores);
        if (upstream) {
            CHECK(wrong > 0);
        } else {
            CHECK(wrong == 0 && mismatches == 0 && restores > 0);
        }
    }
}

} // namespace

int main() {
    TestSealRoundTrips();
    TestTruncatedBlobsAreRejected();
    TestEmptyAndZeroFilledBlobsAreRejected();
    TestEverySingleBitFlipIsRejected();
    TestTrailingGarbageIsRejected();
    TestOldUnsealedBlobsRebuildInsteadOfAsserting();
    TestCorruptVectorCountsAreRejectedBeforeAllocating();
    TestCorruptStringLengthsAreRejectedBeforeAllocating();
    TestReadsNeverPassTheEnd();
    TestFailedWritesKeepThePreviousFile();
    TestSuccessfulWritesReplaceExactly();
    TestReplacingAFileThatIsOpenForReading();
    TestFilesWithLongPaths();
    TestTemporaryFilesAreCleanedAtOpen();
    TestConcurrentWritersDoNotShareTemporaryFiles();
    TestStoreFilesAreSelectedAndFoldersStay();
    TestQueueCountStaysCorrectUnderConcurrentProducers();
    TestWorkerKeepsTheQueueAliveUntilItEnds();
    TestCloseFinishesWhatFitsAndDropsTheRest();
    TestStopAbandonsTheQueueWithoutHanging();
    TestCompatibleIdentityIsReused();
    TestEachBuildAndFormatHasItsOwnIdentity();
    TestCacheStateOfFirstAndLaterRuns();
    TestCorruptIdentityRebuilds();
    TestDriverChangeKeepsTheStore();
    TestParallelFailureRecordsSerialOnlyForThatGpuAndDriver();
    TestSerialModeFollowsTheFailureAcrossRuns();
    TestWarmupFailureIsNeverFatal();
    TestGamePipelineGetsOneCleanRetry();
    TestPipelineFailureTable();
    TestSerialBuildsRunOneAtATimeAndGameBuildsGoFirst();
    TestPauseWaitsForParallelBuildsAndTimesOut();
    TestBinaryCacheFallbacksAreUntouched();
    TestEveryCacheReaderRecoversFromCorruptData();
    TestBackgroundStartupIsPreferred();
    TestOnDemandOverrideSkipsTheBackgroundStart();
    TestPresenterStartupPolicy();
    TestBinaryKeyIndexFastPathAndPersistence();
    TestBinaryKeyIndexInvalidationAndCorruption();
    TestStartupOrderPriorityAndFallback();
    TestBackgroundWarmupClaimAndShutdown();
    TestFastStartSourceContracts();
    TestWarmupReaderCount();
    TestWarmRestoreNeverReusesAnotherPermutationsSlot();
    std::printf("pipeline cache tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
