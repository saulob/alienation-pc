// ALN-M6M8EG: what several steps in one frame mean for a game in play. The steps come from the stepper of each prepared
// build and the buttons through its controller update and the port's mouse. The mission itself is a model: it follows the
// order of the game's step (input, network, world, network) and stands for whatever the scripts do in one.
//   aln-bugreports06-simulation-tests [--report ALN-M6M8EG]
#include <algorithm>
#include <cstdio>
#include <deque>
#include <map>

#include "aln_mouse_input.h"
#include "bugreports06_engine.h"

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

struct Game {
    std::string build;
    std::unique_ptr<Engine> engine;
    int buttons[16] = {}; ///< the game's number of each pad button bit
};

enum Bit { Grenade = 9, Dash = 12, Reload = 13, Buy = 14, Fire = 15, Weapon = 10 };

/// One step's buttons as the game's own controller code gives them.
struct Buttons {
    bool down[16] = {}, pressed[16] = {};
};
Buttons ReadButtons(const Game& game, Pad& pad) {
    Buttons b;
    for (const int bit : {Grenade, Dash, Reload, Buy, Fire, Weapon}) {
        b.down[bit] = pad.Down(game.buttons[bit]);
        b.pressed[bit] = pad.Pressed(game.buttons[bit]);
    }
    return b;
}

/// A mission in whole numbers, so that two runs are the same or not. A fault does its work only in the second and third
/// step of a frame, as a mistake of the recovery would.
struct Mission {
    static constexpr int StepsLong = 3300, SpawnEvery = 45;
    struct Enemy {
        int at, health, thought;
        bool operator==(const Enemy&) const = default;
    };
    struct Shot {
        int at, age;
        bool operator==(const Shot&) const = default;
    };
    int step = 0, clock = 0, player = 0, dash = 0, dash_wait = 0, fire_wait = 0, reload = 0, ammo = 30, grenades = 40, weapon = 0;
    int money = 1000, health = 100000, damage = 0, animation = 0, sounds = 0, kills = 0, xp = 0, spawned = 0;
    int started = 0, ended = 0, saves = 0, results = 0, slow = 0;
    unsigned random = 12345;
    std::vector<Enemy> enemies;
    std::vector<Shot> shots;
    bool operator==(const Mission&) const = default;

    void Hit(Enemy& enemy, int by, bool extra) {
        const int times = extra && MutantOn("damage-twice") ? 2 : 1;
        enemy.health -= by * times;
        damage += by * times;
        sounds += extra && MutantOn("sound-twice") ? 2 : 1;
    }

    void Step(const Buttons& b, bool extra) {
        const auto times = [extra](const char* fault) { return extra && MutantOn(fault) ? 2 : 1; };
        if (step >= StepsLong) return;
        if (step == 10) started += times("mission-starts-twice");
        ++step;
        clock += extra && MutantOn("mission-clock-stops") ? 0 : 1;
        animation += times("animation-faster");
        const bool slow_motion = step > 1200 && step <= 1500;
        const int moved = slow_motion && !(extra && MutantOn("slow-motion-recovered")) ? 1 : 4;
        slow += slow_motion ? moved : 0;
        dash_wait -= dash_wait > 0;
        fire_wait -= fire_wait > 0 && !(extra && MutantOn("cooldown-stops"));
        if (reload && --reload == 0) ammo = 30;
        if (b.pressed[Dash] && !dash_wait) dash = 12, dash_wait = 60;
        player += moved * (dash ? 3 : 1);
        dash -= dash > 0;
        weapon = (weapon + b.pressed[Weapon]) % 4;
        if (b.pressed[Buy] && money >= 10) money -= 10;
        if (b.pressed[Reload] && !reload) reload = 40;
        if (b.pressed[Grenade] && grenades) {
            --grenades;
            for (Enemy& enemy : enemies) Hit(enemy, 25, extra);
        }
        if (b.down[Fire] && !fire_wait && ammo && !reload) {
            --ammo;
            fire_wait = 6;
            shots.push_back({0, 0});
        }
        if (step % SpawnEvery == 0) {
            for (int i = 0; i < times("spawn-twice"); ++i) {
                random = random * 1103515245u + 12345u;
                enemies.push_back({300 + int(random >> 16 & 255), 60, 0});
                ++spawned;
            }
        }
        for (Enemy& enemy : enemies) {
            for (int i = 0; i < times("ai-twice"); ++i) {
                if (++enemy.thought % 3 == 0) enemy.at = std::max(0, enemy.at - 5);
                if (enemy.at == 0 && enemy.thought % 30 == 0) health -= 3;
            }
        }
        for (Shot& shot : shots) {
            shot.at += 24;
            ++shot.age;
            if (extra && MutantOn("shot-without-collision")) continue;
            for (Enemy& enemy : enemies) {
                if (enemy.health > 0 && shot.age < 100 && enemy.at <= shot.at && enemy.at > shot.at - 24) {
                    Hit(enemy, 10, extra);
                    shot.age = 100;
                }
            }
        }
        std::erase_if(shots, [](const Shot& shot) { return shot.age >= 40; });
        const int dead = int(std::erase_if(enemies, [](const Enemy& enemy) { return enemy.health <= 0; }));
        kills += dead * times("kills-twice");
        xp += dead * 150 * times("xp-twice");
        if (step == StepsLong) {
            ended += times("mission-ends-twice");
            ++results;
            saves += times("save-twice");
        }
    }
};

