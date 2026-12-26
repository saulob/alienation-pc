// ALN-DWGVBQ and ALN-YYXTWD: enemies that cannot be seen. The game's own code of the Phasing Mutant runs from the script
// block of each prepared build, as the game has it and as the port starts it.
//   aln-bugreports02-phasing-tests [--report ALN-DWGVBQ|ALN-YYXTWD]
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "aln_graphics.h"
#include "issue26_check.h"
#include "script_blocks.h"

namespace {

enum Report : unsigned { Unseen = 1, Vanishing = 2, WholeLot = Unseen | Vanishing };

struct ReportName {
    const char* id;
    unsigned report;
};
constexpr ReportName Reports[] = {{"ALN-DWGVBQ", Unseen}, {"ALN-YYXTWD", Vanishing}};

struct Site {
    const char* build;
    uint32_t handler;  // decides whether a phasing enemy is drawn, once a frame
    uint32_t props;    // the Phasing Mutant's own table
    uint32_t props_end;
    uint32_t flash;    // the constant of its phase_flash_length
    uint32_t distance; // the constant of its prepare_attack_distance, which CUSA00062-1.00 inherits
    uint32_t sound;    // where its spawn makes its sound object
};
constexpr Site Sites[] = {{"CUSA00062-1.06", 0x4fe951, 0x419e82, 0x419f61, 0x419e95, 0x419ec2, 0x50b14b},
                          {"CUSA04430-1.00", 0x696646, 0x5bc7a1, 0x5bc880, 0x5bc7b4, 0x5bc7e1, 0x6a2ec7},
                          {"CUSA00062-1.00", 0x6863d2, 0x5ae861, 0x5ae92a, 0x5ae86a, 0x5adc41, 0x692664}};
constexpr uint32_t HandlerBytes = 0x4eb;

enum Name : uint32_t {
    Props = 0x341d4551,
    Phasing = 0x523d71c0,
    FlashLength = 0x065a1f06,
    RimColor = 0x3ffaa81a,
    AttackDistance = 0x6d56e680,
    OnlyOnScreen = 0x9fc347f4,
    FirstOnlyOnScreen = 0xeb03c825,
    DisappearSound = 0x408ffb27,
    AppearSound = 0x12220f54,
    Sound = 0x434b4ef5,
    PhasingIsVisible = 0x47a464df,
    TimeAlive = 0x00185ea3,
    EyeColors = 0x07cc3834,
    OverrideRimColor = 0x2118ed8a,
    Scene = 0x43a551f1,
    HideHealthBar = 0xeec156de,
    Transform = 0x40e9eadc,
    Alive = 0xed0efa3b,
    Sight = 0xfb6a3982,
    AttackTarget = 0x78c9403a,
    CanSeeTarget = 0x858410ca,
    HealthVis = 0x2dc35bdc,
    LastDamageTime = 0x3ce6294d,
    AwareState = 0x435c9b56,
    State = 0x8c8a842b,
    StateChangeTime = 0x11d533d9,
    StateChangeLag = 0xd41feae2,
};

struct Table;
struct Address {
    uint32_t at;
    bool operator==(const Address&) const = default;
};
using Value = std::variant<std::monostate, bool, float, std::string_view, Table*, Address>;
struct Table {
    const char* name;
    std::map<uint32_t, Value> fields = {};
};

std::string Hex(uint32_t value) {
    char text[16];
    std::snprintf(text, sizeof(text), "0x%x", unsigned(value));
    return text;
}

struct Change {
    uint32_t at; // from the start of the handler
    std::vector<uint8_t> before;
    std::vector<uint8_t> after;
};

/// The code, names and natives of a script block.
class Script {
public:
    Script(const Site& site_, const char* form_, std::vector<uint8_t> block_, const Change* change = nullptr)
        : site{site_}, form{form_}, block{std::move(block_)}, code{Get32(&block.at(0x14))}, size{Get32(&block.at(0x18))},
          natives{Get32(&block.at(0x0c))}, names{Get32(&block.at(0x20))}, name_count{Get32(&block.at(0x24))} {
        if (change != nullptr) {
            changed = site.handler + change->at;
            const auto at = block.begin() + long(code + *changed);
            if (!std::equal(change->before.begin(), change->before.end(), at)) {
                throw std::runtime_error("the handler does not hold what the change replaces");
            }
            std::copy(change->after.begin(), change->after.end(), at);
        }
    }

