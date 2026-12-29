// ALN-M6M8EG: the game's own code under several steps in one frame. The stepper of each prepared build runs the game's own
// step, which runs the component dispatcher and the update of the Havok world, and the Phasing Mutant's own script. The
// objects around that code, the order of the component phases and the inside of the Havok world belong to the test.
//   aln-bugreports06-original-tests [--report ALN-M6M8EG]
#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>

#include "bugreports06_engine.h"
#include "phasing_script.h"

int mutant_on(const char* id) {
    return MutantOn(id);
}
int most_extra_steps(int in_the_source) {
    return g_most_extra < 0 ? in_the_source : g_most_extra;
}

namespace {

using namespace m6m8eg;

std::string Text(const char* format, auto... values) {
    char text[256];
    std::snprintf(text, sizeof(text), format, values...);
    return text;
}

struct StepSites {
    const char* build;
    std::uint32_t step;       ///< the game's fixed step
    std::uint32_t dispatcher; ///< runs one phase of the components of a world
    std::uint32_t physics;    ///< a Havok world's component: its update
};
constexpr StepSites Steps[] = {{"CUSA00062-1.06", 0x140a030, 0x2afa10, 0x790f0},
                               {"CUSA00062-1.00", 0x1403610, 0x2aa930, 0x78eb0},
                               {"CUSA04430-1.00", 0x1405850, 0x2abf30, 0x78eb0}};

enum class Did { Input, Network, World, Physics, Sound, Effects, Flush };
struct Event {
    Did what;
    float seconds;
    bool operator==(const Event&) const = default;
};

/// The game's step on objects of the test that note who is called with what.
class GameStep {
public:
    explicit GameStep(Engine& engine_)
        : engine{engine_}, site{*std::find_if(std::begin(Steps), std::end(Steps), [&](const auto& s) { return engine_.build == s.build; })} {
        const std::uint32_t step = site.step, physics = site.physics;
        Expect(step + 0x22, {0xc5, 0xfa, 0x59, 0x05});
        Expect(physics + 0xc5, {0xe8});
        Expect(physics + 0xf3, {0x48, 0x8d, 0x35});
        const float normal = 1.0f, never = 1e9f;
        std::memcpy(At(step + 0x26, 4), &normal, 4); // the game's own time scale, 1 from its start on
        std::memcpy(At(physics + 0x59, 4), &never, 4);
        std::memcpy(At(physics + 0x7c, 4), &never, 4); // the clean-up of the physics world, every few minutes
        *At(physics + 0xc6, 4) = 0xc3;

        std::uint8_t* const code = engine.memory.at;
        const std::uint8_t flush[] = {0x48, 0x8b, 0x7b, 0x38, 0xe8};
        std::uint8_t* const call = std::search(code + step, code + step + 0x140, std::begin(flush), std::end(flush));
        const auto after = std::uint32_t(call - code) + 9;
        Expect(after, {0x4c, 0x8d, 0x3d});
        *At(after - 4, 4) = 0xc3;
        Set(At(after + 3, 4), Object(capture, 3, &Nothing));

        const std::uint32_t job = std::uint32_t(At(physics + 0xea, 4) - code);
        Expect(job + 0x132, {0x4c, 0x8d, 0x25});
        void* threads = Object(workers, 3, &Token);
        workers[1 + 4] = Address(&Token);
        Set(At(job + 0x135, 4), threads);

        object[1] = 5; // playing
        const auto part = [&](std::size_t offset, std::uint64_t* memory, int method, auto* function) {
            object[offset / 8] = Address(Object(memory, method, function));
        };
        part(0x10, input, 0x38 / 8, &InputStep);
        part(0x18, network, 0x28 / 8, &NetworkStep);
        part(0x48, world, 0x20 / 8, &WorldStep);
        part(0x20, state, 0x78 / 8, &Nothing);
        part(0x60, sound, 0x18 / 8, &SoundStep);
        part(0xa0, flushed, 0x20 / 8, &FlushStep);
        part(0x58, effects, 0x20 / 8, &EffectsStep);

        // One component, the Havok world's, in the list of its phase.
        component[0] = Address(component_methods);
        component_methods[3] = Address(code + physics);
        reinterpret_cast<std::uint8_t*>(component)[0x1b] = 1;
        component[0x48 / 8] = Address(Object(havok, 0x28 / 8, &HavokStep));
        node[0] = Address(list);
        node[2] = Address(component);
        list[0] = Address(node);
        group[0] = 1;
        group[0x18 / 8] = 1 | 2; // the first phase updates it on this thread, the second on the job threads
        group[0x58 / 8] = Address(list);
        groups[0] = Address(group);
        components[0xa0 / 8] = Address(groups);
        components[0xa8 / 8] = Address(groups + 1);
        jobs[3] = Address(&RunJob);
        components[0x80 / 8] = Address(jobs);
    }