struct Rate {
    const char* name;
    std::function<Load()> load;
};
Load Changing() {
    Load load = Paced(60);
    load.flip = [n = 0](double start, double ready) mutable {
        constexpr double Fps[] = {60, 33, 41, 60, 28, 52, 24, 37};
        return std::max(ready, start + 1.0 / Fps[++n / 7 % 8]);
    };
    return load;
}
Load Interrupted() {
    Load load = Paced(60);
    load.flip = [n = 0](double start, double ready) mutable { return std::max(ready, start + (++n % 200 ? 1.0 / 45 : 0.7)); };
    return load;
}
const Rate Slower[] = {
    {"55 FPS", [] { return Paced(55); }}, {"50 FPS", [] { return Paced(50); }}, {"45 FPS", [] { return Paced(45); }},
    {"40 FPS", [] { return Paced(40); }}, {"35 FPS", [] { return Paced(35); }}, {"30 FPS", [] { return Paced(30); }},
    {"25 FPS", [] { return Paced(25); }}, {"20 FPS", [] { return Paced(20); }}, {"15 FPS", [] { return Paced(15); }}, {"changing rates", Changing},
    {"stalls of 700 ms", Interrupted},
};

struct Played {
    Mission mission;
    Outcome outcome;
};
/// The same buttons in the same steps, whatever the frames.
Played PlaySteps(const Game& game, Load load) {
    Engine& engine = *game.engine;
    engine.Restart();
    engine.SetStep(Enhanced);
    Pad pad{engine};
    Played played;
    int step = 0;
    pad.buttons = [&] {
        const auto held = [&](Bit bit, int every, int from, int length) { return (step + every - from) % every < length ? 1u << bit : 0u; };
        return held(Fire, 90, 5, 50) | held(Grenade, 210, 60, 1) | held(Dash, 130, 7, 3) | held(Reload, 400, 200, 2) | held(Buy, 170, 9, 4) | held(Weapon, 77, 30, 2);
    };
    engine.on_step = [&](int index, float) {
        ++step;
        pad.Update();
        played.mission.Step(ReadButtons(game, pad), index > 0);
    };
    played.outcome = engine.Run(1, load);
    while (played.mission.step < Mission::StepsLong) played.outcome = engine.Run(1, load);
    return played;
}

std::string Difference(const Mission& a, const Mission& b) {
    const std::pair<const char*, int Mission::*> fields[] = {
        {"mission starts", &Mission::started}, {"mission ends", &Mission::ended}, {"saves", &Mission::saves}, {"mission clock", &Mission::clock},
        {"spawns", &Mission::spawned}, {"slow motion", &Mission::slow}, {"animation", &Mission::animation}, {"damage", &Mission::damage},
        {"kills", &Mission::kills}, {"XP", &Mission::xp}, {"sounds", &Mission::sounds}, {"ammo", &Mission::ammo}, {"health", &Mission::health},
    };
    for (const auto& [name, field] : fields) {
        if (a.*field != b.*field) return Text("%s: %d instead of %d", name, b.*field, a.*field);
    }
    return a == b ? std::string{} : "another state";
}

