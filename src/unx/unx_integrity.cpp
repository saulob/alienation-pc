#include "unx/unx_integrity.h"

#include <zlib.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>

#include "net/crypto.h"
#include "net/json.h"
#include "net/online_version.h"

namespace aln::unx {
namespace {

constexpr uint32_t kSlotsKey = 0x550f0246;    // the root's array of ten character slots
constexpr uint32_t kCharacterId = 0xecad18b7; // a slot's id string
constexpr size_t kMaxPayload = 8u << 20;
constexpr int kMaxDepth = 24;
constexpr int kStoreVersion = 1;
// Before the id of a recovered character, as one more of the characters: version 0.3.0 writes those back and drops anything
// else, so a mark beside this entry is newer than the recovery, and a copy of the record from before it has no such entry.
constexpr std::string_view kRecovered = "recovered ";

struct Cursor {
    const uint8_t* data;
    size_t size;
    size_t pos;
    bool ok = true;
    int bad_tag = -1;
    size_t bad_at = 0;

    bool Need(size_t n) {
        if (n > size - pos) ok = false;
        return ok;
    }
    uint32_t U32() {
        if (!Need(4)) return 0;
        const uint32_t v = uint32_t(data[pos]) | uint32_t(data[pos + 1]) << 8 | uint32_t(data[pos + 2]) << 16 |
                           uint32_t(data[pos + 3]) << 24;
        pos += 4;
        return v;
    }
    uint16_t U16() {
        if (!Need(2)) return 0;
        const uint16_t v = uint16_t(data[pos] | data[pos + 1] << 8);
        pos += 2;
        return v;
    }
};

struct Slot {
    std::string id;
    size_t begin = 0, end = 0;
};

// Walks one tagged value of the game's save format; a string's text is kept when `text_out` is given.
void Skip(Cursor& c, int depth, std::string* text_out = nullptr) {
    if (depth > kMaxDepth || !c.Need(1)) return void(c.ok = false);
    const uint8_t tag = c.data[c.pos++];
    switch (tag) {
    case 0x01: return;
    case 0x02: if (c.Need(1)) ++c.pos; return;
    case 0x03:
    case 0x05: if (c.Need(4)) c.pos += 4; return;
    case 0x0a: if (c.Need(8)) c.pos += 8; return;
    case 0x0b: if (c.Need(12)) c.pos += 12; return;
    case 0x0c: if (c.Need(16)) c.pos += 16; return;
    case 0x0e: {
        const uint32_t n = c.U32();
        if (!c.ok || !c.Need(n)) return;
        if (text_out) text_out->assign(reinterpret_cast<const char*>(c.data + c.pos), n);
        c.pos += n;
        return;
    }
    case 0x10:
    case 0x11: { // two array tags; the second is the one the game writes for a mixed list such as {"core2", 0}
        const uint16_t n = c.U16();
        for (uint16_t i = 0; i < n && c.ok; ++i) Skip(c, depth + 1);
        return;
    }
    case 0x12: {
        const uint16_t n = c.U16();
        for (uint16_t i = 0; i < n && c.ok; ++i) {
            c.U32();
            Skip(c, depth + 1);
        }
        return;
    }
    default: c.ok = false, c.bad_tag = tag, c.bad_at = c.pos - 1; return;
    }
}

// One character slot: a table whose id string is read and whose bytes are kept as a whole.
bool ReadSlot(Cursor& c, Slot& slot) {
    slot.begin = c.pos;
    if (!c.Need(1)) return false;
    if (c.data[c.pos] != 0x12) {
        Skip(c, 1);
        slot.end = c.pos;
        return c.ok; // an unused slot is nil
    }
    ++c.pos;
    const uint16_t n = c.U16();
    for (uint16_t i = 0; i < n && c.ok; ++i) {
        const uint32_t key = c.U32();
        std::string text;
        Skip(c, 2, key == kCharacterId ? &text : nullptr);
        if (key == kCharacterId) slot.id = text;
    }
    slot.end = c.pos;
    return c.ok;
}

std::string hex_byte(int value) {
    char text[3];
    std::snprintf(text, sizeof(text), "%02x", value & 0xff);
    return text;
}

net::Json Members(const std::map<std::string, net::Json>& records) {
    net::Json object = net::Json::Object();
    for (const auto& [id, record] : records) object.set(id, record);
    return object;
}

// unx_integrity_history.json beside unx_integrity.json.
std::filesystem::path HistoryOf(const std::filesystem::path& record) {
    return record.parent_path() / (record.stem().string() + "_history.json");
}

bool WriteWhole(const std::filesystem::path& file, const std::string& text) {
    const std::filesystem::path temp = file.string() + ".tmp";
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        out << text;
        out.flush();
        if (!out) return void(out.close()), std::filesystem::remove(temp, ec), false;
    }
    std::filesystem::rename(temp, file, ec);
    if (!ec) return true;
    std::filesystem::remove(temp, ec);
    return false;
}

} // namespace

