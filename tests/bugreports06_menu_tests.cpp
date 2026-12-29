// ALN-M6M8EG: menus, loading and the title at 30 FPS (Original) and at 60. The game's own frame rate calls and stepper of
// each prepared build run with the port's patches, under the frame limits and frame generation of the report.
//   aln-bugreports06-menu-tests [--report ALN-M6M8EG]
#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>

#include "aln_frame_limit.h"
#include "aln_frame_rate_choice.h"
#include "bugreports06_engine.h"

int mutant_on(const char* id) {
    return MutantOn(id);
}
int most_extra_steps(int in_the_source) {
    return g_most_extra < 0 ? in_the_source : g_most_extra;
}

namespace {

using namespace m6m8eg;
namespace fr = aln::frame_rate;

std::string Text(const char* format, auto... values) {
    char text[256];
    std::snprintf(text, sizeof(text), format, values...);
    return text;
}

/// The guest's flips under a limit of new frames a second from outside: a Steam frame limit, a display, frame generation.
Load Limited(const Engine& engine, double limit, double render = 0.004) {
    Load load;
    load.render = [render](double) { return render; };
    load.flip = [&engine, limit, last = std::int64_t(-10), shown = 0.0](double, double ready) mutable {
        std::int64_t next = std::max(std::int64_t(std::ceil(ready / Vblank - 1e-6)), last + engine.FlipRate() + 1);
        last = next;
        double done = double(next) * Vblank;
        if (limit > 0.0) done = std::max(done, shown + 1.0 / limit);
        shown = done;
        last = std::max(last, std::int64_t(std::floor(done / Vblank + 1e-6)));
        return done;
    };
    return load;
}

enum class Scene { Menu, Loading, Gameplay };
void Enter(Engine& engine, Scene scene) {
    engine.ScriptSetFps(scene == Scene::Gameplay ? Original : Enhanced);
}

struct Setup {
    std::unique_ptr<Engine> engine;
    int gameplay;
};

Setup Start(const std::string& build, const std::vector<std::uint8_t>& image, const char* setting) {
    const int gameplay = aln_parse_gameplay_frame_rate(setting);
    Setup setup{std::make_unique<Engine>(build, image, gameplay), gameplay};
    setup.engine->Restart();
    setup.engine->Startup();
    return setup;
}

struct Game {
    std::string build;
    std::vector<std::uint8_t> image;
};

/// The engine's rate after its start, in the front end, on a loading screen and in a mission.
std::string Rates(const Game& game) {
    for (const auto& [setting, rate] : {std::pair{"30", Original}, std::pair{"60", Enhanced}}) {
        const Setup setup = Start(game.build, game.image, setting);
        Engine& engine = *setup.engine;
        if (!engine.installed) return "not installed";
        if (engine.rate_changes != 1) return "the start sets no rate";
        if (engine.rate != rate) return Text("%s starts at %.2f", setting, engine.rate);
        for (const auto& [scene, name] : {std::pair{Scene::Menu, "a menu"}, std::pair{Scene::Loading, "a loading screen"},
                                          std::pair{Scene::Gameplay, "a mission"}, std::pair{Scene::Menu, "the menu after it"}}) {
            Enter(engine, scene);
            if (engine.rate != rate) return Text("%s runs %s at %.2f", setting, name, engine.rate);
        }
        if (engine.FlipRate() != (rate == Original ? 1 : 0)) return "the display flips at another rate";
    }
    return {};
}

/// What a menu shows for a time ends when that time has passed, also with 30 new frames a second at most.
std::string MenuTimes(const Game& game) {
    for (const char* setting : {"30", "60"}) {
        for (const double limit : {0.0, 30.0}) {
            const Setup setup = Start(game.build, game.image, setting);
            Engine& engine = *setup.engine;
            Enter(engine, Scene::Menu);
            engine.Run(1.0, Limited(engine, limit));
            for (const double length : {0.1, 0.25, 0.5, 1.0, 2.0, 5.0, 10.0, 30.0, 60.0}) {
                double shown = 0.0, ended = 0.0;
                const double start = engine.now;
                engine.on_step = [&](int, float seconds) {
                    shown += double(seconds);
                    if (!ended && shown >= length - 1e-3) ended = engine.now;
                };
                engine.Run(length * 2.2 + 0.2, Limited(engine, limit));
                const double took = ended - start;
                if (!ended || std::abs(took - length) > 0.07 + 0.006 * length) {
                    return Text("%.2f s of a menu at %s take %.2f s with %.0f new frames a second", length, setting, ended ? took : -1.0, limit);
                }
            }
        }
    }
    return {};
}

/// Title, menus, loading and missions a thousand times.
std::string Transitions(const Game& game) {
    for (const char* setting : {"30", "60"}) {
        const Setup setup = Start(game.build, game.image, setting);
        Engine& engine = *setup.engine;
        const Load load = Limited(engine, 0.0);
        const float rate = engine.rate;
        double seconds = 0.0, simulated = 0.0;
        for (int i = 0; i < 1000; ++i) {
            Enter(engine, i % 4 == 2 ? Scene::Gameplay : i % 4 == 1 ? Scene::Loading : Scene::Menu);
            const Outcome o = engine.Run(0.3 + 0.01 * (i % 17), load);
            if (engine.rate != rate) return Text("%.2f after %d transitions at %s", engine.rate, i + 1, setting);
            if (o.most > 1) return Text("%d steps in a frame after a transition at %s", o.most, setting);
            seconds += o.seconds;
            simulated += o.simulated;
        }
        if (std::abs(simulated / seconds - 1.0) > 0.002) return Text("%.2f%% speed over the transitions at %s", 100 * simulated / seconds, setting);
    }
    return {};
}

/// Changed code is refused and nothing of it is written.
std::string Refusals(const Game& game) {
    const AlnFrameRatePatch& site = RateSite(game.build);
    std::vector<std::uint8_t> image = game.image;
    char error[200];
    for (const std::uint32_t at : {site.offset + 2, site.offset + 0x30, site.startup + 1, site.startup + 20}) {
        for (const int fps : {ALN_GAMEPLAY_FPS_ORIGINAL, ALN_GAMEPLAY_FPS_ENHANCED}) {
            if (fps == ALN_GAMEPLAY_FPS_ENHANCED && at >= site.startup) continue; // it does not touch the start
            image[at] ^= 0x10;
            const bool applied = aln_apply_gameplay_frame_rate(image.data(), image.size(), &site, fps, error, sizeof(error)) != 0;
            const bool written = image[site.offset] != game.image[site.offset] || (at != site.startup + 1 && image[site.startup + 1] != game.image[site.startup + 1]);
            if (applied || written) return Text("changed code at %#x is patched", at);
            image[at] ^= 0x10;
        }
    }
    for (const FrameRateSites& other : RateSites) {
        if (game.build == other.build) continue;
        if (aln_apply_gameplay_frame_rate(image.data(), image.size(), &other.patch, 30, error, sizeof(error))) return "another build's sites are patched";
    }
    return image == game.image ? std::string{} : "a refused patch wrote something";
}

/// Each choice of the one setting, and what it gives a player in menus and in play.
std::string Choices(const Game& game) {
    for (const fr::Choice& choice : fr::kChoices) {
        const std::string saved = std::to_string(choice.gameplay);
        const Setup setup = Start(game.build, game.image, saved.c_str());
        Engine& engine = *setup.engine;
        const float expected = std::string{choice.id} == "30" ? Original : Enhanced;
        for (const Scene scene : {Scene::Menu, Scene::Gameplay, Scene::Menu}) {
            Enter(engine, scene);
            if (engine.rate != expected) return Text("%s runs at %.2f", choice.label, engine.rate);
            const Outcome o = engine.Run(10, Limited(engine, 0.0));
            if (std::abs(o.Speed() - 100.0) > 0.4) return Text("%s runs at %.1f%% speed", choice.label, o.Speed());
        }
    }
    return {};
}

struct Place {
    const char* name;
    const char* setting;
    double real;   ///< new frames a second it lets through, 0: no limit
    int generated; ///< presents a frame with frame generation
};
constexpr Place Places[] = {
    {"Deck, Gamescope 90 Hz, no limit, 30 FPS", "30", 0, 1},  {"Deck, Gamescope 90 Hz, no limit, 60 FPS", "60", 0, 1},
    {"Deck, limit 60, 30 FPS", "30", 60, 1},                  {"Deck, limit 60, 60 FPS", "60", 60, 1},
    {"Deck, limit 60 with 2x generation, 30 FPS", "30", 30, 2}, {"Deck, limit 60 with 2x generation, 60 FPS", "60", 30, 2},
    {"Deck, limit 60 with 3x generation, 30 FPS", "30", 20, 3}, {"Deck, limit 60 with 3x generation, 60 FPS", "60", 20, 3},
    {"Deck, limit 90 with 2x generation, 30 FPS", "30", 45, 2}, {"Deck, limit 90 with 2x generation, 60 FPS", "60", 45, 2},
    {"Deck, limit 90 with 3x generation, 30 FPS", "30", 30, 3}, {"Deck, limit 90 with 3x generation, 60 FPS", "60", 30, 3},
    {"Deck, limit 40, 30 FPS", "30", 40, 1},                  {"Deck, limit 40, 60 FPS", "60", 40, 1},
    {"Deck, limit 30, 30 FPS", "30", 30, 1},                  {"Deck, limit 30, 60 FPS", "60", 30, 1},
    {"PC, display 144 Hz, Unlimited", "60", 0, 1},
};

Outcome PlayAt(const Game& game, const Place& place, Scene scene) {
    const Setup setup = Start(game.build, game.image, place.setting);
    Enter(*setup.engine, scene);
    return setup.engine->Run(60, Limited(*setup.engine, place.real));
}

std::string Limits(const Game& game) {
    for (const Place& place : Places) {
        for (const Scene scene : {Scene::Menu, Scene::Gameplay}) {
            const Outcome o = PlayAt(game, place, scene);
            const bool original = std::string{place.setting} == "30";
            // Generated frames are presents, never frames or steps of the game.
            const double rate = original ? 29.97 : 59.94;
            const double counted = MutantOn("generated-frames-are-steps") ? 100.0 * o.Fps() * place.generated / rate : o.Speed();
            if (counted < 99.0) return Text("%.1f%% speed: %s, %s", counted, scene == Scene::Menu ? "menu" : "mission", place.name);
            if (counted > 100.4) return Text("too fast, %.1f%%: %s", counted, place.name);
        }
    }
    return {};
}

/// Table 2 of the report, for a limit that holds the game itself. "Before" is version 0.3.0.
void Table(const Game& game) {
    std::puts("  where | menu: new FPS, speed, steps dropped a minute before -> after | mission: before -> after");
    for (const Place& place : Places) {
        std::string line = std::string{"  "} + place.name;
        for (const Scene scene : {Scene::Menu, Scene::Gameplay}) {
            Outcome before;
            {
                const ActiveMutant old{"original-menus-stay-at-60"};
                g_most_extra = 0;
                before = PlayAt(game, place, scene);
                g_most_extra = -1;
            }
            const Outcome after = PlayAt(game, place, scene);
            line += Text(" | %.1f, %.1f%%, %llu -> %.1f, %.1f%%, %llu", before.Fps(), before.Speed(), (unsigned long long)before.dropped, after.Fps(),
                         after.Speed(), (unsigned long long)after.dropped);
            if (place.real == 30 && place.generated == 2 && scene == Scene::Menu) {
                CHECK_SEEN(std::abs(before.Speed() - 50.0) < 0.3 && before.dropped > 1790, line); // the last five minutes of the report's log
                CHECK_SEEN(after.Speed() > 99.0, line);
            }
        }
        std::puts(line.c_str());
    }
}

/// The line of the log for what kept the game below its rate: the report's own minutes and the other causes.
std::string LimitLine() {
    using AlnFrameLimit::Find;
    using AlnFrameLimit::Limit;
    const AlnFrameLimit::Window menu{.seconds = 60, .new_fps = 30.0, .target_fps = 59.94, .present_wait_seconds = 55.9, .gpu_wait_share = 0.05, .stepper_seconds = 2.6};
    if (Find(menu) != Limit::Presentation) return "the report's menus are not told as limited from outside";
    auto at = menu;
    at.target_fps = 29.97;
    if (Find(at) != Limit::None || !AlnFrameLimit::Line(at).empty()) return "a game at its rate has a limit";
    at = menu;
    at.gpu_wait_share = 0.6;
    if (Find(at) != Limit::Gpu) return "a slow GPU is told as something else";
    at.stepper_seconds = 45;
    if (Find(at) != Limit::Simulation) return "costly steps are told as something else";
    at = menu;
    at.present_wait_seconds = 3;
    if (Find(at) != Limit::Unknown) return "a guess is told as a reason";
    at.new_fps = 0;
    if (Find(at) != Limit::None) return "a game that draws nothing has a limit";
    return AlnFrameLimit::Line(menu).find("likely presentation") == std::string::npos ? "the line names no reason" : std::string{};
}

/// The production files use what is tested here.
void Wiring() {
    const auto read = [](const char* path) {
        std::ifstream in{std::string{ALN_SOURCE_DIR} + "/" + path, std::ios::binary};
        std::stringstream text;
        text << in.rdbuf();
        std::string all = text.str();
        std::erase(all, '\r');
        return all;
    };
    const std::string profile = read("launcher/game_profile.cpp"), loader = read("src/loader.c");
    for (const FrameRateSites& s : RateSites) {
        CHECK_SEEN(profile.find(Text("{0x%x, {0x48, 0x8b, 0x47, 0x28}, {0x31, 0xc0, 0xc3, 0x90}, 0x%x}", s.patch.offset, s.patch.startup)) != std::string::npos, s.build);
    }
    const std::size_t rate = loader.find("const int gameplay_fps = aln_gameplay_frame_rate(settings_file);");
    const std::size_t enable = loader.find("stepper_recovery_enable(1);");
    const std::size_t install = loader.find("stepper_diag_install(image,size,build_key");
    CHECK(rate < enable && enable < install && install != std::string::npos);
    const std::string driver = read("gpu/shadps4/core/libraries/videoout/driver.cpp");
    CHECK(driver.find("AlnFrameLimit::Line({") != std::string::npos);
    CHECK(driver.find("stepper_recovery_format(&steps, stepper_recovery_enabled(), seconds, stepper, sizeof(stepper))") != std::string::npos);
    // Recovery reads no setting of its own and knows nothing of cheats, characters or the network.
    const std::string recovery = read("src/step_recovery.c") + read("src/step_recovery.h");
    for (const char* word : {"getenv", "settings", "cheat", "integrity", "lobby", "savedata"}) CHECK_SEEN(recovery.find(word) == std::string::npos, word);
}

struct Property {
    const char* name;
    std::string (*check)(const Game&);
};
constexpr Property AllRates{"the setting decides the rate of the whole game", Rates};
constexpr Property Times{"menus keep their times", MenuTimes};
constexpr Property AllTransitions{"a thousand transitions keep the rate and the speed", Transitions};
constexpr Property Changed{"changed code is refused", Refusals};
constexpr Property EveryChoice{"every choice of Frame rate plays at normal speed", Choices};
constexpr Property Outside{"frame limits and generated frames leave the game its speed", Limits};

} // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const bool report = argc == 3 && std::string{argv[1]} == "--report" && std::string{argv[2]} == "ALN-M6M8EG";
    if (argc > 1 && !report) {
        std::puts("usage: aln-bugreports06-menu-tests [--report ALN-M6M8EG]");
        return 2;
    }
    Wiring();
    CheckProperty("the log names what limits the frames", LimitLine);
    for (const char* build : Builds) {
        if (report && std::string{build} != Builds[0]) continue;
        const CheckedInput input{build};
        const Game game{build, BuildImage(build)};
        CHECK_SEEN(!game.image.empty(), "UNAVAILABLE GAME DATA: build/image/.../boot.bin");
        if (game.image.empty()) continue;
        std::printf("%s\n", build);
        std::map<std::string, std::string> baselines;
        for (const Property& property : {AllRates, Times, AllTransitions, Changed, EveryChoice, Outside}) {
            baselines[property.name] = CheckProperty(property.name, [&] { return property.check(game); });
        }
        if (game.build == Builds[0]) Table(game);
        const std::pair<Property, CounterProof> proofs[] = {
            {AllRates, {"original-menus-stay-at-60", "", "30 starts at 59.94"}},
            {AllRates, {"startup-stays-at-60", "", "30 starts at 59.94"}},
            {AllRates, {"loading-and-menus-ask-for-60", "", "30 runs a menu at 59.94"}},
            {AllRates, {"enhanced-runs-at-30", "", "60 starts at 29.97"}},
            {AllRates, {"setting-ignored", "", "60 starts at 29.97"}},
            {Times, {"original-menus-stay-at-60", "", "s of a menu at 30 take"}},
            {Times, {"wrong-rate", "", "s of a menu at 30 take"}},
            {AllTransitions, {"loading-and-menus-ask-for-60", "", "after 1 transitions at 30"}},
            {EveryChoice, {"setting-ignored", "", "60 FPS runs at 29.97"}},
            {EveryChoice, {"runs-ahead", "", "% speed"}},
            {Outside, {"original-menus-stay-at-60", "", "% speed: menu"}},
            {Outside, {"recovery-off", "", "% speed: menu"}},
            {Outside, {"generated-frames-are-steps", "", "too fast"}},
            {Changed, {"startup-not-checked", "", "is patched"}},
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