std::string SameMission(const Game& game) {
    const Mission reference = PlaySteps(game, Paced(60)).mission;
    if (reference.kills < 20 || reference.damage < 1000 || reference.dash_wait == 0 || reference.grenades == 40) return "the mission does too little";
    for (const Rate& rate : Slower) {
        const Played played = PlaySteps(game, rate.load());
        if (played.outcome.wrong_length || played.outcome.wrong_order) return Text("steps that are not the game's at %s", rate.name);
        if (const std::string seen = Difference(reference, played.mission); !seen.empty()) return seen + " at " + rate.name;
    }
    return {};
}

/// Buttons as a hand gives them, in time: each counts once, stays down as long as it is held and is let go.
struct Hand {
    struct Event {
        double at;
        int input; ///< ALN_MOUSE_*, or Block
        bool down;
    };
    static constexpr int Blocked = 100;
    std::vector<Event> events;
    int clicks = 0, grenades = 0, purchases = 0, notches = 0;
    std::vector<std::pair<double, double>> bought;

    void Press(double at, double length, int input) {
        events.push_back({at, input, true});
        events.push_back({at + length, input, false});
    }
};
Hand Script() {
    Hand hand;
    double t = 11.0;
    for (int i = 0; i < 40; ++i, ++hand.clicks) hand.Press(t += 0.171, 0.004 + 0.002 * (i % 12), ALN_MOUSE_LEFT); // some start and end in one frame
    for (int i = 0; i < 8; ++i, hand.clicks += 2) { // double clicks
        hand.Press(t += 0.4, 0.03, ALN_MOUSE_LEFT);
        hand.Press(t += 0.15, 0.03, ALN_MOUSE_LEFT);
    }
    for (int i = 0; i < 12; ++i, ++hand.grenades) hand.Press(t += 0.223, 0.09, ALN_MOUSE_RIGHT);
    for (int i = 0; i < 12; ++i, ++hand.notches) hand.events.push_back({t += 0.131, ALN_MOUSE_WHEEL_UP, true});
    hand.Press(t += 0.5, 1.0, ALN_MOUSE_LEFT); // held, and the window loses its focus with it down
    hand.events.push_back({t + 0.5, Hand::Blocked, true});
    hand.events.push_back({t + 1.2, Hand::Blocked, false});
    ++hand.clicks;
    t += 2.0;
    for (int i = 0; i < 10; ++i, ++hand.purchases) hand.bought.push_back({t += 0.31, t + 0.12}); // a controller
    std::stable_sort(hand.events.begin(), hand.events.end(), [](const auto& a, const auto& b) { return a.at < b.at; });
    return hand;
}