    [[nodiscard]] uint8_t Byte(uint32_t at) const {
        if (at >= size) {
            throw std::runtime_error("left the code");
        }
        return block.at(code + at);
    }
    [[nodiscard]] uint32_t Word(uint32_t at) const {
        static_cast<void>(Byte(at + 3));
        return Get32(&block[code + at]);
    }
    [[nodiscard]] uint32_t Half(uint32_t at) const {
        return Byte(at) | uint32_t(Byte(at + 1)) << 8;
    }
    [[nodiscard]] float Float(uint32_t at) const {
        const uint32_t bits = Word(at);
        float value;
        std::memcpy(&value, &bits, sizeof(value));
        return value;
    }
    [[nodiscard]] std::string_view Text(uint32_t index) const {
        if (index >= name_count) {
            throw std::runtime_error("no such name");
        }
        return reinterpret_cast<const char*>(&block.at(Get32(&block.at(names + 8u * index + 4u))));
    }
    [[nodiscard]] std::string_view Native(uint32_t index) const {
        const uint32_t at = natives + 4u * index;
        return Text(block.at(at) | uint32_t(block.at(at + 1)) << 8);
    }
    [[nodiscard]] std::string NameOf(uint32_t hash) const {
        for (uint32_t index = 1; index < name_count; ++index) {
            if (Get32(&block.at(names + 8u * index)) == hash) {
                return std::string{Text(index)} + " (" + Hex(hash) + ")";
            }
        }
        return Hex(hash);
    }
    [[nodiscard]] std::string Place(uint32_t at) const {
        const bool handler = at >= site.handler && at - site.handler < HandlerBytes;
        return handler ? "phasing handler + " + Hex(at - site.handler) : "script code " + Hex(at);
    }
    [[nodiscard]] std::span<const uint8_t> Code(uint32_t at, uint32_t count) const {
        return std::span{block}.subspan(code + at, count);
    }

    const Site& site;
    const char* form; // whose code it is
    std::optional<uint32_t> changed;

private:
    std::vector<uint8_t> block;
    uint32_t code;
    uint32_t size;
    uint32_t natives;
    uint32_t names;
    uint32_t name_count;
};

/// What the engine does for the handler.
struct Engine {
    float distance = 0.0f;
    bool remotely_owned = false;
    bool drawn = true;
    uint32_t visibility_calls = 0;
    std::vector<std::string_view> sounds;
};

constexpr std::string_view SoundObject = "sound object";

/// The instructions of the scripts' interpreter that the handler and its helpers use.
class Interpreter {
public:
    Interpreter(const Script& script_, Table& self_, Engine& engine_) : script{script_}, self{self_}, engine{engine_} {}

    void Run(uint32_t pc) {
        constexpr int Limit = 4000;
        stack.clear();
        for (int step = 0; step < Limit; ++step) {
            if (script.changed == pc) {
                MutationReached();
            }
            if (script.Byte(pc) == 0x38) {
                return;
            }
            pc = StepAt(pc);
        }
        throw std::runtime_error("the script does not return, at " + script.Place(pc));
    }
    /// Runs `count` instructions that need nothing on the stack before them and leave nothing.
    void RunOnly(uint32_t pc, uint32_t count) {
        stack.clear();
        while (count-- > 0) {
            pc = StepAt(pc);
        }
        if (!stack.empty()) {
            throw std::runtime_error("something is left on the stack before " + script.Place(pc));
        }
    }

private:
    uint32_t StepAt(uint32_t pc) {
        const uint8_t op = script.Byte(pc);
        try {
            return Step(op, pc);
        } catch (const std::exception& error) {
            throw std::runtime_error(std::string{error.what()} + ", instruction " + Hex(op) + " at " + script.Place(pc));
        }
    }