std::optional<std::vector<SaveCharacter>> parse_save(const uint8_t* data, size_t size, std::string* why) {
    std::string unused;
    std::string& reason = why ? *why : unused;
    auto fail = [&](const char* text) {
        reason = text;
        return std::nullopt;
    };
    if (!data || size < 22 || std::memcmp(data, "AYE!", 4) != 0) return fail("not a save file");
    Cursor header{data, size, 4};
    const uint32_t crc = header.U32(), header_size = header.U32(), payload = header.U32();
    if (header_size != 0x14 || payload < 2 || payload > kMaxPayload || size_t(payload) + 20 > size) return fail("unexpected header");
    const size_t end = 20 + size_t(payload);
    if (uint32_t(crc32(0, data + 8, uInt(end - 8))) != crc) return fail("checksum mismatch");

    Cursor c{data, end, 21}; // byte 20 is the root marker
    if (c.pos >= end || data[c.pos] != 0x12) return fail("unexpected root");
    ++c.pos;
    const uint16_t count = c.U16();
    std::vector<SaveCharacter> out;
    bool found = false;
    for (uint16_t i = 0; i < count && c.ok; ++i) {
        const uint32_t key = c.U32();
        if (key != kSlotsKey) {
            Skip(c, 1);
            continue;
        }
        if (!c.Need(3) || data[c.pos] != 0x10) return fail("unexpected character list");
        ++c.pos;
        const uint16_t slots = c.U16();
        for (uint16_t s = 0; s < slots && c.ok; ++s) {
            Slot slot;
            if (!ReadSlot(c, slot)) break;
            if (slot.id.empty()) continue;
            net::Digest digest = net::sha256(data + slot.begin, slot.end - slot.begin);
            out.push_back({slot.id, net::hex_encode(digest.data(), digest.size())});
        }
        found = true;
    }
    if (!c.ok) {
        reason = c.bad_tag >= 0 ? "unknown value tag 0x" + hex_byte(c.bad_tag) + " at byte " + std::to_string(c.bad_at) : "truncated value";
        return std::nullopt;
    }
    if (!found) return fail("no character list");
    if (c.pos != end) return fail("data after the character list");
    return out;
}

IntegrityStore::IntegrityStore(std::filesystem::path path) : path_(std::move(path)) {
    if (path_.empty()) return;
    read_history();
    read_record();
    // A known cheat counts whatever became of the record.
    bool restored = false;
    for (const auto& [id, record] : past_causes_) {
        flags_[id] |= kIntegrityCheat;
        restored |= causes_.emplace(id, record).second;
    }
    if (restored) save();
    else write_history();
}