std::string Inputs(const Game& game) {
    const Hand hand = Script();
    Engine& engine = *game.engine;
    for (const double fps : {60.0, 55.0, 50.0, 45.0, 40.0, 35.0, 30.0, 25.0, 20.0, 15.0}) {
        engine.Restart();
        engine.SetStep(Enhanced);
        Pad pad{engine};
        AlnMouseInput::State mouse;
        std::size_t next = 0;
        int index = 0, clicks = 0, releases = 0, grenades = 0, purchases = 0, notches = 0, most_steps = 0;
        double aim = 0, late = 0, clicked_at = 0;
        bool was_down = false, aim_ran = false;
        pad.buttons = [&] {
            const auto ms = std::uint64_t(engine.now * 1000.0);
            for (; next < hand.events.size() && hand.events[next].at <= engine.now; ++next) {
                const Hand::Event& e = hand.events[next];
                const auto at = std::uint64_t(e.at * 1000.0);
                if (e.input == Hand::Blocked) mouse.Block(e.down);
                else if (e.input == ALN_MOUSE_WHEEL_UP) mouse.Wheel(true, MutantOn("wheel-twice") ? 2 : 1, at);
                else if (!(e.input == ALN_MOUSE_LEFT && !e.down && MutantOn("button-stuck"))) mouse.Button(e.input, e.down, at);
                if (e.input == ALN_MOUSE_LEFT && e.down) clicked_at = e.at;
            }
            mouse.Aim(128, 128, false, true, ms);
            const std::uint32_t down = mouse.Sample(true, ms);
            std::uint32_t buttons = 0;
            if (down >> ALN_MOUSE_LEFT & 1) buttons |= 1u << Fire;
            if (down >> ALN_MOUSE_RIGHT & 1) buttons |= 1u << Grenade;
            if (down >> ALN_MOUSE_WHEEL_UP & 1) buttons |= 1u << Weapon;
            for (const auto& [from, to] : hand.bought) buttons |= engine.now >= from && engine.now < to ? 1u << Buy : 0u;
            return index > 0 && MutantOn("held-lost-in-an-extra-step") ? 0u : buttons;
        };
        engine.on_step = [&](int i, float) {
            index = i;
            most_steps = std::max(most_steps, i + 1);
            if (i == 0 || !MutantOn("pad-read-once-a-frame")) pad.Update();
            const Buttons b = ReadButtons(game, pad);
            if (b.pressed[Fire]) {
                ++clicks;
                late = std::max(late, engine.now - clicked_at);
            }
            releases += was_down && !b.down[Fire];
            was_down = b.down[Fire];
            grenades += b.pressed[Grenade];
            purchases += b.pressed[Buy];
            notches += b.pressed[Weapon];
            const double cursor = engine.now * 100.0; // the aim is where the cursor is, however often it is looked at
            aim = i > 0 && MutantOn("aim-adds-up") ? aim + cursor : cursor;
            aim_ran = aim_ran || aim != cursor;
        };
        engine.Run(hand.bought.back().second + 1.0 - engine.now, Paced(fps));
        if (aim_ran) return Text("the aim moved more than the mouse at %.0f FPS", fps);
        if (most_steps != std::min(4, int(std::ceil(59.94 / fps - 0.01)))) return Text("%d steps in a frame at %.0f FPS", most_steps, fps);
        if (clicks != hand.clicks) return Text("%d of %d clicks at %.0f FPS", clicks, hand.clicks, fps);
        if (releases != clicks) return Text("%d clicks and %d releases at %.0f FPS", clicks, releases, fps);
        if (grenades != hand.grenades) return Text("%d of %d grenades at %.0f FPS", grenades, hand.grenades, fps);
        if (purchases != hand.purchases) return Text("%d of %d purchases at %.0f FPS", purchases, hand.purchases, fps);
        if (notches != hand.notches) return Text("%d of %d wheel notches at %.0f FPS", notches, hand.notches, fps);
        if (late > 1.0 / fps + 0.003) return Text("a click counts after %.1f ms at %.0f FPS", late * 1e3, fps);
    }
    return {};
}

/// Four controllers, each read once a step: no button is another player's.
std::string FourPads(const Game& game) {
    Engine& engine = *game.engine;
    for (const double fps : {60.0, 35.0, 20.0}) {
        engine.Restart();
        engine.SetStep(Enhanced);
        std::vector<std::unique_ptr<Pad>> pads;
        int pressed[4] = {}, expected[4] = {};
        for (int i = 0; i < 4; ++i) {
            const double every = 0.4 + 0.1 * i;
            pads.push_back(std::make_unique<Pad>(engine));
            pads[i]->buttons = [&engine, every] { return std::fmod(engine.now, every) < 0.15 ? 1u << Buy : 0u; };
            expected[i] = int(20.0 / every);
        }
        engine.on_step = [&](int, float) {
            for (int i = 0; i < 4; ++i) {
                pads[i]->Update();
                pressed[i] += pads[MutantOn("another-players-pad") ? 0 : i]->Pressed(game.buttons[Buy]);
            }
        };
        engine.Run(20, Paced(fps));
        for (int i = 0; i < 4; ++i) {
            if (std::abs(pressed[i] - expected[i]) > 1) return Text("player %d: %d of %d presses at %.0f FPS", i + 1, pressed[i], expected[i], fps);
        }
    }
    return {};
}