    uint32_t Step(uint8_t op, uint32_t pc) {
        const uint32_t arg = pc + 1;
        switch (op) {
        case 0x00: // room on the stack
            return pc + 2;
        case 0x01:
            Push(std::monostate{});
            return pc + 1;
        case 0x02:
            Push(std::holds_alternative<std::monostate>(Pop()));
            return pc + 1;
        case 0x03:
        case 0x04:
            Push(op == 0x04);
            return pc + 1;
        case 0x05:
            Push(script.Float(arg));
            return pc + 5;
        case 0x06:
            Push(float(int8_t(script.Byte(arg))));
            return pc + 2;
        case 0x08:
            Push(script.Text(script.Half(arg)));
            return pc + 3;
        case 0x09:
            Push(Address{script.Word(arg)});
            return pc + 5;
        case 0x0b:
            Push(Value{At(script.Byte(arg))});
            return pc + 2;
        case 0x0c: {
            const uint32_t dropped = script.Byte(arg), kept = script.Byte(arg + 1);
            static_cast<void>(At(dropped + kept - 1));
            stack.erase(stack.end() - long(dropped + kept), stack.end() - long(kept));
            return pc + 3;
        }
        case 0x0d:
            std::swap(At(0), At(script.Byte(arg)));
            return pc + 2;
        case 0x0e: {
            const uint32_t dropped = script.Byte(arg);
            static_cast<void>(At(dropped));
            stack.erase(stack.end() - 1 - long(dropped), stack.end() - 1);
            return pc + 2;
        }
        case 0x0f:
            for (uint32_t left = script.Byte(arg); left > 0; --left) {
                static_cast<void>(Pop());
            }
            return pc + 2;
        case 0x10:
            Push(PopTable().fields.contains(script.Word(arg)));
            return pc + 5;
        case 0x11:
            Push(Value{Get(PopTable(), script.Word(arg))});
            return pc + 5;
        case 0x12:
            Push(GetOrNil(PopTable(), script.Word(arg)));
            return pc + 5;
        case 0x14: {
            Table& table = PopTable();
            table.fields[script.Word(arg)] = Pop();
            return pc + 5;
        }
        case 0x16:
            Push(self.fields.contains(script.Word(arg)));
            return pc + 5;
        case 0x17:
            Push(Value{Get(self, script.Word(arg))});
            return pc + 5;
        case 0x18:
            Push(GetOrNil(self, script.Word(arg)));
            return pc + 5;
        case 0x19:
            self.fields[script.Word(arg)] = Pop();
            return pc + 5;
        case 0x1a:
            self.fields.erase(script.Word(arg));
            return pc + 5;
        case 0x1b:
            return script.Word(arg);
        case 0x1c:
            return PopTruth() ? script.Word(arg) : pc + 5;
        case 0x1d:
            return PopTruth() ? pc + 5 : script.Word(arg);
        case 0x1e:
            return std::get<Address>(Pop()).at;
        case 0x1f:
            Call(script.Native(script.Half(arg)));
            return pc + 3;
        case 0x24:
        case 0x28:
        case 0x2a:
        case 0x2f:
        case 0x31: {
            const float right = std::get<float>(Pop()), left = std::get<float>(Pop());
            switch (op) {
            case 0x24:
                Push(left / right);
                break;
            case 0x28:
                Push(left * right);
                break;
            case 0x2a:
                Push(left - right);
                break;
            default:
                Push(op == 0x2f ? left > right : left < right);
            }
            return pc + 1;
        }
        case 0x2c:
        case 0x2d: {
            const Value right = Pop();
            Push((Pop() == right) == (op == 0x2c));
            return pc + 1;
        }
        case 0x42:
            Push(&self);
            return pc + 1;
        default:
            throw std::runtime_error("unknown here");
        }
    }

