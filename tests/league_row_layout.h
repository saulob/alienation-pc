// ALN-B2J5JN: the League row of each prepared build where its scripts put it. The row's own bytecode makes the name and the XP
// and counts the XP up, the boxes are those of the build's menu layout, and the game's code measures its own fonts.
#pragma once

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "league_formatter.h"
#include "script_blocks.h"

namespace b2j5jn {

struct LayoutSite {
    const char* build;
    uint32_t menu_layout;                // the block of stream.dat with the boxes of the menus
    std::vector<uint32_t> fonts;         // every font with digits and the thin space of the numbers
    uint32_t measure;                    // in the image: the width of a line of text
    uint32_t make, made, offset;         // in the code: the row makes its name and its XP; the XP's box is ready; where a box goes
    uint32_t count, counted;             // the message that counts the XP up, to the end of its text
};
inline const LayoutSite LayoutSites[] = {
    {"CUSA00062-1.06", 0x4931f480, {0x205f80, 0x20b8c0, 0x23f300, 0x26cec0, 0x287c40, 0x28d480, 0x2bddc0}, 0x168a00,
     0x51ec4e, 0x51ed4d, 0x51e42e, 0x51e8b9, 0x51e905},
    {"CUSA00062-1.00", 0x475a5580, {0x203780, 0x20aac0, 0x20f940}, 0x165c00,
     0x6a4a65, 0x6a4b51, 0x6a4469, 0x6a46af, 0x6a46fb},
    {"CUSA04430-1.00", 0x488f3c80, {0x2045c0, 0x209f00, 0x23d640, 0x26af40, 0x285c40, 0x28b480, 0x2bbdc0}, 0x166810,
     0x6b56d4, 0x6b57d3, 0x6b5086, 0x6b531e, 0x6b536a},
};

inline std::vector<uint8_t> StreamBlock(const std::string& build, uint32_t offset) {
    const std::string path = std::string{ALN_SOURCE_DIR} + "/game/prepared/" + build + "/stream.dat";
    std::unique_ptr<FILE, int (*)(FILE*)> file{std::fopen(path.c_str(), "rb"), &std::fclose};
    uint8_t header[0x30];
    if (!file || std::fseek(file.get(), long(offset), SEEK_SET) || std::fread(header, 1, sizeof(header), file.get()) != sizeof(header))
        throw std::runtime_error("no block of " + build + " at " + std::to_string(offset));
    std::vector<uint8_t> packed(Get32(header + 4)), out(Get32(header + 8));
    uLongf size = uLongf(out.size());
    if (std::fseek(file.get(), long(offset + 0x28 + 4 * Get32(header + 0x1c) + 8 * Get32(header + 0x20)), SEEK_SET) ||
        std::fread(packed.data(), 1, packed.size(), file.get()) != packed.size() ||
        uncompress(out.data(), &size, packed.data(), uLong(packed.size())) != Z_OK || size != out.size())
        throw std::runtime_error("a block of " + build + " does not unpack");
    return out;
}

/// A font with its offsets made addresses, as the game has it in memory.
class GameFont {
public:
    GameFont(const std::string& build, uint32_t offset_) : offset{offset_}, bytes{StreamBlock(build, offset_)} {
        const uint64_t pages = Relocate(0x18), end = Relocate(0x20);
        for (uint64_t page = pages; page < end; page += 16) {
            const uint64_t first = Relocate(page), last = Relocate(page + 8);
            for (uint64_t glyph = first; glyph < last; glyph += 56) Relocate(glyph + 0x28), Relocate(glyph + 0x30);
        }
    }
    const uint8_t* At() const { return bytes.data(); }
    bool Has(char16_t letter) const {
        uint64_t page[2];
        std::memcpy(page, &bytes.at(0x28 + size_t{letter} / 256 * 16), sizeof(page));
        const uint64_t glyph = page[0] + uint64_t{letter} % 256 * 56;
        float advance = -1;
        if (glyph < page[1]) std::memcpy(&advance, reinterpret_cast<const uint8_t*>(glyph) + 0x20, sizeof(advance));
        return advance >= 0;
    }
    const uint32_t offset;

private:
    uint64_t Relocate(uint64_t at) {
        uint64_t value;
        std::memcpy(&value, &bytes.at(at), 8);
        if (value == 0) return 0;
        const uint64_t address = Address(bytes.data()) + value;
        std::memcpy(&bytes.at(at), &address, 8);
        return value;
    }
    std::vector<uint8_t> bytes;
};

struct Box {
    float left, right, top, bottom, line_height;
    bool from_right;
};

/// The box `name` of the League screen, from the build's menu layout.
inline Box LayoutBox(const std::string& layout, const std::string& name) {
    const size_t at = layout.find("box_page = \"Menu_League\", box_name = \"" + name + "\"");
    if (at == std::string::npos) throw std::runtime_error("no box " + name);
    const std::string text = layout.substr(at, layout.find('}', at) - at);
    const auto number = [&text](const char* field) {
        const size_t found = text.find(std::string{field} + " = ");
        if (found == std::string::npos) throw std::runtime_error(std::string{"a box without "} + field);
        return std::strtof(text.c_str() + found + std::strlen(field) + 3, nullptr);
    };
    return {number("left"), number("right"), number("top"), number("bottom"), number("line_height"), text.find("HORZ_RIGHT") != std::string::npos};
}

struct DrawnText {
    Box box;
    std::string text;
    float scale = 1, width = 0;
    float Left() const { return box.from_right ? box.right - width : box.left; }
    float Right() const { return box.from_right ? box.right : box.left + width; }
};

struct Row {
    DrawnText name, xp;
};

inline std::u16string Utf16(const std::string& text) {
    std::u16string out;
    for (size_t i = 0; i < text.size();) {
        const uint8_t lead = uint8_t(text[i]);
        const int more = lead < 0x80 ? 0 : lead < 0xe0 ? 1 : 2;
        uint32_t code = more == 0 ? lead : lead & (0x3f >> more);
        for (int k = 1; k <= more; ++k) code = code << 6 | (uint8_t(text.at(i + size_t(k))) & 0x3f);
        out += char16_t(code);
        i += size_t(more) + 1;
    }
    return out;
}

/// The League screen of one build with one script block.
class RowScreen {
public:
    RowScreen(int build, Formatter& game_) : site{LayoutSites[build]}, game{game_} {
        const std::vector<uint8_t> bytes = StreamBlock(site.build, site.menu_layout);
        const std::string layout{bytes.begin(), bytes.end()};
        for (const char* name : {"Item_Pos", "Item_Flag", "Item_Name", "Item_Score", "Item_Reward"}) boxes.emplace(name, LayoutBox(layout, name));
        for (const uint32_t offset : site.fonts) fonts.emplace_back(site.build, offset);
    }
    RowScreen(const RowScreen&) = delete;
    RowScreen& operator=(const RowScreen&) = delete;