/// Two computers. A step sends its packet at its end and the other one takes what has arrived at the start of its own.
std::string Online(const Game& game) {
    struct Side {
        std::vector<double> sent; ///< the time of step n + 1
    };
    const auto play = [&](const Load& load) {
        Engine& engine = *game.engine;
        engine.Restart();
        engine.SetStep(Enhanced);
        Side side;
        engine.on_step = [&](int index, float) {
            side.sent.push_back(engine.now);
            if (index > 0 && MutantOn("packet-twice")) side.sent.push_back(engine.now);
        };
        engine.Run(60, load);
        return side;
    };
    const std::pair<double, double> pairs[] = {{60, 60}, {60, 35}, {35, 60}, {30, 60}, {60, 30}, {25, 30}, {35, 45}, {60, 0}, {0, 0}};
    for (const auto& [host_fps, client_fps] : pairs) {
        const Side host = play(host_fps ? Paced(host_fps) : Changing()), client = play(client_fps ? Paced(client_fps) : Changing());
        const std::string who = Text("host %.0f, client %.0f FPS", host_fps, client_fps);
        const int apart = int(host.sent.size()) - int(client.sent.size());
        for (const Side* side : {&host, &client}) {
            const double rate = double(side->sent.size()) / 60.0;
            if (rate > 60.2) return Text("%.1f packets a second: ", rate) + who;
        }
        if (std::abs(apart) > 30) return Text("%d steps apart after a minute: ", std::abs(apart)) + who;
        std::size_t taken = 0, most_at_once = 0;
        double oldest = 0.0;
        for (const double now : client.sent) {
            const std::size_t before = taken;
            while (taken < host.sent.size() && host.sent[taken] + 0.05 <= now) oldest = std::max(oldest, now - host.sent[taken++] - 0.05);
            most_at_once = std::max(most_at_once, taken - before);
        }
        if (oldest > 0.06 || most_at_once > 7) return Text("%zu packets at once, %.0f ms old: ", most_at_once, oldest * 1e3) + who;
    }
    return {};
}

/// The effects' work goes with the frames, not with the steps: one dispatch and one reset of the counters in each.
std::string Effects(const Game& game) {
    Engine& engine = *game.engine;
    for (const double fps : {60.0, 40.0, 30.0, 20.0}) {
        engine.Restart();
        engine.SetStep(Enhanced);
        std::uint64_t dispatches = 0, steps = 0;
        int counter = 0, most = 0;
        Load load = Paced(fps);
        load.render = [&](double) {
            ++dispatches;
            counter += 8;
            most = std::max(most, counter);
            if (!(dispatches % 3 == 0 && MutantOn("counters-not-reset"))) counter = 0;
            return 0.001;
        };
        engine.on_step = [&](int index, float) {
            ++steps;
            if (index > 0 && MutantOn("particles-add-up")) ++dispatches;
        };
        const Outcome o = engine.Run(20, load);
        if (dispatches != o.frames) return Text("%llu dispatches in %llu frames at %.0f FPS", (unsigned long long)dispatches, (unsigned long long)o.frames, fps);
        if (most != 8) return Text("a counter reaches %d at %.0f FPS", most, fps);
        if (o.wrong_variable || o.wrong_render) return Text("effects with another time at %.0f FPS", fps);
    }
    return {};
}

/// The recovery writes the stepper's clock and nothing else of the game, so nothing that decides whether a character
/// counts, a mission is valid or a cheat was used can change with it.
std::string OnlyTheClock(const Game& game) {
    Engine& engine = *game.engine;
    engine.Restart();
    engine.SetStep(Enhanced);
    engine.Run(1, Paced(60)); // the first frames make the game's statics
    const std::vector<std::uint8_t> before(engine.memory.at, engine.memory.at + engine.size);
    engine.Run(20, Changing());
    for (std::size_t i = 0; i < engine.size; ++i) {
        if (engine.memory.at[i] == before[i]) continue;
        // steps, dropped and the update's time: what the game itself notes for its debug overlay
        if (i < engine.site.state || i >= engine.site.state + 0x20) return Text("game memory at %#zx is changed", i);
    }
    return {};
}

