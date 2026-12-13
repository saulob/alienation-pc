// The values the original UNX client sends and receives, and their wire form (docs/UNX.md): the game marshals a script
// value as a type byte and a payload, all integers big-endian; tables are keyed by 32-bit hashes of the field names.
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "net/json.h"

namespace aln::unx {

enum class Tag : uint8_t { kInt = 0, kFloat = 1, kBool = 2, kString = 3, kTable = 4, kList = 5 };

struct Value {
    Tag tag = Tag::kInt;
    int64_t integer = 0; // kInt (an unsigned 32-bit on the wire), kBool
    float number = 0;
    std::string text;
    std::map<uint32_t, Value> table; // sorted by hash, as the game writes it
    std::vector<Value> list;

    static Value Int(int64_t v) { Value r; r.tag = Tag::kInt; r.integer = v; return r; }
    static Value Bool(bool v) { Value r; r.tag = Tag::kBool; r.integer = v; return r; }
    static Value Float(float v) { Value r; r.tag = Tag::kFloat; r.number = v; return r; }
    static Value String(std::string v) { Value r; r.tag = Tag::kString; r.text = std::move(v); return r; }
    static Value Table() { Value r; r.tag = Tag::kTable; return r; }
    static Value List() { Value r; r.tag = Tag::kList; return r; }

    const Value* find(uint32_t key) const;
    Value& set(uint32_t key, Value v);
};

// Hash of a field name this port knows (unx_names.inc); nullopt for any other.
std::optional<uint32_t> name_hash(std::string_view name);
// The name of a known hash, or "" for any other.
std::string_view hash_name(uint32_t hash);

// The game's own limits: a message is at most 0xffff bytes, tables and lists at most 0xffff entries, nesting at most 16.
inline constexpr size_t kMaxMessage = 0xffff;

// False when the value cannot be written (too large, deep or long).
bool marshal(const Value& value, std::vector<uint8_t>& out);
// Reads exactly one value from the whole buffer; nullopt for a type above 5, a truncated or oversized payload or trailing
// bytes (the game reads such a message as void).
std::optional<Value> unmarshal(const uint8_t* data, size_t size);

// JSON with the field names this port knows as keys (others as "0x%08x"): the form the lobby Worker speaks. Floats and
// integers stay apart; a table with every key a decimal index is still a table.
net::Json to_json(const Value& value);
// False when an object member is neither a known name nor a hex hash, or the JSON has a type the game cannot hold.
bool from_json(const net::Json& json, Value& out);

} // namespace aln::unx