    void Scripts(std::vector<uint8_t> block_) { block = std::move(block_); }
    const std::deque<GameFont>& Fonts() const { return fonts; }
    void Use(const GameFont& font_) { font = &font_; }
    const Box& BoxOf(const char* name) const { return boxes.at(name); }
    const char* Build() const { return site.build; }

    float Measure(const std::string& text, float size) {
        auto& known = widths[{font, text}];
        if (!known) known = game.Measure(site.measure, font->At(), Utf16(text), 1.0f);
        return *known * size;
    }

    /// A row as the screen makes it.
    Row Make(const std::string& name, const Number& xp) {
        Reset(xp);
        item.fields.at(Data) = &member;
        member.fields[UserId] = name;
        stack.assign(48, 1.0f);
        Run(site.make, site.made);
        if (made.size() != 2) throw std::runtime_error("the row has " + std::to_string(made.size()) + " texts");
        return Drawn();
    }
    /// The row just made, after its XP counted `steps` further.
    Row Count(const std::vector<Number>& steps) {
        self.fields[ScoreDelta] = int32_t{0};
        Table line;
        line.fields[Lb] = &made.at(1);
        list = &line;
        for (const Number& step : steps) {
            Table message;
            message.fields[Value] = Of(step);
            stack = {&message};
            Run(site.count, site.counted);
        }
        return Drawn();
    }

private:
    enum : uint32_t { Data = 0x349e4fe4, UserId = 0xabfb9e1b, Score = 0x1f28b2c9, Item = 0x11c912b, ScoreDelta = 0xdab43792, Value = 0xc3e9c2ec,
        Rows = 0x33edc154, Lb = 0x0e2751c9, Text = 0xfc6fa961, TextScale = 0xeba03d8b, Offset = 0x05868a1b, Left = 0x5a324d68, Right = 0x407b5021 };