void IntegrityStore::read_record() {
    std::error_code ec;
    if (!std::filesystem::exists(path_, ec)) return;
    std::ifstream in(path_, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    const auto json = net::Json::parse(text.str());
    if (!in || !json || !json->is_object() || json->operator[]("version").as_int() != kStoreVersion ||
        !json->operator[]("characters").is_object()) {
        writable_ = false; // never overwrite what this version cannot read
        return;
    }
    for (const auto& [id, value] : json->operator[]("characters").members()) {
        const int64_t flags = value.as_int(-1);
        if (flags < 0 || flags > 7) {
            writable_ = false;
            flags_.clear();
            return;
        }
        if (id.starts_with(kRecovered)) recovered_.insert(id.substr(kRecovered.size()));
        else flags_[id] = int(flags);
    }
    for (const auto& [id, record] : json->operator[]("marks").members()) {
        const auto known = flags_.find(id);
        if (record.is_object() && known != flags_.end() && (known->second & kIntegrityCheat)) causes_[id] = record;
    }
}

// What version 0.3.0 loses when it writes the record again: the causes.
void IntegrityStore::read_history() {
    std::ifstream in(HistoryOf(path_), std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    history_ = text.str();
    const auto json = net::Json::parse(history_);
    if (!json || !json->is_object()) return;
    for (const auto& [id, record] : json->operator[]("marks").members())
        if (record.is_object()) past_causes_[id] = record;
}

bool IntegrityStore::write_history() {
    for (const auto& [id, record] : causes_) past_causes_[id] = record;
    if (past_causes_.empty()) return true;
    net::Json root = net::Json::Object();
    root.set("version", kStoreVersion);
    root.set("marks", Members(past_causes_));
    const std::string text = root.dump();
    if (text == history_) return true;
    if (!WriteWhole(HistoryOf(path_), text)) return false;
    history_ = text;
    return true;
}

void IntegrityStore::save() {
    if (path_.empty()) return;
    unsaved_ = true;
    if (!writable_) return void(unsaved_ = !write_history());
    net::Json characters = net::Json::Object();
    for (const auto& [id, flags] : flags_) characters.set(id, flags);
    for (const std::string& id : recovered_) characters.set(std::string(kRecovered) + id, kIntegrityClean);
    net::Json root = net::Json::Object();
    root.set("version", kStoreVersion);
    root.set("characters", std::move(characters));
    if (!causes_.empty()) root.set("marks", Members(causes_));
    if (WriteWhole(path_, root.dump())) unsaved_ = !write_history();
}

void IntegrityStore::retry() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (unsaved_) save();
}

int IntegrityStore::flags(const std::string& character) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = flags_.find(character);
    return it == flags_.end() ? -1 : it->second;
}

size_t IntegrityStore::size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return flags_.size();
}

bool IntegrityStore::mark(const std::string& character, const std::string& cause) {
    const auto known = flags_.find(character);
    const bool marked = known != flags_.end() && (known->second & kIntegrityCheat);
    const auto kept = causes_.find(character);
    if (marked && kept != causes_.end() && kept->second["cause"].as_string() != kUnreadableSave) return false;
    net::Json record = net::Json::Object();
    record.set("by", kMarkRevision);
    record.set("version", net::port_version());
    record.set("cause", cause);
    record.set("was", known == flags_.end() || known->second == kIntegrityUnknown ? "unknown" : known->second == kIntegrityClean ? "verified" : "modified");
    causes_[character] = std::move(record);
    flags_[character] |= kIntegrityCheat;
    write_history(); // before the record: a cause that only the record has goes with the next run of version 0.3.0
    return true;
}

bool IntegrityStore::mark_cheat(const std::string& character, const std::string& cause) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto known = flags_.find(character);
    const bool fresh = known == flags_.end() || !(known->second & kIntegrityCheat);
    if (mark(character, cause)) save();
    return fresh;
}

std::string IntegrityStore::origin(const std::string& character) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto kept = causes_.find(character);
    if (kept == causes_.end()) return {};
    return kept->second["cause"].as_string() + ", version " + kept->second["version"].as_string();
}

std::string IntegrityStore::kind_of(const std::string& character) const {
    const auto known = flags_.find(character);
    if (known == flags_.end() || !(known->second & kIntegrityCheat)) return {};
    if (causes_.contains(character)) return kMarkCheat;
    return recovered_.contains(character) ? kMarkLate : kMarkLegacy;
}

std::string IntegrityStore::mark_kind(const std::string& character) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return kind_of(character);
}

bool IntegrityStore::recover(const std::string& character, bool verified) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (kind_of(character) == kMarkCheat) return false;
    const bool old_mark = kind_of(character) == kMarkLegacy;
    if (old_mark) {
        const int kept = flags_[character] & ~kIntegrityCheat;
        const bool edited = (kept & ~kIntegrityUnknown) != 0;
        flags_[character] = edited ? kept : verified ? kIntegrityClean : kIntegrityUnknown;
    }
    if (recovered_.insert(character).second || old_mark) save();
    return old_mark;
}

bool IntegrityStore::observe_new(const std::string& character) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!writable_) return false; // a verdict that cannot be kept is not given
    if (!flags_.emplace(character, kIntegrityClean).second) return false;
    save();
    return true;
}

