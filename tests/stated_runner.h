// Pieces of a prepared build's own scripts, run from one place of the code to another. The test hands in the stack, the
// fields of the state machine and the natives the piece calls.
#pragma once

#include <cmath>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

#include "mutant_switch.h"
#include "script_blocks.h"

namespace stated {

struct Table;
struct Address {
  uint32_t at;
  bool operator==(const Address&) const = default;
};
struct Items;
using List = std::vector<Table*>;
using Cell = std::variant<std::monostate, bool, double, std::string, Table*, List, Address, Items*>;
struct Table {
  std::map<uint32_t, Cell> fields;
};

/// A list the script goes on changing, and the place of the one who reads it.
struct Items {
  std::vector<Cell> cells;
  size_t next = 0;
};

struct Site {
  uint32_t start;
  std::set<uint32_t> stops;
};

class Runner {
 public:
  using Native = std::function<void(Runner&)>;

  explicit Runner(std::vector<uint8_t> block_) : block{std::move(block_)}, base{Get32(&block.at(0x14))}, declared{Get32(&block.at(0x18))} {
    const uint32_t names = Get32(&block.at(0x20)), count = Get32(&block.at(0x24));
    for (uint32_t i = 1; i < count; ++i) hashes.emplace(Text(i), Get32(&block.at(names + 8u * i)));
  }

  uint32_t Name(const std::string& text) const {
    const auto found = hashes.find(text);
    if (found == hashes.end()) throw std::runtime_error("the build has no name " + text);
    return found->second;
  }
  /// Gives the runner a name the build's own strings lack.
  void Know(const std::string& text, uint32_t hash) { hashes.emplace(text, hash); }
  Table& New() { return tables.emplace_back(); }
  Items& NewItems(std::vector<Cell> cells = {}) { return lists.emplace_back(Items{std::move(cells)}); }
  /// What a list of either kind holds.
  static std::vector<Cell> Held(const Cell& cell) {
    if (const List* list = std::get_if<List>(&cell)) return {list->begin(), list->end()};
    return std::get<Items*>(cell)->cells;
  }
  void Set(Table& table, const std::string& name, Cell value) { table.fields[Name(name)] = std::move(value); }
  Cell Get(const Table& table, const std::string& name) const {
    const auto found = table.fields.find(Name(name));
    return found == table.fields.end() ? Cell{} : found->second;
  }

  void Push(Cell value) { stack.push_back(std::move(value)); }
  Cell Pop() {
    Cell value = At(0);
    stack.pop_back();
    return value;
  }
  template <typename T>
  T Pop() {
    return std::get<T>(Pop());
  }
  Cell& At(size_t below) {
    if (below >= stack.size()) throw std::runtime_error("nothing on the stack");
    return stack[stack.size() - 1 - below];
  }

  /// Runs until one of the stops, or 0 when the state is over (EXIT, accept_final, reject_current).
  uint32_t Run(const Site& site) {
    uint32_t pc = site.start;
    over = ended = false;
    for (int steps = 0; !site.stops.contains(pc) || steps == 0; ++steps) {
      if (steps == 20000) throw std::runtime_error("the script does not end");
      const uint32_t at = pc;
      try {
        const auto function = functions.find(pc);
        if (function != functions.end()) {
          const uint32_t back = Pop<Address>().at;
          function->second(*this);
          pc = back;
        } else if (Byte(pc) == 0x38) {
          return 0;
        } else {
          pc = Step(Byte(pc), pc);
        }
      } catch (const std::exception& error) {
        char where[64];
        std::snprintf(where, sizeof(where), " at script code 0x%x", unsigned(at));
        throw std::runtime_error(error.what() + std::string{where});
      }
      if (over) return 0;
    }
    return pc;
  }

  uint8_t Byte(uint32_t at) const { return block.at(size_t{base} + at); }
  std::string Text(uint32_t index) const {
    return reinterpret_cast<const char*>(&block.at(Get32(&block.at(Get32(&block.at(0x20)) + 8u * index + 4u))));
  }