    struct Table;
    struct Label {
        std::string name, text;
        float scale;
    };
    struct Size {
        float x;
    };
    struct List {};
    using Cell = std::variant<std::monostate, bool, int32_t, float, uint32_t, std::string, Table*, Label*, Size, List>;
    struct Table {
        std::map<uint32_t, Cell> fields;
    };

    static Cell Of(const Number& number) {
        return std::visit([](const auto& value) { return Cell{value}; }, number);
    }
    static Number NumberOf(const Cell& cell) {
        if (const std::string* text = std::get_if<std::string>(&cell)) return *text;
        return std::get<int32_t>(cell);
    }
    void Reset(const Number& xp) {
        tables.clear();
        made.clear();
        member.fields = {{Score, Of(xp)}};
        item.fields = {{Data, &member}};
        self.fields = {{Item, &item}, {Offset, 0.0f}, {Rows, List{}}};
    }
    DrawnText Drawn(const Label& label) {
        const Box& box = boxes.at(label.name);
        return {box, label.text, label.scale, Measure(label.text, box.line_height * label.scale)};
    }
    Row Drawn() { return {Drawn(made.at(0)), Drawn(made.at(1))}; }

    uint8_t Byte(uint32_t at) const { return block.at(size_t{Get32(&block.at(0x14))} + at); }
    uint32_t Half(uint32_t at) const { return Byte(at) | uint32_t(Byte(at + 1)) << 8; }
    uint32_t Word(uint32_t at) const { return Half(at) | Half(at + 2) << 16; }
    std::string String(uint32_t index) const {
        return reinterpret_cast<const char*>(&block.at(Get32(&block.at(Get32(&block.at(0x20)) + 8u * index + 4u))));
    }
    std::string Native(uint32_t index) const {
        const uint32_t at = Get32(&block.at(0x0c)) + 4u * index;
        return String(block.at(at) | uint32_t(block.at(at + 1)) << 8);
    }
    Cell& At(uint32_t below) {
        if (below >= stack.size()) throw std::runtime_error("nothing on the stack");
        return stack[stack.size() - 1 - below];
    }
    Cell Pop() {
        Cell value = At(0);
        stack.pop_back();
        return value;
    }
    template <typename T> T Pop() { return std::get<T>(Pop()); }
    void Drop(uint32_t count, uint32_t kept) {
        if (count + kept > stack.size()) throw std::runtime_error("nothing on the stack");
        stack.erase(stack.end() - std::ptrdiff_t(count + kept), stack.end() - std::ptrdiff_t(kept));
    }
    static const Cell& Field(const Table& table, uint32_t name) {
        const auto found = table.fields.find(name);
        if (found == table.fields.end()) throw std::runtime_error("no field " + std::to_string(name));
        return found->second;
    }

    void Run(uint32_t pc, uint32_t end) {
        for (int steps = 0; pc != end; ++steps) {
            if (steps == 1000) throw std::runtime_error("the script does not end");
            const uint32_t at = pc;
            try {
                if (pc == site.offset) { // the scrolled place of a box, the same for the whole row
                    const uint32_t back = std::get<uint32_t>(At(0));
                    Drop(2, 0);
                    stack.emplace_back(0.0f);
                    pc = back;
                } else {
                    pc = Step(Byte(pc), pc);
                }
            } catch (const std::exception& error) {
                throw std::runtime_error(std::string{site.build} + ": " + error.what() + " at " + std::to_string(at));
            }
        }
    }

