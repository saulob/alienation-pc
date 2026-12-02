#include "unx/unx_value.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace aln::unx {
namespace {

struct Name {
    const char* name;
    uint32_t hash;
};

constexpr Name kNames[] = {
#define UNX_NAME(n, h) {#n, h},
#include "unx/unx_names.inc"
#undef UNX_NAME
};

constexpr int kMaxDepth = 16;

void Put32(std::vector<uint8_t>& out, uint32_t v) {
    for (int s = 24; s >= 0; s -= 8) out.push_back(uint8_t(v >> s));
}

void Put16(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back(uint8_t(v >> 8));
    out.push_back(uint8_t(v));
}

bool Write(const Value& v, std::vector<uint8_t>& out, int depth) {
    if (depth > kMaxDepth || out.size() > kMaxMessage) return false;
    out.push_back(uint8_t(v.tag));
    switch (v.tag) {
    case Tag::kInt:
        Put32(out, uint32_t(v.integer));
        return true;
    case Tag::kFloat: {
        uint32_t bits;
        std::memcpy(&bits, &v.number, 4);
        Put32(out, bits);
        return true;
    }
    case Tag::kBool:
        out.push_back(v.integer ? 0xff : 0x00);
        return true;
    case Tag::kString:
        if (v.text.size() > kMaxMessage) return false;
        Put32(out, uint32_t(v.text.size()));
        out.insert(out.end(), v.text.begin(), v.text.end());
        return true;
    case Tag::kTable:
        if (v.table.size() > 0xffff) return false;
        Put16(out, uint16_t(v.table.size()));
        for (const auto& [key, value] : v.table) {
            Put32(out, key);
            if (!Write(value, out, depth + 1)) return false;
        }
        return true;
    case Tag::kList:
        if (v.list.size() > 0xffff) return false;
        Put16(out, uint16_t(v.list.size()));
        for (const Value& item : v.list)
            if (!Write(item, out, depth + 1)) return false;
        return true;
    }
    return false;
}

struct Reader {
    const uint8_t* p;
    size_t n;
    bool ok = true;

    uint32_t U32() {
        if (n < 4) return ok = false, 0;
        const uint32_t v = uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
        p += 4, n -= 4;
        return v;
    }
    uint16_t U16() {
        if (n < 2) return ok = false, 0;
        const uint16_t v = uint16_t(p[0] << 8 | p[1]);
        p += 2, n -= 2;
        return v;
    }
    uint8_t U8() {
        if (!n) return ok = false, 0;
        --n;
        return *p++;
    }
};

bool Read(Reader& r, Value& out, int depth) {
    if (depth > kMaxDepth) return false;
    const uint8_t type = r.U8();
    if (!r.ok || type > 5) return false;
    out = Value{};
    out.tag = Tag(type);
    switch (out.tag) {
    case Tag::kInt:
        out.integer = r.U32();
        return r.ok;
    case Tag::kFloat: {
        const uint32_t bits = r.U32();
        std::memcpy(&out.number, &bits, 4);
        return r.ok;
    }
    case Tag::kBool:
        out.integer = r.U8() != 0;
        return r.ok;
    case Tag::kString: {
        const uint32_t size = r.U32();
        if (!r.ok || size > r.n) return false;
        out.text.assign(reinterpret_cast<const char*>(r.p), size);
        r.p += size, r.n -= size;
        return true;
    }
    case Tag::kTable: {
        const uint16_t count = r.U16();
        for (uint16_t i = 0; i < count && r.ok; ++i) {
            const uint32_t key = r.U32();
            Value item;
            if (!r.ok || !Read(r, item, depth + 1)) return false;
            if (key) out.table[key] = std::move(item); // the game skips key 0
        }
        return r.ok;
    }
    case Tag::kList: {
        const uint16_t count = r.U16();
        for (uint16_t i = 0; i < count && r.ok; ++i) {
            Value item;
            if (!Read(r, item, depth + 1)) return false;
            out.list.push_back(std::move(item));
        }
        return r.ok;
    }
    }
    return false;
}

bool ParseHexKey(const std::string& key, uint32_t& out) {
    if (key.size() != 10 || key[0] != '0' || key[1] != 'x') return false;
    char* end = nullptr;
    out = uint32_t(std::strtoul(key.c_str() + 2, &end, 16));
    return end && !*end;
}

} // namespace

const Value* Value::find(uint32_t key) const {
    const auto it = table.find(key);
    return it == table.end() ? nullptr : &it->second;
}

Value& Value::set(uint32_t key, Value v) {
    tag = Tag::kTable;
    return table[key] = std::move(v);
}

std::optional<uint32_t> name_hash(std::string_view name) {
    for (const Name& n : kNames)
        if (name == n.name) return n.hash;
    return std::nullopt;
}

std::string_view hash_name(uint32_t hash) {
    for (const Name& n : kNames)
        if (hash == n.hash) return n.name;
    return {};
}

bool marshal(const Value& value, std::vector<uint8_t>& out) {
    out.clear();
    return Write(value, out, 0) && out.size() <= kMaxMessage;
}

std::optional<Value> unmarshal(const uint8_t* data, size_t size) {
    Reader r{data, size};
    Value v;
    if (!Read(r, v, 0) || r.n) return std::nullopt;
    return v;
}

net::Json to_json(const Value& value) {
    using net::Json;
    switch (value.tag) {
    case Tag::kInt: return Json(int64_t(value.integer));
    case Tag::kFloat: return Json(double(value.number));
    case Tag::kBool: return Json(value.integer != 0);
    case Tag::kString: return Json(value.text);
    case Tag::kList: {
        Json list = Json::Array();
        for (const Value& item : value.list) list.push(to_json(item));
        return list;
    }
    case Tag::kTable: {
        Json object = Json::Object();
        for (const auto& [key, item] : value.table) {
            const std::string_view known = hash_name(key);
            char hex[16];
            std::snprintf(hex, sizeof(hex), "0x%08x", key);
            object.set(known.empty() ? std::string(hex) : std::string(known), to_json(item));
        }
        return object;
    }
    }
    return Json();
}

bool from_json(const net::Json& json, Value& out) {
    using T = net::Json::Type;
    switch (json.type()) {
    case T::kInt:
        out = Value::Int(json.as_int());
        return json.as_int() >= INT32_MIN && json.as_int() <= int64_t(UINT32_MAX);
    case T::kDouble:
        out = Value::Float(float(json.as_double()));
        return std::isfinite(json.as_double());
    case T::kBool:
        out = Value::Bool(json.as_bool());
        return true;
    case T::kString:
        out = Value::String(json.as_string());
        return true;
    case T::kArray:
        out = Value::List();
        for (const net::Json& item : json.items()) {
            Value v;
            if (!from_json(item, v)) return false;
            out.list.push_back(std::move(v));
        }
        return true;
    case T::kObject:
        out = Value::Table();
        for (const auto& [key, item] : json.members()) {
            uint32_t hash = 0;
            if (const auto known = name_hash(key)) hash = *known;
            else if (!ParseHexKey(key, hash) || !hash) return false;
            Value v;
            if (!from_json(item, v)) return false;
            out.table[hash] = std::move(v);
        }
        return true;
    case T::kNull:
        return false;
    }
    return false;
}

} // namespace aln::unx