    void Call(std::string_view native) {
        if (native == "clamp01") {
            Push(std::clamp(std::get<float>(Pop()), 0.0f, 1.0f));
        } else if (native == "scene_set_visibility") {
            engine.drawn = std::get<bool>(Pop());
            static_cast<void>(Pop());
            ++engine.visibility_calls;
        } else if (native == "wwise_post_event") {
            engine.sounds.push_back(std::get<std::string_view>(Pop()));
            if (Pop() != Value{SoundObject}) {
                throw std::runtime_error("a sound without the enemy's sound object");
            }
        } else if (native == "wwise_sound_new") {
            Push(SoundObject);
        } else if (native == "distance_between") {
            static_cast<void>(Pop());
            static_cast<void>(Pop());
            Push(engine.distance);
        } else if (native == "is_sm_remotely_owned_synced") {
            static_cast<void>(Pop());
            Push(engine.remotely_owned);
        } else {
            throw std::runtime_error("native " + std::string{native});
        }
    }

    void Push(Value value) {
        stack.push_back(value);
    }
    Value& At(uint32_t below) {
        if (below >= stack.size()) {
            throw std::runtime_error("nothing on the stack");
        }
        return stack[stack.size() - 1 - below];
    }
    Value Pop() {
        const Value value = At(0);
        stack.pop_back();
        return value;
    }
    Table& PopTable() {
        return *std::get<Table*>(Pop());
    }
    bool PopTruth() {
        const Value value = Pop();
        const bool* truth = std::get_if<bool>(&value);
        return truth != nullptr ? *truth : !std::holds_alternative<std::monostate>(value);
    }
    const Value& Get(const Table& table, uint32_t name) const {
        const auto field = table.fields.find(name);
        if (field == table.fields.end()) {
            throw std::runtime_error(std::string{"the "} + table.name + " has no field " + script.NameOf(name));
        }
        return field->second;
    }
    static Value GetOrNil(const Table& table, uint32_t name) {
        const auto field = table.fields.find(name);
        return field == table.fields.end() ? Value{} : field->second;
    }

    const Script& script;
    Table& self;
    Engine& engine;
    std::vector<Value> stack;
};

/// The constant a table of properties sets a field to: value, `pick 1`, `set field`.
float PropertyAt(const Script& script, uint32_t value, Name name) {
    const auto rest = script.Code(value + 5, 7);
    if (script.Byte(value) != 0x05 || rest[0] != 0x0b || rest[1] != 0x01 || rest[2] != 0x14 || Get32(&rest[3]) != name) {
        throw std::runtime_error("the property is not where the build has it");
    }
    return script.Float(value + 1);
}

std::string Number(float value) {
    char text[32];
    std::snprintf(text, sizeof(text), "%g", double(value));
    return text;
}

struct Frame {
    bool drawn;
    float glow; // the part of the rim colour the handler asks for, negative for none
};

constexpr const char* States[] = {"not_aware", "aware", "attack", "stunned"};

/// An enemy with the Phasing Mutant's properties. It has not noticed anybody when it appears.
class Enemy {
public:
    Enemy(const Script& script_, uint32_t rate_, bool phasing = true)
        : script{script_}, rate{rate_}, flash_length{PropertyAt(script, script.site.flash, FlashLength)},
          attack_distance{PropertyAt(script, script.site.distance, AttackDistance)}, vm{script, self, engine} {
        props.fields = {{Phasing, phasing},
                        {FlashLength, flash_length},
                        {RimColor, 1.0f},
                        {AttackDistance, attack_distance},
                        {OnlyOnScreen, false},
                        {FirstOnlyOnScreen, false},
                        {DisappearSound, std::string_view{"disappears"}},
                        {AppearSound, std::string_view{"appears"}}};
        target.fields = {{Transform, std::string_view{"target"}}};
        sight.fields = {{AttackTarget, &target}, {CanSeeTarget, true}};
        health.fields = {{LastDamageTime, -100.0f}};
        aware.fields = {{State, std::string_view{"not_aware"}}, {StateChangeTime, -100.0f}, {StateChangeLag, 0.0f}};
        self.fields = {{Props, &props},
                       {Scene, std::string_view{"scene"}},
                       {Transform, std::string_view{"self"}},
                       {Alive, true},
                       {EyeColors, &eyes},
                       {Sight, &sight},
                       {HealthVis, &health},
                       {AwareState, &aware}};
        engine.distance = 30.0f;
        vm.RunOnly(script.site.sound, 2);
    }