    uint32_t Step(uint8_t op, uint32_t pc) {
        const uint32_t arg = pc + 1;
        switch (op) {
        case 0x00: return pc + 2;
        case 0x01: stack.emplace_back(); return pc + 1;
        case 0x03: stack.emplace_back(false); return pc + 1;
        case 0x05: {
            const uint32_t bits = Word(arg);
            float value;
            std::memcpy(&value, &bits, sizeof(value));
            stack.emplace_back(value);
            return pc + 5;
        }
        case 0x06: stack.emplace_back(int32_t(int8_t(Byte(arg)))); return pc + 2;
        case 0x08: stack.emplace_back(String(Half(arg))); return pc + 3;
        case 0x09: stack.emplace_back(Word(arg)); return pc + 5;
        case 0x0b: stack.push_back(Cell{At(Byte(arg))}); return pc + 2;
        case 0x0c: Drop(Byte(arg), Byte(arg + 1)); return pc + 3;
        case 0x0d: std::swap(At(0), At(Byte(arg))); return pc + 2;
        case 0x0f: Drop(Byte(arg), 0); return pc + 2;
        case 0x11: stack.push_back(FieldOf(Pop(), Word(arg))); return pc + 5;
        case 0x13: stack.emplace_back(&tables.emplace_back()); return pc + 1;
        case 0x14: {
            Table* table = Pop<Table*>();
            table->fields[Word(arg)] = Pop();
            return pc + 5;
        }
        case 0x17: stack.push_back(Field(self, Word(arg))); return pc + 5;
        case 0x19: self.fields[Word(arg)] = Pop(); return pc + 5;
        case 0x1b: return Word(arg);
        case 0x1c: return Pop<bool>() ? Word(arg) : pc + 5;
        case 0x1e: return Pop<uint32_t>(); // above the result
        case 0x1f: Call(Native(Half(arg))); return pc + 3;
        case 0x23: case 0x24: case 0x2a: case 0x2f: {
            const float right = Pop<float>(), left = Pop<float>();
            if (op == 0x2f) stack.emplace_back(left > right);
            else stack.emplace_back(op == 0x23 ? left + right : op == 0x24 ? left / right : left - right);
            return pc + 1;
        }
        default: throw std::runtime_error("instruction " + std::to_string(op) + " is unknown here");
        }
    }
    Cell FieldOf(const Cell& of, uint32_t name) { return Field(*std::get<Table*>(of), name); }

    void Call(const std::string& native) {
        if (native == "layout_box_new") {
            const Table& looks = *Pop<Table*>();
            const std::string name = Pop<std::string>();
            Drop(1, 0);
            stack.emplace_back(&made.emplace_back(Label{name, std::get<std::string>(Field(looks, Text)), std::get<float>(Field(looks, TextScale))}));
        } else if (native == "layout_box_get_info") {
            const Box& box = boxes.at(Pop<Label*>()->name);
            Table& info = tables.emplace_back();
            info.fields = {{Left, box.left}, {Right, box.right}};
            stack.emplace_back(&info);
        } else if (native == "layout_box_set_text_scale") {
            const float scale = Pop<float>();
            Pop<Label*>()->scale = scale;
        } else if (native == "layout_box_get_text_size") {
            stack.emplace_back(Size{Drawn(*Pop<Label*>()).width});
        } else if (native == "vec_x") {
            stack.emplace_back(Pop<Size>().x);
        } else if (native == "layout_box_set_text") {
            std::string text = Pop<std::string>();
            Pop<Label*>()->text = std::move(text);
        } else if (native == "pretty_format_number") {
            stack.emplace_back(game.Format(NumberOf(Pop())));
        } else if (native == "longint_add") {
            const Number right = NumberOf(Pop()), left = NumberOf(Pop());
            stack.push_back(Of(game.Add(left, right)));
        } else if (native == "list_get") {
            Drop(2, 0);
            stack.emplace_back(list);
        } else if (native != "hide_type_from_compiler") {
            throw std::runtime_error("native " + native);
        }
    }

    const LayoutSite& site;
    Formatter& game;
    std::vector<uint8_t> block;
    std::map<std::string, Box> boxes;
    std::deque<GameFont> fonts;
    const GameFont* font = nullptr;
    std::map<std::pair<const GameFont*, std::string>, std::optional<float>> widths;
    std::deque<Table> tables;
    std::deque<Label> made;
    Table self, item, member;
    Table* list = nullptr;
    std::vector<Cell> stack;
};

} // namespace b2j5jn