struct Property {
    const char* name;
    std::string (*check)(const Game&);
};
constexpr Property Same{"a mission with the same buttons in the same steps is the same at every frame rate", SameMission};
constexpr Property Once{"every click, press, notch and purchase counts once", Inputs};
constexpr Property Pads{"four controllers stay apart", FourPads};
constexpr Property Together{"two computers at different frame rates stay together", Online};
constexpr Property PerFrame{"effects are worked on once a frame", Effects};
constexpr Property Clock{"nothing of the game but the stepper's clock is written", OnlyTheClock};

} // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const bool report = argc == 3 && std::string{argv[1]} == "--report" && std::string{argv[2]} == "ALN-M6M8EG";
    if (argc > 1 && !report) {
        std::puts("usage: aln-bugreports06-simulation-tests [--report ALN-M6M8EG]");
        return 2;
    }
    for (const char* build : Builds) {
        if (report && std::string{build} != Builds[0]) continue;
        const CheckedInput input{build};
        const auto image = BuildImage(build);
        CHECK_SEEN(!image.empty(), "UNAVAILABLE GAME DATA: build/image/.../boot.bin");
        if (image.empty()) continue;
        Game game{build, std::make_unique<Engine>(build, image, ALN_GAMEPLAY_FPS_ENHANCED)};
        CHECK(game.engine->installed);
        if (!game.engine->installed) continue;
        for (const int bit : {Grenade, Dash, Reload, Buy, Fire, Weapon}) {
            Pad pad{*game.engine};
            pad.buttons = [bit] { return 1u << bit; };
            pad.Update();
            int found = 0;
            for (int button = 0; button < 16; ++button) {
                if (pad.Down(button)) game.buttons[bit] = button, ++found;
            }
            CHECK_SEEN(found == 1, Text("bit %d is %d buttons of the game", bit, found));
        }
        std::map<std::string, std::string> baselines;
        for (const Property& property : {Same, Once, Pads, Together, PerFrame, Clock}) {
            baselines[property.name] = CheckProperty(property.name, [&] { return property.check(game); });
        }
        const std::pair<Property, CounterProof> proofs[] = {
            {Same, {"damage-twice", "", "damage: "}},
            {Same, {"shot-without-collision", "", "damage: "}},
            {Same, {"cooldown-stops", "", "damage: "}},
            {Same, {"spawn-twice", "", "spawns: "}},
            {Same, {"ai-twice", "", " instead of "}},
            {Same, {"animation-faster", "", "animation: "}},
            {Same, {"sound-twice", "", "sounds: "}},
            {Same, {"kills-twice", "", "kills: "}},
            {Same, {"xp-twice", "", "XP: "}},
            {Same, {"mission-starts-twice", "", "mission starts: 2"}},
            {Same, {"mission-ends-twice", "", "mission ends: 2"}},
            {Same, {"save-twice", "", "saves: 2"}},
            {Same, {"mission-clock-stops", "", "mission clock: "}},
            {Same, {"slow-motion-recovered", "", "slow motion: "}},
            {Same, {"step-length-changed", "", "steps that are not the game's"}},
            {Once, {"pad-read-once-a-frame", "", "clicks at"}},
            {Once, {"held-lost-in-an-extra-step", "", "clicks at"}},
            {Once, {"button-stuck", "", "clicks at"}},
            {Once, {"wheel-twice", "", "wheel notches at"}},
            {Once, {"aim-adds-up", "", "the aim moved more"}},
            {Pads, {"another-players-pad", "", "player 2: "}},
            {Together, {"recovery-off", "", "steps apart after a minute"}},
            {Together, {"packet-twice", "", "packets a second"}},
            {PerFrame, {"particles-add-up", "", "dispatches in"}},
            {PerFrame, {"counters-not-reset", "", "a counter reaches 16"}},
            {PerFrame, {"register-changed", "", "effects with another time"}},
            {Clock, {"game-memory-written", "", "game memory at"}},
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