    Frame Next() {
        ++tick;
        self.fields[TimeAlive] = Now();
        eyes.fields.erase(OverrideRimColor);
        try {
            vm.Run(script.site.handler);
        } catch (const std::exception& error) {
            const auto* state = std::get_if<std::string_view>(&aware.fields[State]);
            throw std::runtime_error(std::string{error.what()} + "; frame " + std::to_string(tick) + " at " +
                                     std::to_string(rate) + " Hz, state " + std::string{state ? *state : "unknown"} +
                                     ", target at " + Number(engine.distance));
        }
        const auto glow = eyes.fields.find(OverrideRimColor);
        return {engine.drawn, glow == eyes.fields.end() ? -1.0f : std::get<float>(glow->second)};
    }
    /// Longer than any glow.
    Frame Settle() {
        for (uint32_t i = 1; i < rate; ++i) {
            Next();
        }
        return Next();
    }
    void Become(std::string_view state) {
        aware.fields[State] = state;
    }
    void Meet() {
        Settle();
        Become("attack");
    }
    void Hit() {
        health.fields[LastDamageTime] = Now() + 1.0f / float(rate);
    }

    const Script& script;
    uint32_t rate;
    float flash_length;
    float attack_distance;
    Engine engine;
    Table self{"enemy"}, props{"enemy's properties"}, target{"target"}, sight{"enemy's sight"}, health{"enemy's health"},
        aware{"enemy's awareness"}, eyes{"enemy's eye colours"};

private:
    [[nodiscard]] float Now() const {
        return float(tick) / float(rate);
    }