    void Run(int index, float seconds) {
        g_step = this;
        extra = index > 0;
        engine.Call<void>(site.step, object, extra && MutantOn("physics-another-delta") ? seconds * 0.5f : seconds);
    }
    void OnThisThread(bool here) { reinterpret_cast<std::uint8_t*>(component)[0x88] = here; }

    std::vector<Event> events;

private:
    static inline GameStep* g_step = nullptr;

    void Expect(std::uint32_t at, std::initializer_list<std::uint8_t> bytes) const {
        if (!std::equal(bytes.begin(), bytes.end(), engine.memory.at + at)) throw std::runtime_error{Text("other code at %#x", at)};
    }
    std::uint8_t* At(std::uint32_t displacement, unsigned length) const { ///< what an instruction refers to
        std::int32_t rel;
        std::memcpy(&rel, engine.memory.at + displacement, 4);
        return engine.memory.at + displacement + length + rel;
    }
    static void Set(std::uint8_t* slot, void* to) { std::memcpy(slot, &to, 8); }
    template <typename F>
    static void* Object(std::uint64_t* memory, int method, F* function) { ///< its methods follow the object
        memory[0] = Address(memory + 1);
        memory[1 + method] = Address(function);
        return memory;
    }
    static void Note(Did what, float seconds = 0.0f) { g_step->events.push_back({what, seconds}); }

    static GUEST_HOOK_ABI std::uint64_t Nothing() { return 0; }
    static GUEST_HOOK_ABI std::uint64_t Token() { return 7; }
    static GUEST_HOOK_ABI void InputStep(void*, float) { Note(Did::Input); }
    static GUEST_HOOK_ABI void NetworkStep(void*, float seconds) { Note(Did::Network, seconds); }
    static GUEST_HOOK_ABI void SoundStep(void*, float seconds) { Note(Did::Sound, seconds); }
    static GUEST_HOOK_ABI void EffectsStep(void*, float seconds) { Note(Did::Effects, seconds); }
    static GUEST_HOOK_ABI void FlushStep(void*, float seconds) { Note(Did::Flush, seconds); }
    static GUEST_HOOK_ABI void HavokStep(void*, std::uint64_t, std::uint64_t, float seconds) { Note(Did::Physics, seconds); }
    static GUEST_HOOK_ABI void RunJob(void*, GUEST_HOOK_ABI void (*job)()) { job(); }
    static GUEST_HOOK_ABI void WorldStep(void*, float seconds) {
        Note(Did::World, seconds);
        GameStep& self = *g_step;
        for (const std::uint32_t phase : {1u, 2u, 4u, 8u}) {
            const bool physics = phase <= 2 && self.extra;
            if (physics && MutantOn("physics-once-a-frame")) continue;
            for (int i = 0; i < (physics && MutantOn("physics-twice") ? 2 : 1); ++i) {
                self.engine.Call<void>(self.site.dispatcher, self.components, phase, 0, seconds);
            }
        }
    }

