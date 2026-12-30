// BugReports02: the effects of ALN-93LGF5, ALN-F7ALZY and ALN-SWWCCQ that stay, pile up or end too soon in a fight.
//   aln-bugreports02-effects-tests [--report ALN-93LGF5|ALN-F7ALZY|ALN-SWWCCQ]
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "aln_visual_diag.h"
#include "bugreports02_metadata.h"
#include "bugreports02_scenes.h"
#include "effect_proofs.h"
#include "effect_shaders.h"

extern "C" std::uint64_t runtime_disabled_optimizations = 0;

namespace {

using namespace Effects;

enum Report : u32 { Items = 1, Growth = 2, AlarmsAndSmoke = 4, WholeLot = Items | Growth | AlarmsAndSmoke };

struct ReportName {
    const char* id;
    u32 report;
};
constexpr ReportName Reports[] = {{"ALN-93LGF5", Items}, {"ALN-F7ALZY", Growth}, {"ALN-SWWCCQ", AlarmsAndSmoke}};

// --- ALN-93LGF5: collected weapons and items keep flashing

void TestCollectingInAFight() {
    for (u32 seed = 1; seed <= 4; ++seed) {
        CheckLikeConsole("collecting in fight " + std::to_string(seed), CollectingInAFight(seed, 200));
    }
    CheckLikeConsole("collecting in fight 1, 60 Hz", AtRate(60, CollectingInAFight(1, 200)));
    CheckLikeConsole("one weapon left where another is taken",
                     Together({Pickups({{4, 30}, {30, 60}, {60, 61}, {61, 90}}, {}, 130),
                               Shots({28, 31, 59, 62}, {}, 130)}));
}

void TestStartingOver() {
    for (const u32 gap : {1u, 2u, 4u, 5u, 8u, 9u, 10u, 16u, 40u}) {
        CheckLikeConsole("started over " + std::to_string(gap) + " frames after the end", StartingOver(gap));
    }
}

// --- ALN-F7ALZY: more and more effects the longer the session

/// Alarms and shots that repeat every ten seconds.
Scene RepeatedFight() {
    Scene scene = Together({AlarmMarks({}, 0), Shots({}, {}, 0)});
    scene.records = [](u32 effect, u32 frame) {
        constexpr u32 Spawner = 0, Flashes = 3, Impacts = 6;
        const u32 at = frame % SessionCycle;
        const u32 id = (frame % 65536) * 64;
        if (effect == Spawner && (at == 3 || at == 6 || at == 60)) {
            return std::vector<CpuRecord>{{id, true}};
        }
        if (effect == Flashes) {
            return LivingAt({{5, 7}, {9, 11}, {40, 42}, {41, 43}}, at);
        }
        return effect == Impacts && (at == 8 || at == 44) ? std::vector<CpuRecord>{{id, true}} : std::vector<CpuRecord>{};
    };
    return At(Timings[0], scene);
}

std::vector<u32> CycleEnds(u32 cycles) {
    std::vector<u32> ends;
    for (u32 cycle = 1; cycle <= cycles; ++cycle) {
        ends.push_back(cycle * SessionCycle - 1);
    }
    return ends;
}

/// The first cycle of a repeated fight that costs the renderer other work than before. Its buffers come back in another
/// order, and which of them share a page decides how often a guest write brings one back: downloads are compared between
/// cycles that start with the same free buffers, and every such order has to turn up within the first five minutes.
std::string DifferentWork(const std::vector<Checkpoint>& cycles) {
    constexpr size_t OrdersKnown = 5 * 60 * SessionRate / SessionCycle;
    std::map<std::map<u64, std::vector<VAddr>>, std::pair<u64, size_t>> known;
    const auto copies = [&](size_t cycle) { return cycles[cycle].args_copies - cycles[cycle - 1].args_copies; };
    for (size_t cycle = 1; cycle < cycles.size(); ++cycle) {
        const std::string when = "cycle " + std::to_string(cycle) + ": ";
        if (copies(cycle) == 0) {
            return when + "no argument copies";
        }
        if (copies(cycle) != copies(1)) {
            return when + std::to_string(copies(cycle)) + " argument copies, not " + std::to_string(copies(1));
        }
        const u64 downloads = cycles[cycle].downloads - cycles[cycle - 1].downloads;
        const auto [same, first] = known.try_emplace(cycles[cycle - 1].free_buffers, downloads, cycle);
        if (first && cycle > OrdersKnown) {
            return when + "its buffers lie as in no cycle before, " + std::to_string(downloads) + " downloads";
        }
        if (same->second.first != downloads) {
            return when + std::to_string(downloads) + " downloads, not " + std::to_string(same->second.first) +
                   " as in cycle " + std::to_string(same->second.second);
        }
    }
    return {};
}

void TestWorkOfASession() {
    constexpr u32 Cycles = 120 * 60 * SessionRate / SessionCycle;
    const Outcome out = CheckLongSession("alarms and shots", RepeatedFight(), CycleEnds(Cycles));
    CHECK(out.downloads != 0);
    CHECK_SEEN(DifferentWork(out.checkpoints).empty(), DifferentWork(out.checkpoints));
}

// --- ALN-SWWCCQ: red marks stay in the air, the smoke of the artillery goes too soon

void TestAlarms() {
    CheckLivesOnConsole("marks of an alarm, 30 Hz", AlarmMarks({4}, 40));
    CheckLivesOnConsole("marks of an alarm, 60 Hz", AtRate(60, AlarmMarks({4}, 60)));

    CheckLikeConsole("one alarm", AlarmMarks({4}, 40));
    CheckLikeConsole("a group sees the player at once", AlarmMarks({4, 4, 4, 5, 5}, 50));
    std::multiset<u32> all;
    for (u32 i = 0; i < 64; ++i) {
        all.insert(4);
    }
    CheckLikeConsole("as many as the spawner holds", AlarmMarks(all, 50));
    for (u32 gap = 1; gap <= 24; ++gap) {
        CheckLikeConsole("another alarm after " + std::to_string(gap) + " frames", AlarmMarks({4, 4 + gap}, 50 + gap));
    }
}

void TestArtilleryFights() {
    CheckLivesOnConsole("smoke of a strike in a fight, 60 Hz", AtRate(60, ArtilleryFight(1, 360)));
    for (u32 seed = 1; seed <= 4; ++seed) {
        CheckLikeConsole("artillery fight " + std::to_string(seed), ArtilleryFight(seed, 260));
    }
}

/// The game hides an effect whose count does not come back within its few frames. Up to there a late copy changes nothing;
/// later ones end effects early, and still leave nothing behind.
void TestLateCopies() {
    constexpr u32 InTime = 5;
    for (u32 late = 1; late <= 12; ++late) {
        for (const u32 delay : {1u, 2u}) {
            if (late < delay) {
                continue;
            }
            Scene scene = ArtilleryFight(3, 320);
            scene.delay = delay;
            scene.latency = late - delay;
            const Outcome out = Production(scene);
            const CheckedInput input("counts " + std::to_string(late) + " frames late, GPU " + std::to_string(delay) +
                                     " behind");
            CHECK_SEEN(out.left_behind == 0, Describe(out));
            if (late <= InTime) {
                CHECK_SEEN(Describe(out).empty(), Describe(out));
            } else {
                CHECK(!out.missing.empty());
            }
        }
    }
}

namespace Shaders {

using namespace EffectShaders;

inline constexpr ShaderName AlarmEmitter{0x2e24f6fa, 0x095cf6fb};

/// An emitter's record: position 0-2, marks asked for 4, colour 5-8, its strength 10, alive 11. A mark: position 0-2,
/// life 3, lifetime 4, colour 9-12, alive 13.
void CheckAlarm(const std::string& build, const Codes& codes, u32 asked, float dt, u32 subgroup) {
    const CheckedInput input(fmt::format("an alarm that asks for {} marks, {:.0f} Hz, {}-lane subgroups", asked, 1.0f / dt,
                                         subgroup));
    constexpr float Spread = 0.2f;
    const Record emitter = [&] {
        Record record = Words({10.0f, 2.0f, -3.0f, 0.0f, 0.0f, 0.9f, 0.1f, 0.2f, 0.8f, 1.0f, 0.5f}, {1});
        record[4] = asked;
        return record;
    }();
    const Emitted emitted = RunEmitter(build, AlarmEmitter, codes, emitter, {}, dt, subgroup);
    const u32 expected = std::clamp(asked, 64u, 512u);
    CHECK_SEEN(emitted.error.empty(), emitted.error);
    CHECK_SEEN(emitted.count == expected && emitted.particles.size() == expected,
               fmt::format("{} marks, {} written, instead of {}", emitted.count, emitted.particles.size(), expected));
    if (!emitted.error.empty() || emitted.particles.size() != expected) {
        return;
    }
    u32 wrong = 0;
    float longest = 0.0f;
    for (const Record& mark : emitted.particles) {
        const auto value = [&](u32 word) { return word < mark.size() ? std::bit_cast<float>(mark[word]) : NAN; };
        const float lifetime = value(AlienAlarmed.lifetime_word);
        longest = std::max(longest, lifetime);
        const bool here = std::abs(value(0) - 10.0f) <= Spread + 1e-4f && value(1) == 2.0f &&
                          std::abs(value(2) + 3.0f) <= Spread + 1e-4f;
        wrong += !here || value(AlienAlarmed.life_word) != 0.0f || !(lifetime >= 0.0f && lifetime <= MarkLifetime + 1e-4f) ||
                 mark[AlienAlarmed.alive_word] != 1 || value(9) != 0.9f || std::abs(value(12) - 0.4f) > 1e-5f;
    }
    CHECK_SEEN(wrong == 0, fmt::format("{} marks start wrong", wrong));

    const EffectRun run(build, AlienAlarmed, codes, subgroup);
    CHECK(run.Loaded());
    if (run.Loaded()) {
        const u32 frames = CheckAging(run, AlienAlarmed, emitted.particles, dt);
        CHECK_SEEN(float(frames) * dt <= longest + 2.0f * dt, fmt::format("the last mark goes after {} frames", frames));
    }
}

struct Outputs {
    u32 appends{};
    u32 stores{};
    bool has_xor{};
};

Outputs OutputsOf(const IR::Program& program) {
    Outputs out;
    for (const IR::Block* block : program.blocks) {
        for (const IR::Inst& inst : *block) {
            out.appends += inst.GetOpcode() == IR::Opcode::BufferAtomicIAdd32;
            out.stores += std::string_view{IR::NameOf(inst.GetOpcode())}.starts_with("StoreBuffer");
            out.has_xor |= inst.GetOpcode() == IR::Opcode::BitwiseXor32;
        }
    }
    return out;
}

constexpr const ParticleEffect* Updates[] = {&BloodDrop, &Smoke,        &ExplosionSmoke, &DeathGore, &HitSparks,
                                             &AlienHit,  &AlienAlarmed, &TokenTrail,     &Money,     &BulletShell};

/// The game's particle shaders write a list and count it in GDS: over the metadata of a released surface they still run.
void CheckOverOldMetadata(const std::string& build, const Codes& codes) {
    constexpr VAddr OldMetadata = 0x10000;
    u32 clear_like = 0;
    for (const ParticleEffect* effect : Updates) {
        const CheckedInput input(fmt::format("{} over old metadata", effect->name));
        const u32 hash = HashIn(build, effect->update);
        const auto code = codes.find(hash);
        CHECK(code != codes.end());
        if (code == codes.end()) {
            continue;
        }
        const auto shader = Translate(code->second, hash, true, false, 64, GroupThreads);
        const Outputs outputs = OutputsOf(*shader->program);
        CHECK_SEEN(outputs.appends != 0 && outputs.stores != 0,
                   fmt::format("{} appends, {} stores", outputs.appends, outputs.stores));
        Metadata::Bindings bindings;
        bindings.Write(OldMetadata).Append().has_bitwise_xor = outputs.has_xor;
        Metadata::Surfaces surfaces{{{OldMetadata, false}}};
        CHECK(Metadata::Dispatch<Metadata::ProductionClassifier>(bindings, surfaces));
        clear_like += !outputs.has_xor;
    }
    std::printf("  %s: %u of %zu particle shaders compute no tile address, as a metadata clear\n", build.c_str(), clear_like,
                std::size(Updates));
    CHECK(clear_like != 0);
}

void Test() {
    std::vector<ShaderName> wanted = ShadersOf({std::begin(Updates), std::end(Updates)});
    wanted.push_back(AlarmEmitter);
    ForEachBuild(wanted, [](const std::string& build, const Codes& codes) {
        CheckAlarm(build, codes, 1, 1.0f / 30.0f, 64);
        CheckAlarm(build, codes, 64, 1.0f / 60.0f, 32);
        CheckAlarm(build, codes, 300, 1.0f / 60.0f, 64);
        CheckAlarm(build, codes, 5000, 1.0f / 30.0f, 32);
        CheckLives(build, AlienAlarmed, codes);
        CheckLives(build, ExplosionSmoke, codes);
        CheckOverOldMetadata(build, codes);
    });
}

} // namespace Shaders

bool Tells(const std::string& line, std::string_view text) {
    return line.find(text) != std::string::npos;
}

void TestMinuteLine() {
    namespace Diag = AlnVisualDiag;
    Diag::Counters counters{};
    Diag::ShaderTally tally;
    Diag::Peaks highest;
    Diag::Reporter reporter;
    const auto start = Diag::Reporter::Clock::time_point{} + std::chrono::hours(1);
    CHECK(reporter.Poll(start, counters, tally, highest).empty());

    constexpr std::array<u32, 3> Empty{0, 1, 1}, Filled{2, 1, 1};
    Diag::ArgsReturn returned;
    returned.Note(Empty.data());
    returned.Note(Filled.data());
    returned.Report(3, 2, counters, highest);
    Diag::ArgsReturn{}.Report(2, 6, counters, highest);
    Diag::Add(Diag::Count::DispatchArgsCopies, 5, counters);
    Diag::Raise(highest.args_known, 41);
    Diag::Raise(highest.args_known, 7);
    Diag::Add(Diag::Count::ReplacedMetadataClears, 7, counters);
    Diag::Add(Diag::Count::MetadataReused, 1, counters);
    const auto line = [&](int seconds) {
        const auto lines = reporter.Poll(start + std::chrono::seconds(seconds), counters, tally, highest);
        return lines.empty() ? std::string{} : lines.front();
    };
    const std::string first = line(60);
    CHECK_SEEN(Tells(first, "particle lists: up to 41 at once, 1 came back empty, 3 copies dropped for newer game data, "
                            "slowest copy 6 frames, 2 later than 4 frames; "),
               first);
    CHECK_SEEN(Tells(first, "dispatches replaced: 7 metadata clears, 0 image copies, 0 image clears, 1 run over old "
                            "metadata; "),
               first);
    CHECK_SEEN(line(120).empty(), "a line without anything to tell");
    Diag::Add(Diag::Count::GdsDispatches, 1, counters);
    const std::string quiet = line(180);
    CHECK_SEEN(!quiet.empty() && !Tells(quiet, "particle lists") && !Tells(quiet, "dispatches replaced"), quiet);
    Diag::Add(Diag::Count::DispatchArgsCopies, 1, counters);
    const std::string next = line(240);
    CHECK_SEEN(Tells(next, "up to 0 at once") && Tells(next, "slowest copy 0 frames"), next);
}

// --- counter-proofs

std::string MarksGoWithTheirAlarm(PlayScene play) {
    for (u32 gap = 1; gap <= 24; ++gap) {
        for (const u32 timing : {0u, 2u, 4u}) {
            const Outcome out = play(At(Timings[timing], AlarmMarks({4, 4 + gap}, 50 + gap)));
            if (!out.extra.empty()) {
                return out.extra;
            }
        }
    }
    return {};
}

std::string SmokeLasts(PlayScene play) {
    Scene scene = ArtillerySmoke({4}, 130);
    std::erase_if(scene.effects[0].emits, [](const Emission& emission) { return emission.child != 2; });
    for (const Timing& timing : Timings) {
        const Outcome out = play(At(timing, scene));
        if (!out.missing.empty()) {
            return out.missing;
        }
    }
    return {};
}

std::string FightsAreOver(PlayScene play) {
    for (u32 seed = 1; seed <= 3; ++seed) {
        for (const u32 timing : {0u, 2u}) {
            const Outcome out = play(At(Timings[timing], ArtilleryFight(seed, 260)));
            if (out.left_behind > 0) {
                return std::to_string(out.left_behind) + " effects of a finished fight still hold buffers";
            }
        }
    }
    return {};
}

std::string RepeatsItsWork(PlayScene play) {
    constexpr u32 Cycles = 40;
    Scene scene = RepeatedFight();
    scene.frames = Cycles * SessionCycle;
    scene.checkpoints = CycleEnds(Cycles);
    return DifferentWork(play(scene).checkpoints);
}

std::string NothingCollectedStays(PlayScene play) {
    for (u32 seed = 1; seed <= 4; ++seed) {
        for (const u32 timing : {0u, 2u, 4u}) {
            const Outcome out = play(At(Timings[timing], CollectingInAFight(seed, 200)));
            if (!out.extra.empty()) {
                return out.extra;
            }
        }
    }
    return {};
}

constexpr const char* AlarmProperty = "an alarm does not bring back the marks of the last one";
constexpr const char* SmokeProperty = "the smoke of a strike is drawn until its lifetime ends";
constexpr const char* FightProperty = "the effects of a finished fight give their buffers back";
constexpr const char* WorkProperty = "a fight that repeats costs the renderer the same work";
constexpr const char* ItemProperty = "nothing of a collected item is drawn in a fight";
constexpr const char* OldGlows = "loot glows the console does not draw";

struct EffectProof {
    Proof proof;
    u32 reports;
};

const EffectProof EffectProofs[] = {
    {{{"write-noted-before-its-packet", ItemProperty, OldGlows}, NothingCollectedStays}, Items},
    {{{"repeated-write-keeps-its-first-position", ItemProperty, OldGlows}, NothingCollectedStays}, Items},
    {{{"group-counts-never-reach-the-guest", FightProperty, "still hold buffers"}, FightsAreOver}, Growth},
    {{{"last-arguments-of-a-batch-lost", FightProperty, "still hold buffers"}, FightsAreOver}, Growth},
    {{{"last-arguments-of-a-batch-lost", WorkProperty, " argument copies, not "}, RepeatsItsWork}, Growth},
    {{{"group-counts-never-reach-the-guest", AlarmProperty, "alarm marks the console does not draw"}, MarksGoWithTheirAlarm},
     AlarmsAndSmoke},
    {{{"group-counts-never-reach-the-guest", SmokeProperty, "explosion smoke missing"}, SmokeLasts}, AlarmsAndSmoke},
};

using Metadata::Bindings;
using Metadata::RunsDispatch;
using Metadata::Surfaces;

constexpr VAddr Released = 0x10000; // where a surface had its metadata, or still has it
constexpr VAddr Elsewhere = 0x20000;
constexpr VAddr Constants = 0x30000;

std::string OtherResultsAreKept(RunsDispatch runs) {
    const std::pair<const char*, Bindings> dispatches[] = {
        {"an emitter that appends to one list", Bindings{}.Read(Constants).Write(Released).Append()},
        {"a particle update with a list for the draw", Bindings{}.Read(Elsewhere).Write(Released).Write(Constants).Append()},
        {"a copy of grass into two lists", Bindings{}.Read(Constants).Write(Released).Write(Elsewhere)},
        {"a map of debris", Bindings{}.Write(Released).WriteImage()},
    };
    for (const auto& [name, bindings] : dispatches) {
        Surfaces surfaces{{{Released, false}}};
        if (!runs(bindings, surfaces)) {
            return std::string{name} + " is dropped";
        }
    }
    return {};
}

std::string ReusedMemoryIsNoMetadata(RunsDispatch runs) {
    Surfaces surfaces{{{Released, false}, {0x50000, false}}};
    static_cast<void>(runs(Bindings{}.Read(Elsewhere).Write(Released).Append(), surfaces));
    if (surfaces.IsMeta(Released)) {
        return "the particles are still taken for metadata";
    }
    return surfaces.IsMeta(0x50000) ? std::string{} : "another surface lost its metadata";
}

std::string ClearsAreTracked(RunsDispatch runs) {
    Surfaces surfaces{{{Released, false}, {Elsewhere, false}}};
    if (runs(Bindings{}.Read(Constants).Write(Released).Write(Elsewhere), surfaces)) {
        return "a clear is executed";
    }
    return surfaces.IsMeta(Released).value_or(false) && surfaces.IsMeta(Elsewhere).value_or(false)
               ? std::string{}
               : "the surface does not know it is cleared";
}

std::string EncodersRun(RunsDispatch runs) {
    const std::pair<const char*, Bindings> dispatches[] = {
        {"an encoder", Bindings{}.Read(Elsewhere).Write(Released).Xor()},
        {"a copy of metadata", Bindings{}.Read(Released).Write(Elsewhere)},
        {"a dispatch beside metadata", Bindings{}.Read(Constants).Write(Elsewhere)},
    };
    for (const auto& [name, bindings] : dispatches) {
        Surfaces surfaces{{{Released, false}}};
        if (!runs(bindings, surfaces)) {
            return std::string{name} + " is dropped";
        }
        if (surfaces.IsMeta(Released).value_or(true)) {
            return std::string{name} + " changes what the surface knows";
        }
    }
    return {};
}

struct MetadataProof : CounterProof {
    std::string (*check)(RunsDispatch);
};

constexpr const char* ResultProperty = "a dispatch with other results than cleared metadata runs";

const MetadataProof MetadataProofs[] = {
    {{"dispatch-with-other-results-dropped", ResultProperty, "is dropped"}, OtherResultsAreKept},
    {{"append-counter-not-a-result", ResultProperty, "an emitter that appends to one list is dropped"},
     OtherResultsAreKept},
    {{"released-surface-keeps-its-metadata", "memory a dispatch reuses is no metadata", "still taken for metadata"},
     ReusedMemoryIsNoMetadata},
    {{"clear-not-tracked", "a surface knows that its metadata was cleared", "does not know it is cleared"}, ClearsAreTracked},
    {{"encoder-taken-for-a-clear", "encoders and copies of metadata run", "an encoder is dropped"}, EncodersRun},
};

template <typename Proofs, typename Mutants, typename Run>
void CheckAll(const Proofs& proofs, const Mutants& mutants, Run&& run) {
    std::map<std::string_view, std::string> baselines;
    for (const auto& proof : proofs) {
        if (!baselines.contains(proof.property)) {
            baselines[proof.property] = CheckProperty(proof.property, [&] { return run(proof, nullptr); });
        }
        const auto mutant =
            std::ranges::find_if(mutants, [&](const auto& copy) { return std::string_view{copy.id} == proof.mutant; });
        CHECK_SEEN(mutant != mutants.end(), proof.mutant);
        if (mutant != mutants.end()) {
            CheckMutant(proof, baselines[proof.property], [&] { return run(proof, &*mutant); });
        }
    }
}

void CheckCounterProofs(u32 reports) {
    std::vector<Proof> proofs;
    for (const EffectProof& entry : EffectProofs) {
        if (entry.reports & reports) {
            proofs.push_back(entry.proof);
        }
    }
    CheckAll(proofs, std::span{EffectMutants, EffectMutantCount},
             [](const Proof& proof, const Variant* mutant) { return proof.check(mutant ? mutant->play : Production); });
    if (reports & AlarmsAndSmoke) {
        CheckAll(MetadataProofs, std::span{MetadataMutants, MetadataMutantCount},
                 [](const MetadataProof& proof, const Metadata::Variant* mutant) {
                     return proof.check(mutant ? mutant->runs : &Metadata::Dispatch<Metadata::ProductionClassifier>);
                 });
    }
}

} // namespace

int main(int argc, char** argv) {
    u32 reports = WholeLot;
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
    CHECK(EffectMutantCount == 4 && MetadataMutantCount == std::size(MetadataProofs));
    if (reports & Items) {
        TestCollectingInAFight();
        TestStartingOver();
    }
    if (reports & Growth) {
        TestWorkOfASession();
    }
    if (reports & AlarmsAndSmoke) {
        TestAlarms();
        TestArtilleryFights();
        TestLateCopies();
        Shaders::Test();
        TestMinuteLine();
    }
    CheckCounterProofs(reports);
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