    uint32_t tick = 0;
    Interpreter vm;
};

// --- what the console's code does; each returns the first thing that is different

/// The rim glows from nothing to its full colour while the enemy is still drawn; then one call hides it.
std::string GlowsThenVanishes(const Script& script) {
    for (const uint32_t rate : {30u, 60u, 120u}) {
        Enemy enemy{script, rate};
        enemy.Meet();
        enemy.engine.visibility_calls = 0;
        enemy.engine.sounds.clear();
        const float frames = enemy.flash_length * float(rate);
        for (uint32_t i = 0; i < 2 * rate; ++i) {
            const Frame frame = enemy.Next();
            const std::string when = std::to_string(rate) + " Hz, frame " + std::to_string(i);
            if (float(i) < frames - 1.0f) {
                if (!frame.drawn) {
                    return when + ": not drawn while it glows";
                }
                if (std::abs(frame.glow - float(i) / frames) > 1e-3f) {
                    return when + ": glows " + Number(frame.glow) + " of its colour";
                }
            } else if (float(i) > frames + 1.0f && (frame.drawn || frame.glow >= 0.0f)) {
                return when + (frame.drawn ? ": still drawn" : ": glows unseen");
            }
        }
        if (enemy.engine.visibility_calls != 2 || enemy.engine.sounds != std::vector<std::string_view>{"disappears"}) {
            return "it vanishes with " + std::to_string(enemy.engine.visibility_calls) + " calls and " +
                   std::to_string(enemy.engine.sounds.size()) + " sounds";
        }
        if (enemy.self.fields[HideHealthBar] != Value{true}) {
            return "its health bar stays";
        }
    }
    return {};
}

/// It comes back in one step at full glow, which fades.
std::string ComesBackGlowing(const Script& script) {
    for (const uint32_t rate : {30u, 60u, 120u}) {
        Enemy enemy{script, rate};
        enemy.Meet();
        enemy.Settle();
        enemy.engine.sounds.clear();
        enemy.engine.distance = 1.0f;
        const float frames = enemy.flash_length * float(rate);
        for (uint32_t i = 0; i < rate; ++i) {
            const Frame frame = enemy.Next();
            const std::string when = std::to_string(rate) + " Hz, frame " + std::to_string(i);
            if (!frame.drawn) {
                return when + ": not drawn";
            }
            if (float(i) < frames - 1.0f && std::abs(frame.glow - (1.0f - float(i) / frames)) > 1e-3f) {
                return when + ": glows " + Number(frame.glow) + " of its colour";
            }
            if (float(i) > frames + 1.0f && frame.glow >= 0.0f) {
                return when + ": still glows";
            }
        }
        if (enemy.engine.sounds != std::vector<std::string_view>{"appears"} ||
            enemy.self.fields[HideHealthBar] != Value{false}) {
            return "it comes back without its sound or its health bar";
        }
    }
    return {};
}

/// A hit shows it for the length of the glow; then it vanishes again as before.
std::string HitsRevealIt(const Script& script) {
    for (const uint32_t rate : {30u, 60u}) {
        Enemy enemy{script, rate};
        enemy.Meet();
        if (enemy.Settle().drawn) {
            return "drawn before the hit";
        }
        enemy.Hit();
        const float frames = 2.0f * enemy.flash_length * float(rate);
        for (uint32_t i = 0; i < 2 * rate; ++i) {
            const bool drawn = enemy.Next().drawn;
            if ((float(i) < frames - 1.0f && !drawn) || (float(i) > frames + 2.0f && drawn)) {
                return std::to_string(rate) + " Hz, frame " + std::to_string(i) + (drawn ? ": still drawn" : ": not drawn") +
                       " after a hit";
            }
        }
    }
    return {};
}

/// Far away or out of its target's sight it stays hidden; within its attack distance and seen it is drawn.
std::string ShowsItselfNear(const Script& script) {
    Enemy enemy{script, 30};
    enemy.Meet();
    const auto check = [&](float distance, bool seen) -> std::string {
        enemy.engine.distance = distance;
        enemy.sight.fields[CanSeeTarget] = seen;
        const bool drawn = enemy.Settle().drawn;
        return drawn == (seen && distance < enemy.attack_distance)
                   ? std::string{}
                   : (drawn ? "drawn at " : "not drawn at ") + Number(distance) + (seen ? "" : ", behind cover");
    };
    for (float distance = 20.0f; distance > 0.0f; distance -= 0.5f) {
        if (std::string seen = check(distance, true); !seen.empty()) {
            return seen;
        }
    }
    for (const float distance : {1.0f, 10.0f, 1.0f}) {
        for (const bool in_sight : {false, true}) {
            if (std::string seen = check(distance, in_sight); !seen.empty()) {
                return seen;
            }
        }
    }
    enemy.engine.distance = 1.0f;
    enemy.sight.fields.erase(AttackTarget);
    return enemy.Settle().drawn ? "drawn without a target" : std::string{};
}

/// In and out of its attack distance faster than it glows: afterwards it is what its last place asks for.
std::string KeepsUpWithItsDistance(const Script& script) {
    for (const uint32_t stay : {1u, 3u, 7u, 13u, 29u}) {
        for (const uint32_t turns : {5u, 6u}) {
            Enemy enemy{script, 30};
            enemy.Meet();
            enemy.Settle();
            for (uint32_t turn = 0; turn < turns; ++turn) {
                enemy.engine.distance = turn % 2 == 0 ? 1.0f : 30.0f;
                for (uint32_t i = 0; i < stay; ++i) {
                    if (const Frame frame = enemy.Next(); frame.glow >= 0.0f && frame.glow < 0.9f && !frame.drawn) {
                        return "glows unseen after " + std::to_string(turn) + " turns of " + std::to_string(stay);
                    }
                }
            }
            if (enemy.Settle().drawn != (turns % 2 == 1)) {
                return "wrong after " + std::to_string(turns) + " turns of " + std::to_string(stay) + " frames";
            }
        }
    }
    return {};
}

std::string DrawnWhenHarmless(const Script& script) {
    for (const char* state : {"not_aware", "stunned", "dead"}) {
        Enemy enemy{script, 30};
        enemy.Meet();
        if (enemy.Settle().drawn) {
            return "drawn while it attacks from afar";
        }
        if (std::string_view{state} == "dead") {
            enemy.self.fields[Alive] = false;
        } else {
            enemy.Become(state);
        }
        for (uint32_t i = 0; i < 60; ++i) {
            if (!enemy.Next().drawn) {
                return std::string{"hidden while "} + state;
            }
        }
    }
    return {};
}

/// The machine of another player decides; the distance on this one does not.
std::string FollowsItsOwner(const Script& script) {
    Enemy enemy{script, 30};
    enemy.engine.remotely_owned = true;
    enemy.Meet();
    if (!enemy.Settle().drawn) {
        return "hidden before its owner hides it";
    }
    for (const bool drawn : {false, true, false}) {
        enemy.self.fields[PhasingIsVisible] = drawn;
        for (const float distance : {30.0f, 1.0f}) {
            enemy.engine.distance = distance;
            if (enemy.Settle().drawn != drawn) {
                return std::string{drawn ? "hidden" : "drawn"} + " against its owner at " + Number(distance);
            }
        }
    }
    return {};
}

std::string OrdinaryEnemiesAreDrawn(const Script& script) {
    Enemy enemy{script, 30, false};
    for (const char* state : States) {
        enemy.Become(state);
        for (const float distance : {30.0f, 5.0f}) {
            enemy.engine.distance = distance;
            for (uint32_t i = 0; i < 30; ++i) {
                const Frame frame = enemy.Next();
                if (!frame.drawn || frame.glow >= 0.0f || enemy.engine.visibility_calls != 0) {
                    return std::string{"an ordinary enemy glows or vanishes, "} + state + " at " + Number(distance);
                }
            }
        }
    }
    return {};
}

/// The enemy's sound object is its own and comes from its spawn: without it, the script stops where it asks for it.
std::string SoundComesFromItsSpawn(const Script& script) {
    Enemy enemy{script, 30};
    if (enemy.self.fields[Sound] != Value{SoundObject} || enemy.props.fields.contains(Sound)) {
        return "its spawn does not give it a sound object";
    }
    Enemy other{script, 30};
    other.self.fields.erase(Sound);
    std::string seen;
    try {
        other.Next();
    } catch (const std::exception& error) {
        seen = error.what();
    }
    if (seen != "the enemy has no field sound (0x434b4ef5), instruction 0x17 at phasing handler + 0x143; frame 1 at 30 Hz, "
                "state not_aware, target at 30") {
        return "an enemy without a sound object: " + (seen.empty() ? "nothing noticed" : seen);
    }
    enemy.Meet();
    enemy.Settle();
    return enemy.engine.sounds == std::vector<std::string_view>{"appears", "disappears"}
               ? std::string{}
               : "another enemy's missing field changes this one";
}

// --- the port

void CheckHandlerUntouched(const Script& original, const Script& patched) {
    const auto same = [&](uint32_t at, uint32_t count) {
        return std::ranges::equal(original.Code(at, count), patched.Code(at, count));
    };
    CHECK(same(original.site.handler, HandlerBytes));
    CHECK(same(original.site.props, original.site.props_end - original.site.props));
}

/// FSR 1 at the size of the reports' output does nothing; the sharpening alone runs.
void TestScaling() {
    using AlnGraphics::FsrPassRuns;
    CHECK(!FsrPassRuns(true, false, 1920, 1080, 1920, 1080));
    CHECK(FsrPassRuns(true, true, 1920, 1080, 1920, 1080) && !FsrPassRuns(false, false, 1920, 1080, 1920, 1080));
    CHECK(FsrPassRuns(true, false, 1920, 1080, 2560, 1440) && !FsrPassRuns(false, true, 1920, 1080, 2560, 1440));
    CHECK(!FsrPassRuns(true, true, 2560, 1440, 1920, 1080));
}

using CheckScript = std::string (*)(const Script&);

struct Behaviour {
    const char* property;
    CheckScript check;
    unsigned reports;
};
constexpr Behaviour Behaviours[] = {
    {"a mutant that notices a player glows, then vanishes in one step", GlowsThenVanishes, Vanishing},
    {"a mutant that comes near appears at once and its glow fades", ComesBackGlowing, Vanishing},
    {"a hit shows a hidden mutant", HitsRevealIt, WholeLot},
    {"a mutant shows itself only near a target that sees it", ShowsItselfNear, Unseen},
    {"a mutant is what its last place asks for", KeepsUpWithItsDistance, WholeLot},
    {"a mutant that notices nobody, is stunned or dies is drawn", DrawnWhenHarmless, Unseen},
    {"a mutant of another player's machine is what that machine says", FollowsItsOwner, Unseen},
    {"an enemy without the ability is always drawn", OrdinaryEnemiesAreDrawn, Unseen},
    {"an enemy's sound object comes from its spawn", SoundComesFromItsSpawn, WholeLot},
};

struct ScriptProof {
    CounterProof proof;
    CheckScript check;
    unsigned reports;
    Change change;
};
const ScriptProof Proofs[] = {
    {{"vanishes-without-its-glow", Behaviours[0].property, "not drawn while it glows"},
     GlowsThenVanishes, Vanishing, {0x0d9, {0x04}, {0x03}}},
    {{"stays-after-its-glow", Behaviours[0].property, "still drawn"},
     GlowsThenVanishes, Vanishing, {0x0b0, {0x17, 0xcf, 0x3f, 0xbd, 0x4e}, {0x04, 0x00, 0x01, 0x00, 0x01}}},
    {{"hits-do-not-show-it", Behaviours[2].property, "not drawn after a hit"},
     HitsRevealIt, Vanishing, {0x3f0, {0x1d}, {0x1b}}},
    {{"hidden-near-its-target", Behaviours[3].property, "drawn at 20"},
     ShowsItselfNear, Unseen, {0x259, {0x31}, {0x2f}}},
    {{"ordinary-enemies-phase", Behaviours[7].property, "an ordinary enemy glows or vanishes"},
     OrdinaryEnemiesAreDrawn, Unseen, {0x00c, {0x1c}, {0x1b}}},
};

/// What the check sees, with the build and the form of the script it saw it in.
std::string Look(const Script& script, CheckScript check) {
    const std::string where = std::string{" ["} + script.site.build + ", " + script.form + "]";
    std::string seen;
    try {
        seen = check(script);
    } catch (const std::exception& error) {
        throw std::runtime_error(error.what() + where);
    }
    return seen.empty() ? seen : seen + where;
}

void TestBuild(const Site& site, unsigned reports) {
    std::vector<uint8_t> block;
    if (!LoadBlock(site.build, block)) {
        std::printf("  SKIPPED %s: no prepared stream.dat\n", site.build);
        return;
    }
    const CheckedInput input(site.build);
    std::vector<uint8_t> patched_block = block;
    CHECK(PatchAll(site.build, patched_block, true));
    const Script original{site, "the game's script", block};
    const Script patched{site, "as the port starts it", patched_block};
    CheckHandlerUntouched(original, patched);

    std::map<std::string_view, std::string> baselines;
    for (const Behaviour& behaviour : Behaviours) {
        if (behaviour.reports & reports) {
            baselines[behaviour.property] = CheckProperty(behaviour.property, [&] { return Look(original, behaviour.check); });
            CheckProperty(behaviour.property, [&] { return Look(patched, behaviour.check); });
        }
    }
    for (const ScriptProof& entry : Proofs) {
        if (entry.reports & reports) {
            CheckMutant(entry.proof, baselines.at(entry.proof.property),
                        [&] { return Look({site, "changed", block, &entry.change}, entry.check); });
        }
    }
}

} // namespace

int main(int argc, char** argv) {
    unsigned reports = WholeLot;
    if (argc == 3 && std::string_view{argv[1]} == "--report") {
        const auto named =
            std::ranges::find_if(Reports, [&](const ReportName& report) { return std::string_view{argv[2]} == report.id; });
        if (named == std::end(Reports)) {
            std::printf("FAIL no report %s\n", argv[2]);
            return 2;
        }
        reports = named->report;
    } else if (argc != 1) {
        return 2;
    }
    if (reports & Unseen) {
        TestScaling();
    }
    for (const Site& site : Sites) {
        try {
            TestBuild(site, reports);
        } catch (const std::exception& error) {
            CHECK_SEEN(false, std::string{site.build} + ": " + error.what());
        }
    }
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