  Table self, before; // the fields of the state machine now and one frame earlier
  std::vector<Cell> stack;
  std::map<std::string, Native> natives;
  std::map<uint32_t, Native> functions; // scripts' own functions a test stands in for
  bool over = false, ended = false; // ended: the behaviour itself says it is done
  bool single = false; // numbers as the game keeps them, in 32 bits

 private:
  uint32_t Half(uint32_t at) const { return Byte(at) | uint32_t(Byte(at + 1)) << 8; }
  uint32_t Word(uint32_t at) const { return Half(at) | Half(at + 2) << 16; }
  static bool True(const Cell& cell) {
    const bool* truth = std::get_if<bool>(&cell);
    return truth ? *truth : !std::holds_alternative<std::monostate>(cell);
  }
  static Cell Field(const Table& table, uint32_t name, bool must) {
    const auto found = table.fields.find(name);
    if (found != table.fields.end()) return found->second;
    if (must) throw std::runtime_error("a field that is not there");
    return {};
  }
  static void Store(Table& table, uint32_t name, Cell value) {
    if (std::holds_alternative<std::monostate>(value)) table.fields.erase(name);
    else table.fields[name] = std::move(value);
  }
  void Drop(size_t count, size_t kept) {
    if (count + kept > stack.size()) throw std::runtime_error("nothing on the stack");
    stack.erase(stack.end() - std::ptrdiff_t(count + kept), stack.end() - std::ptrdiff_t(kept));
  }
  /// The fields a value has; a text or a number has none that could be asked for.
  const Table& TableOf(const Cell& cell) {
    static const Table none;
    if (std::holds_alternative<std::monostate>(cell)) return none;
    if (!std::holds_alternative<Table*>(cell)) throw std::runtime_error("a field of something that is no table");
    return *std::get<Table*>(cell);
  }

  Cell Number(double value) const { return single ? double(float(value)) : value; }