    Engine& engine;
    const StepSites& site;
    bool extra = false;
    std::uint64_t object[32] = {}, input[32] = {}, network[32] = {}, world[32] = {}, state[32] = {}, sound[32] = {}, flushed[32] = {},
                  effects[32] = {}, havok[32] = {}, workers[32] = {}, capture[32] = {};
    std::uint64_t component[32] = {}, component_methods[8] = {}, list[4] = {}, node[4] = {}, group[32] = {}, groups[1] = {}, components[32] = {}, jobs[8] = {};
};

struct Rate {
    const char* name;
    float steps;
    std::function<Load()> load;
};
const Rate Rates[] = {
    {"60 FPS", Enhanced, [] { return Paced(60); }},           {"40 FPS", Enhanced, [] { return Paced(40); }},
    {"30 FPS", Enhanced, [] { return Paced(30); }},           {"20 FPS", Enhanced, [] { return Paced(20); }},
    {"15 FPS", Enhanced, [] { return Paced(15); }},           {"30 of 30 FPS", Original, [] { return OriginalFlips(30); }},
    {"20 of 30 FPS", Original, [] { return OriginalFlips(20); }}, {"15 of 30 FPS", Original, [] { return OriginalFlips(15); }},
    {"10 of 30 FPS", Original, [] { return OriginalFlips(10); }},
};

struct Game {
    std::string build;
    std::unique_ptr<Engine> engine;
    std::unique_ptr<GameStep> step;
    std::unique_ptr<PhasingScript::Script> script;
};

/// Every fixed step of a frame is a whole one: input, network, world with one update of the Havok world by the step's own
/// length, sound and effects, however many of them the frame has.
std::string PhysicsSteps(const Game& game) {
    Engine& engine = *game.engine;
    for (const bool here : {false, true}) { // the Havok world on the job threads, or on the game's own
        game.step->OnThisThread(here);
        for (const Rate& rate : Rates) {
            engine.Restart();
            engine.SetStep(rate.steps);
            const float length = engine.timing.step;
            game.step->events.clear();
            engine.on_step = [&](int index, float seconds) { game.step->Run(index, seconds); };
            const Outcome o = engine.Run(10, rate.load());
            engine.on_step = {};
            std::vector<Event> one = {{Did::Input, 0.0f}, {Did::Network, length}, {Did::World, length}, {Did::Physics, length}, {Did::Sound, length}};
            if (game.build == Builds[0]) one.push_back({Did::Flush, length});
            one.push_back({Did::Effects, length});
            const auto& events = game.step->events;
            const auto updates = std::count_if(events.begin(), events.end(), [](const Event& e) { return e.what == Did::Physics; });
            if (std::uint64_t(updates) != o.steps) {
                return Text("%zu physics updates in %llu steps at %s", std::size_t(updates), (unsigned long long)o.steps, rate.name);
            }
            double simulated = 0.0;
            for (const Event& e : events) {
                if (e.what != Did::Physics) continue;
                simulated += double(e.seconds);
                if (e.seconds != length) return Text("a physics update of %.3f ms at %s", double(e.seconds) * 1e3, rate.name);
            }
            for (std::size_t i = 0; i < events.size(); ++i) {
                if (events[i] != one[i % one.size()]) return Text("step %zu is out of order at %s", i / one.size(), rate.name);
            }
            if (events.size() != o.steps * one.size()) return Text("an incomplete step at %s", rate.name);
            if (std::abs(simulated - o.seconds) > 0.25) return Text("the physics run at %.1f%% at %s", 100.0 * simulated / o.seconds, rate.name);
        }
    }
    return {};
}

/// What the Phasing Mutant's own script shows and plays, step by step.
struct Shown {
    bool drawn;
    float glow;
    std::size_t sounds;
    std::uint32_t calls;
    bool operator==(const Shown&) const = default;
};
std::vector<Shown> PlayMutant(const Game& game, const Rate& rate) {
    constexpr std::size_t Long = 900;
    Engine& engine = *game.engine;
    engine.Restart();
    engine.SetStep(rate.steps);
    const auto per_second = std::uint32_t(std::lround(rate.steps));
    PhasingScript::Enemy enemy{*game.script, per_second};
    std::vector<Shown> shown;
    engine.on_step = [&](int index, float) {
        if (shown.size() == Long) return;
        const auto step = std::uint32_t(shown.size());
        if (step == 20) enemy.Become("attack");
        if (step % 170 == 100) enemy.engine.distance = 1.0f;
        if (step % 170 == 151) enemy.engine.distance = 30.0f;
        if (step % 210 == 200) enemy.Hit();
        if (index > 0 && MutantOn("script-skipped-in-extra-steps")) {
            shown.push_back(shown.back());
            return;
        }
        if (index > 0 && MutantOn("script-twice-in-extra-steps")) enemy.Next();
        const std::size_t before = enemy.engine.sounds.size();
        const PhasingScript::Frame frame = enemy.Next();
        if (index > 0 && MutantOn("sound-event-twice") && enemy.engine.sounds.size() > before) enemy.engine.sounds.push_back(enemy.engine.sounds.back());
        shown.push_back({frame.drawn, frame.glow, enemy.engine.sounds.size(), enemy.engine.visibility_calls});
    };
    while (shown.size() < Long) engine.Run(1, rate.load());
    engine.on_step = {};
    return shown;
}

std::string SameMutant(const Game& game) {
    for (const float steps : {Enhanced, Original}) {
        std::vector<Shown> reference;
        for (const Rate& rate : Rates) {
            if (rate.steps != steps) continue;
            const std::vector<Shown> shown = PlayMutant(game, rate);
            if (reference.empty()) {
                reference = shown;
                if (reference.back().sounds < 6 || reference.back().calls < 4) return "the enemy does too little";
                continue;
            }
            for (std::size_t i = 0; i < shown.size(); ++i) {
                if (shown[i].sounds != reference[i].sounds) return Text("%zu sound events instead of %zu at step %zu, %s", shown[i].sounds, reference[i].sounds, i, rate.name);
                if (shown[i] != reference[i]) return Text("another picture at step %zu, %s", i, rate.name);
            }
        }
    }
    return {};
}

/// The videos keep their own clock: nothing of the player reads the stepper or a step.
void Videos() {
    std::ifstream in{std::string{ALN_SOURCE_DIR} + "/gpu/shadps4/core/libraries/avplayer/avplayer_source.cpp", std::ios::binary};
    std::stringstream text;
    text << in.rdbuf();
    CHECK(text.str().find("std::chrono::high_resolution_clock::now()") != std::string::npos);
    for (const char* word : {"stepper", "step_recovery", "runtime_tsc"}) CHECK_SEEN(text.str().find(word) == std::string::npos, word);
}

struct Property {
    const char* name;
    std::string (*check)(const Game&);
};
constexpr Property Physics{"the Havok world is updated once in every step, by the step's own length", PhysicsSteps};
constexpr Property Mutant{"the Phasing Mutant's script does the same in the same steps at every frame rate", SameMutant};

} // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const bool report = argc == 3 && std::string{argv[1]} == "--report" && std::string{argv[2]} == "ALN-M6M8EG";
    if (argc > 1 && !report) {
        std::puts("usage: aln-bugreports06-original-tests [--report ALN-M6M8EG]");
        return 2;
    }
    Videos();
    for (const char* build : Builds) {
        if (report && std::string{build} != Builds[0]) continue;
        const CheckedInput input{build};
        const auto image = BuildImage(build);
        std::vector<std::uint8_t> block;
        const bool data = !image.empty() && LoadBlock(build, block);
        CHECK_SEEN(data, "UNAVAILABLE GAME DATA: build/image/.../boot.bin or game/prepared/.../stream.dat");
        if (!data) continue;
        Game game{build, std::make_unique<Engine>(build, image, ALN_GAMEPLAY_FPS_ENHANCED), nullptr, nullptr};
        CHECK(game.engine->installed);
        if (!game.engine->installed) continue;
        game.step = std::make_unique<GameStep>(*game.engine);
        const auto& site = *std::find_if(std::begin(PhasingScript::Sites), std::end(PhasingScript::Sites), [&](const auto& s) { return game.build == s.build; });
        game.script = std::make_unique<PhasingScript::Script>(site, "the game's", block);
        std::map<std::string, std::string> baselines;
        for (const Property& property : {Physics, Mutant}) baselines[property.name] = CheckProperty(property.name, [&] { return property.check(game); });
        const std::pair<Property, CounterProof> proofs[] = {
            {Physics, {"physics-twice", "", "physics updates in"}},
            {Physics, {"physics-once-a-frame", "", "physics updates in"}},
            {Physics, {"physics-another-delta", "", "a physics update of"}},
            {Physics, {"step-length-changed", "", "a physics update of"}},
            {Physics, {"original-at-60", "", "a physics update of"}},
            {Physics, {"recovery-off", "", "the physics run at"}},
            {Mutant, {"script-twice-in-extra-steps", "", " at step "}},
            {Mutant, {"script-skipped-in-extra-steps", "", " at step "}},
            {Mutant, {"sound-event-twice", "", "sound events instead of"}},
        };
        for (auto [property, proof] : proofs) {
            proof.property = property.name;
            CheckMutant(proof, baselines.at(property.name), [&] {
                const ActiveMutant mutant{proof.mutant};
                return property.check(game);
            });
        }
    }
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
