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
#include "phasing_script.h"

namespace {

enum Report : unsigned { Unseen = 1, Vanishing = 2, WholeLot = Unseen | Vanishing };

struct ReportName {
    const char* id;
    unsigned report;
};
constexpr ReportName Reports[] = {{"ALN-DWGVBQ", Unseen}, {"ALN-YYXTWD", Vanishing}};

using namespace PhasingScript;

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