  uint32_t Step(uint8_t op, uint32_t pc) {
    const uint32_t arg = pc + 1;
    switch (op) {
      case 0x00: return pc + 2;
      case 0x01: return Push({}), pc + 1;
      case 0x02: return Push(std::holds_alternative<std::monostate>(Pop())), pc + 1;
      case 0x03:
      case 0x04: return Push(op == 0x04), pc + 1;
      case 0x05: {
        const uint32_t bits = Word(arg);
        float value;
        std::memcpy(&value, &bits, sizeof(value));
        return Push(double(value)), pc + 5;
      }
      case 0x06: return Push(double(int8_t(Byte(arg)))), pc + 2;
      case 0x07: return Push(double(int32_t(Word(arg)))), pc + 5;
      case 0x08: return Push(Text(Half(arg))), pc + 3;
      case 0x09: return Push(Address{Word(arg)}), pc + 5;
      case 0x0a: {
        std::string text;
        for (int i = 0; i < Byte(arg); ++i) text = Pop<std::string>() + text;
        return Push(std::move(text)), pc + 2;
      }
      case 0x0b: return Push(Cell{At(Byte(arg))}), pc + 2;
      case 0x0c: return Drop(Byte(arg), Byte(arg + 1)), pc + 3;
      case 0x0d: return std::swap(At(0), At(Byte(arg))), pc + 2;
      case 0x0e:
        if (MutantOn("store-read-as-a-drop")) return Drop(Byte(arg), 1), pc + 2;
        return At(Byte(arg)) = At(0), Drop(1, 0), pc + 2;
      case 0x0f: return Drop(Byte(arg), 0), pc + 2;
      case 0x10: return Push(TableOf(Pop()).fields.contains(Word(arg))), pc + 5;
      case 0x11:
      case 0x12: return Push(Field(TableOf(Pop()), Word(arg), op == 0x11)), pc + 5;
      case 0x13: return Push(&New()), pc + 1;
      case 0x14: {
        Table* table = Pop<Table*>();
        return Store(*table, Word(arg), Pop()), pc + 5;
      }
      case 0x15: return Pop<Table*>()->fields.erase(Word(arg)), pc + 5;
      case 0x16: return Push(self.fields.contains(Word(arg))), pc + 5;
      case 0x17:
      case 0x18: return Push(Field(self, Word(arg), op == 0x17)), pc + 5;
      case 0x19: return Store(self, Word(arg), Pop()), pc + 5;
      case 0x1a: return self.fields.erase(Word(arg)), pc + 5;
      case 0x1b: return Word(arg);
      case 0x1c: return True(Pop()) ? Word(arg) : pc + 5;
      case 0x1d: return True(Pop()) ? pc + 5 : Word(arg);
      case 0x1e: return Pop<Address>().at;
      case 0x1f: return Call(Half(arg), pc), pc + 3;
      case 0x20: return Push(std::fabs(Pop<double>())), pc + 1;
      case 0x21: return Push(-Pop<double>()), pc + 1;
      case 0x22:
      case 0x23:
      case 0x24:
      case 0x25:
      case 0x26:
      case 0x28:
      case 0x29:
      case 0x2a:
      case 0x2b:
      case 0x2e:
      case 0x2f:
      case 0x30:
      case 0x31: {
        const double right = Pop<double>(), left = Pop<double>();
        if (op < 0x24) Push(Number(left + right));
        else if (op == 0x24) Push(Number(left / right));
        else if (op == 0x25) Push(Number(right / left));
        else if (op == 0x26) Push(Number(std::fmod(left, right)));
        else if (op == 0x28 || op == 0x29) Push(Number(left * right));
        else if (op == 0x2a) Push(Number(left - right));
        else if (op == 0x2b) Push(Number(right - left));
        else Push(op == 0x2e ? left >= right : op == 0x2f ? left > right : op == 0x30 ? left <= right : left < right);
        return pc + 1;
      }
      case 0x2c:
      case 0x2d: {
        const Cell right = Pop();
        return Push((Pop() == right) == (op == 0x2c)), pc + 1;
      }
      case 0x32: return Push(!True(Pop())), pc + 1;
      case 0x33: return Push(&NewItems(Held(Pop()))), pc + 1;
      case 0x35: {
        Items& items = *Pop<Items*>();
        if (items.next == items.cells.size()) return pc + 5;
        return Push(items.cells[items.next++]), Word(arg);
      }
      case 0x36: return Push(&NewItems()), pc + 1;
      case 0x37: {
        Items& items = *Pop<Items*>();
        return items.cells.push_back(Pop()), pc + 1;
      }
      case 0x3b: return over = ended = true, pc + 1;
      case 0x3c: {
        std::vector<Cell> cells(Byte(arg));
        for (size_t i = cells.size(); i-- > 0;) cells[i] = Pop();
        return Push(&NewItems(std::move(cells))), pc + 2;
      }
      case 0x3d: {
        for (const Cell& cell : Held(Pop())) Push(cell);
        return pc + 2;
      }
      case 0x3f: {
        std::vector<Cell> cells(Byte(arg));
        for (size_t i = cells.size(); i-- > 0;) cells[i] = Pop();
        List list;
        for (const Cell& cell : cells)
          if (Table* const* table = std::get_if<Table*>(&cell)) list.push_back(*table);
        if (list.size() == cells.size()) return Push(std::move(list)), pc + 2;
        return Push(&NewItems(std::move(cells))), pc + 2;
      }
      case 0x40: return pc + 1; // the machine behind a reference
      case 0x42: return Push(&self), pc + 1;
      case 0x43: return Push(&before), pc + 1;
      case 0x47: return pc + 1;
      default: {
        const char* name = build_parity_numbered_native(op);
        if (!name) throw std::runtime_error("instruction " + std::to_string(op) + " is unknown here");
        return CallNamed(name), pc + 1;
      }
    }
  }