void IntegrityStore::mark_all_known_cheat() {
    std::lock_guard<std::mutex> lock(mutex_);
    bool changed = false;
    for (const auto& [id, flags] : flags_)
        if (!(flags & kIntegrityCheat)) changed |= mark(id, kUnreadableSave);
    if (changed) save();
}

std::string short_id(const std::string& character) {
    uint32_t h = 2166136261u;
    for (const unsigned char ch : character) h = (h ^ ch) * 16777619u;
    char text[9];
    std::snprintf(text, sizeof(text), "%08x", h);
    return text;
}

void SessionTracker::say(const std::string& line) {
    if (reporter_) reporter_(line);
}

void SessionTracker::cheat_used(const std::string& cause) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!cheated_) cause_ = cause;
    cheated_ = true;
}

void SessionTracker::mounted(const std::string& save, std::optional<std::vector<SaveCharacter>> characters, const std::string& problem) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!characters) {
        unreadable(save, problem); // the last baseline stays: a read that fails must not forget what was watched
        return;
    }
    const auto previous = before_.find(save);
    const bool first = previous == before_.end();
    // A save swapped in only now (its commit was deferred) is the first view of what the cheating session wrote.
    if (!first && cheated_) mark_cheated(&previous->second, *characters);
    if (first) {
        size_t clean = 0, unknown = 0, modified = 0;
        for (const SaveCharacter& c : *characters) {
            const int flags = store_.flags(c.id);
            if (flags < 0 || flags == kIntegrityUnknown) ++unknown;
            else if (flags == kIntegrityClean) ++clean;
            else ++modified;
        }
        say("Integrity: baseline of this save: " + std::to_string(characters->size()) + " characters (" + std::to_string(clean) +
            " verified, " + std::to_string(unknown) + " unknown, " + std::to_string(modified) + " modified)");
    }
    unreadable_.erase(save);
    before_[save] = std::move(*characters);
}

void SessionTracker::unreadable(const std::string& save, const std::string& problem) {
    std::string& last = unreadable_[save];
    if (last == problem) return;
    last = problem;
    say("Integrity: the save cannot be read (" + problem + "), so no new character can be verified from it");
}

void SessionTracker::saved(const std::string& save, std::optional<std::vector<SaveCharacter>> characters, const std::string& problem) {
    std::lock_guard<std::mutex> lock(mutex_);
    store_.retry();
    if (!characters) {
        unreadable(save, problem);
        // Not understood: if a cheat ran, no character this PC vouched for can still be called clean.
        if (cheated_) store_.mark_all_known_cheat();
        return;
    }
    unreadable_.erase(save);
    const auto previous = before_.find(save);
    const std::vector<SaveCharacter>* before = previous != before_.end() ? &previous->second : nullptr;
    if (cheated_) {
        mark_cheated(before, *characters);
    } else {
        for (const SaveCharacter& now : *characters) {
            const bool known = before && std::any_of(before->begin(), before->end(),
                                                     [&](const SaveCharacter& c) { return c.id == now.id; });
            if (known) continue;
            const std::string tag = "Integrity: character " + short_id(now.id);
            if (!before) {
                say(tag + " stays unknown: this PC had no baseline of the save before it was written");
            } else if (store_.observe_new(now.id)) {
                say(tag + " verified: created while this PC watched the save, no cheat ran");
            } else if (!store_.writable()) {
                say(tag + " stays unknown: the integrity record cannot be written");
            }
        }
    }
    before_[save] = std::move(*characters);
}

void SessionTracker::mark_cheated(const std::vector<SaveCharacter>* before, const std::vector<SaveCharacter>& now) {
    for (const SaveCharacter& character : now) {
        const SaveCharacter* was = nullptr;
        if (before)
            for (const SaveCharacter& c : *before)
                if (c.id == character.id) was = &c;
        if (was && was->fingerprint == character.fingerprint) continue;
        if (!store_.mark_cheat(character.id, cause_)) continue;
        const std::string tag = "Integrity: character " + short_id(character.id);
        say(tag + (was ? " marked modified: a cheat took effect while this session changed it"
                       : " is new but not verified: it was created in a session where a cheat took effect"));
    }
}

} // namespace aln::unx