  /// The game's loader numbers the calls of the declared code only; behind the others of these natives is an empty function.
  void Call(uint32_t index, uint32_t pc) {
    const uint32_t at = Get32(&block.at(0x0c)) + 4u * index;
    const std::string name = Text(block.at(at) | uint32_t(block.at(at + 1)) << 8);
    if (pc >= declared && build_parity_native_instruction(block.data(), block.size(), index)) throw std::runtime_error("the game has no function behind " + name);
    CallNamed(name);
  }

  void CallNamed(const std::string& name) {
    if (name == "accept_final" || name == "reject_current") {
      over = true;
    } else if (name == "is_table") {
      Push(std::holds_alternative<Table*>(Pop()));
    } else if (name.starts_with("print")) {
      static_cast<void>(Pop());
    } else {
      const auto native = natives.find(name);
      if (native == natives.end()) throw std::runtime_error("native " + name);
      native->second(*this);
    }
  }

  std::vector<uint8_t> block;
  uint32_t base, declared;
  std::map<std::string, uint32_t> hashes;
  std::deque<Table> tables;
  std::deque<Items> lists;
};

/// The natives for lists and texts, as the scripts of the menus call them.
inline void GiveLists(Runner& run) {
  run.natives["list_new"] = [](Runner& r) { r.Push(&r.NewItems()); };
  run.natives["list_size"] = [](Runner& r) { r.Push(double(Runner::Held(r.Pop()).size())); };
  run.natives["list_is_empty"] = [](Runner& r) { r.Push(Runner::Held(r.Pop()).empty()); };
  run.natives["list_get"] = [](Runner& r) {
    const double index = r.Pop<double>();
    r.Push(Runner::Held(r.Pop()).at(size_t(index)));
  };
  run.natives["list_add"] = [](Runner& r) {
    Cell value = r.Pop();
    r.Pop<Items*>()->cells.push_back(std::move(value));
  };
  run.natives["list_i_pair"] = [](Runner& r) {
    Items& pairs = r.NewItems();
    for (const Cell& value : Runner::Held(r.Pop())) pairs.cells.push_back(&r.NewItems({double(pairs.cells.size()), value}));
    r.Push(&pairs);
  };
  run.natives["clamp"] = [](Runner& r) {
    const double high = r.Pop<double>(), low = r.Pop<double>(), value = r.Pop<double>();
    r.Push(std::fmin(std::fmax(value, low), high));
  };
  run.natives["to_int"] = [](Runner& r) { r.Push(std::trunc(r.Pop<double>())); };
  run.natives["is_string"] = [](Runner& r) { r.Push(std::holds_alternative<std::string>(r.Pop())); };
  run.natives["str_substring"] = [](Runner& r) { // the game's: from `start` to before `end`
    const double end = r.Pop<double>(), start = r.Pop<double>();
    const std::string text = r.Pop<std::string>();
    if (start < 0 || end > double(text.size())) throw std::runtime_error("a part past the text");
    r.Push(end > start ? text.substr(size_t(start), size_t(end - start)) : std::string{});
  };
  run.natives["str_format"] = [](Runner& r) {
    const Cell given = r.Pop();
    const std::vector<Cell> values = std::holds_alternative<Items*>(given) ? Runner::Held(given) : std::vector<Cell>{given};
    const std::string format = r.Pop<std::string>();
    std::string text;
    size_t used = 0;
    for (size_t i = 0; i < format.size(); ++i) {
      if (format[i] != '%' || i + 1 == format.size()) {
        text += format[i];
        continue;
      }
      const Cell& value = values.at(used++);
      text += format[++i] == 'd' ? std::to_string(int(std::get<double>(value))) : std::get<std::string>(value);
    }
    r.Push(std::move(text));
  };
}

/// Hands out the property sets of `sets`, as property_set_get and property_set_get_value do.
inline void GiveProperties(Runner& run, std::map<std::string, Table*> sets) {
  run.natives["property_set_get"] = [sets](Runner& r) { r.Push(sets.at(r.Pop<std::string>())); };
  run.natives["property_set_get_value"] = [sets](Runner& r) {
    const std::string field = r.Pop<std::string>();
    r.Push(r.Get(*sets.at(r.Pop<std::string>()), field));
  };
}

} // namespace stated
