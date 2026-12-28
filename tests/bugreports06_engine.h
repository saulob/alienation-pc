// ALN-M6M8EG: the frame update, the fixed step stepper, the controller update and the frame rate natives of each prepared
// build, run from a copy of its image with the port's own hooks on it. The clock, the simulation, the renderer and the
// display around them belong to the test.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "aln_frame_rate.h"
#include "effect_counts_image.h"
#include "mutant_switch.h"
#include "skip_intro.h"
#include "stepper_diag.h"

inline int g_most_extra = -1; ///< another limit of extra steps, for the comparison of 0 to 4
extern "C" int mutant_on(const char* id);
extern "C" int most_extra_steps(int in_the_source);

namespace m6m8eg {

inline constexpr const char* Builds[] = {"CUSA00062-1.06", "CUSA00062-1.00", "CUSA04430-1.00"};
inline constexpr double Vblank = 1.0 / 60.0;
inline constexpr float Enhanced = 59.94f, Original = 29.97f;
inline constexpr double TicksPerSecond = 1.6e9;

struct FrameRateSites {
    const char* build;
    AlnFrameRatePatch patch;
};
inline constexpr FrameRateSites RateSites[] = {
    {"CUSA00062-1.00", {0x2507b0, {0x48, 0x8b, 0x47, 0x28}, {0x31, 0xc0, 0xc3, 0x90}, 0x1402f4f}},
    {"CUSA00062-1.06", {0x253f10, {0x48, 0x8b, 0x47, 0x28}, {0x31, 0xc0, 0xc3, 0x90}, 0x140996f}},
    {"CUSA04430-1.00", {0x2513c0, {0x48, 0x8b, 0x47, 0x28}, {0x31, 0xc0, 0xc3, 0x90}, 0x140518f}},
};
inline const AlnFrameRatePatch& RateSite(const std::string& build) {
    return std::find_if(std::begin(RateSites), std::end(RateSites), [&](const auto& s) { return build == s.build; })->patch;
}

inline std::vector<std::uint8_t> BuildImage(const char* build) {
    return ReadImage(std::filesystem::path(ALN_SOURCE_DIR) / "build" / "image" / build / "boot.bin");
}

/// What a frame costs, in seconds, and when its flip is done.
struct Load {
    std::function<double(double now)> step = [](double) { return 0.0005; };
    std::function<double(double now)> once = [](double) { return 0.0; }; ///< the stepper's part of a frame outside the steps
    std::function<double(double now)> render = [](double) { return 0.001; };
    std::function<double(double start, double ready)> flip;
};

struct Frame {
    double start = 0.0;
    int steps = 0, dropped = 0; ///< dropped: lost for good, as the port counts them
    double stepper = 0.0; ///< seconds
};

struct Outcome {
    std::uint64_t frames = 0, steps = 0, dropped = 0, one = 0;
    int most = 0;
    double seconds = 0.0, longest_stepper = 0.0, stepper = 0.0;
    std::uint64_t wrong_length = 0;   ///< steps that were not 1 / fps
    std::uint64_t wrong_order = 0;    ///< a game step without its scheduler step before it
    std::uint64_t wrong_variable = 0; ///< frames whose one variable update did not get the measured time
    std::uint64_t wrong_render = 0;   ///< frames not rendered once with the fixed 1 / 30
    double simulated = 0.0;
    std::vector<Frame> each;

    double Speed() const { return seconds > 0 ? 100.0 * simulated / seconds : 0.0; }
    double Fps() const { return seconds > 0 ? double(frames) / seconds : 0.0; }
};

class Engine;
inline Engine* g_engine = nullptr;
inline const Engine* g_installed = nullptr; ///< the module keeps the counters of the image it was installed on last

class Engine {
public:
    Engine(const std::string& build_, const std::vector<std::uint8_t>& image, int gameplay)
        : build{build_}, site{*stepper_diag_site(build_.c_str())}, size{image.size()}, memory(size + Stubs) {
        std::memcpy(memory.at, image.data(), size);
        const std::uint32_t accessors[] = {Callee(site.frame_update + STEPPER_DIAG_HOOK), Callee(site.stepper + 0x243)};
        stepper_recovery_enable(1);
        char error[200] = "";
        installed = aln_apply_gameplay_frame_rate(memory.at, size, &RateSite(build), gameplay, error, sizeof(error)) != 0;
        std::memcpy(original_calls, memory.at + site.frame_update + STEPPER_RECOVERY_HOOK, sizeof(original_calls));
        Install();
        for (const std::uint32_t accessor : accessors) *Global(accessor + 4, 2, 6) = 1; // their statics are made
        Connect();
    }

    void Restart() {
        stepper_recovery_enable(1);
        if (g_installed != this) {
            std::memcpy(memory.at + site.frame_update + STEPPER_RECOVERY_HOOK, original_calls, sizeof(original_calls));
            Install();
        }
        stepper_diag_take();
        frame_update.assign(0x3000, 0);
        std::memset(stepper, 0, sizeof(stepper));
        stepper[0] = Address(variable_object);
        stepper[1] = Address(fixed_object);
        Put(8, Address(&timing));
        Put(0x18, Address(stepper));
        now = 10.0;
        const std::uint64_t ticks = Ticks();
        Put(0x28, ticks);
        stepper[3] = ticks;
        on_step = {};
    }

    /// Runs whole frames until `seconds` have passed.
    Outcome Run(double seconds, const Load& load_, bool keep = false) {
        if (!(timing.step > 1e-3f && timing.step < 1.0f)) throw std::runtime_error{"the engine has no usable step"}; // it would never return
        g_engine = this;
        load = &load_;
        out = {};
        const double start = now;
        struct {
            std::uint64_t steps, lost, update_us;
        } total{};
        stepper_diag_totals(&total.steps, &total.lost, &total.update_us);
        std::uint64_t lost_before = total.lost;
        while (now < start + seconds) {
            frame = {.start = now};
            scheduled = 0;
            variables = renders = 0;
            const std::uint64_t before = LastTicks();
            const double entered = now;
            Call<void>(site.frame_update, frame_update.data());
            const double measured = double(LastTicks() - before) / TicksPerSecond;
            frame.stepper = stepper_end - entered;
            const int called = frame.steps;
            std::memcpy(&frame.steps, memory.at + site.state + 4, 4);
            out.wrong_order += called != frame.steps;
            stepper_diag_totals(&total.steps, &total.lost, &total.update_us);
            frame.dropped = int(total.lost - lost_before);
            lost_before = total.lost;
            const double most_measured = 8.0 * double(timing.step);
            out.wrong_variable += variables != 1 || std::abs(double(variable_delta) - std::min(measured, most_measured)) > 2e-6;
            out.wrong_render += renders != 1 || std::abs(double(render_delta) - 1.0 / 30.0) > 1e-7;
            now = std::max(now, load->flip ? load->flip(entered, now) : now);
            ++out.frames;
            out.steps += std::uint64_t(frame.steps);
            out.dropped += std::uint64_t(frame.dropped);
            out.one += frame.steps == 1;
            out.most = std::max(out.most, frame.steps);
            out.longest_stepper = std::max(out.longest_stepper, frame.stepper);
            out.stepper += frame.stepper;
            if (keep) out.each.push_back(frame);
        }
        out.seconds = now - start;
        return out;
    }

    /// The engine rate as the game's own code leaves it: the call at its start, and a script's engine_set_fps.
    void Startup() {
        const std::uint32_t at = RateSite(build).startup;
        memory.at[at + ALN_STARTUP_SET_FPS_BYTES] = 0xc3;
        // The call sits inside a function whose stack is aligned there: this entry takes the eight bytes that differ.
        std::uint8_t* entry = memory.at + size + Stubs - 64;
        const std::int32_t rel = std::int32_t(std::int64_t(Address(memory.at + at)) - std::int64_t(Address(entry + 5)));
        entry[0] = 0xe8;
        std::memcpy(entry + 1, &rel, 4);
        entry[5] = 0xc3;
        g_engine = this;
        reinterpret_cast<void(GUEST_HOOK_ABI*)()>(entry)();
    }
    void ScriptSetFps(float fps) {
        std::uint32_t bits;
        std::memcpy(&bits, &fps, 4);
        const std::uint64_t value = 0x0a00000000000000ull | bits;
        std::uint64_t arguments[8] = {};
        arguments[5] = Address(&value);
        g_engine = this;
        Call<std::uint64_t>(RateSite(build).offset, arguments);
    }
    void SetStep(float fps) {
        timing.step = 1.0f / fps;
        rate = fps;
    }
    /// 0: every vblank, 1: every second one, as the engine's display code turns the rate into it.
    int FlipRate() const { return std::clamp(int(std::lround(60.0 / double(rate))) - 1, 0, 2); }

    template <typename R, typename... A>
    R Call(std::uint32_t at, A... arguments) {
        return reinterpret_cast<R(GUEST_HOOK_ABI*)(A...)>(memory.at + at)(arguments...);
    }

    ~Engine() {
        if (g_installed == this) g_installed = nullptr;
    }
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    std::string build;
    StepperDiagSite site;
    std::size_t size;
    Executable memory;
    bool installed = false;
    double now = 10.0;
    float rate = Enhanced;
    std::uint64_t rate_changes = 0;
    std::function<void(int index, float seconds)> on_step; ///< the simulation: which step of the frame this is

    struct Timing {
        const std::uintptr_t* methods;
        float fps = Enhanced, step = 1.0f / Enhanced;
        std::uint32_t rest[2] = {};
        float multiplier = 1.0f;
        std::int32_t most_extra = 0; ///< +0x1c: what the scripts set
    } timing{};

    std::uint8_t* Follow(std::uint32_t call) { ///< through a call to an import stub, to the address it jumps to
        std::int32_t rel;
        std::memcpy(&rel, memory.at + call + 1, 4);
        std::uint8_t* at = memory.at + call + 5 + rel;
        if (at[0] == 0xe9) {
            std::memcpy(&rel, at + 1, 4);
            at += 5 + rel;
        }
        std::memcpy(&rel, at + 2, 4);
        return at + 6 + rel;
    }

private:
    static constexpr std::size_t Stubs = 8192;
    std::uint8_t original_calls[STEPPER_DIAG_HOOK + 5 - STEPPER_RECOVERY_HOOK];

    void Install() {
        installed = installed && stepper_diag_install(memory.at, size, build.c_str(), build.c_str(), memory.at + size, Stubs) != 0;
        g_installed = this;
    }

    std::uint64_t Ticks() const { return std::uint64_t(now * TicksPerSecond); }
    template <typename T>
    void Put(std::size_t at, T value) {
        std::memcpy(frame_update.data() + at, &value, sizeof(value));
    }
    std::uint64_t LastTicks() const {
        std::uint64_t ticks;
        std::memcpy(&ticks, frame_update.data() + 0x28, 8);
        return ticks;
    }
    std::uint8_t* Global(std::uint32_t at, unsigned displacement, unsigned length) {
        std::int32_t rel;
        std::memcpy(&rel, memory.at + at + displacement, 4);
        return memory.at + at + length + rel;
    }
    std::uint32_t Callee(std::uint32_t call) {
        std::int32_t rel;
        std::memcpy(&rel, memory.at + call + 1, 4);
        return std::uint32_t(std::int64_t(call) + 5 + rel);
    }
    static void Pointer(std::uint8_t* slot, std::uint64_t value) { std::memcpy(slot, &value, 8); }

    static GUEST_HOOK_ABI std::uint64_t Tsc() { return g_engine->Ticks(); }
    static GUEST_HOOK_ABI std::uint64_t TscFrequency() { return std::uint64_t(TicksPerSecond); }
    static GUEST_HOOK_ABI void Scheduler(void*, float) { ++g_engine->scheduled; }
    static GUEST_HOOK_ABI void GameStep(void*, float seconds) { g_engine->Step(seconds); }
    static GUEST_HOOK_ABI void VariableScheduler(void*, float seconds) {
        g_engine->variable_delta = seconds;
        ++g_engine->variables;
        g_engine->now += g_engine->load->once(g_engine->now);
    }
    static GUEST_HOOK_ABI void GameFrame(void*, float) { g_engine->stepper_end = g_engine->now; }
    static GUEST_HOOK_ABI void Render(void*, float seconds) {
        g_engine->render_delta = seconds;
        ++g_engine->renders;
        g_engine->now += g_engine->load->render(g_engine->now);
    }
    static GUEST_HOOK_ABI void SetFps(Timing* t, float fps) {
        t->fps = fps;
        ++g_engine->rate_changes;
        g_engine->SetStep(fps);
    }
    static GUEST_HOOK_ABI float Multiplier(Timing* t) { return t->multiplier; }
    static GUEST_HOOK_ABI int MostExtra(Timing* t) { return t->most_extra; }

    void Step(float seconds) {
        out.wrong_length += seconds != timing.step;
        out.wrong_order += scheduled != frame.steps + 1;
        out.simulated += double(seconds);
        now += load->step(now);
        if (on_step) on_step(frame.steps, seconds);
        ++frame.steps;
    }

    void Connect() {
        const std::uint32_t f = site.frame_update, s = site.stepper;
        const std::uint32_t read_time = Callee(f + 0x2d);
        const auto import = [&](std::uint8_t* slot, auto* function) { Pointer(slot, Address(function)); };
        // The frame update reads the time through a jump to the import.
        import(Import(read_time), &Tsc);
        import(Import(Callee(read_time + 0x14)), &TscFrequency);
        Pointer(Global(f + 0xf, 3, 7), Address(&canary));
        Pointer(Global(s + 0xf1, 3, 7), Address(game_object));
        Pointer(Global(f + 0xad, 3, 7), Address(render_object));
        *Global(f + 0xb4, 2, 7) = 1; // the fixed render delta, on in the game
        memory.at[Callee(f + 0xf0)] = 0xc3;

        fixed_methods[1] = Address(&Scheduler);
        variable_methods[1] = Address(&VariableScheduler);
        game_methods[3] = Address(&GameStep);
        game_methods[2] = Address(&GameFrame);
        render_methods[2] = Address(&Render);
        timing_methods[3] = Address(&SetFps);
        timing_methods[7] = Address(&Multiplier);
        timing_methods[8] = Address(&MostExtra);
        timing.methods = timing_methods;
        fixed_object[0] = Address(fixed_methods);
        variable_object[0] = Address(variable_methods);
        game_object[0] = Address(game_methods);
        render_object[0] = Address(render_methods);
        engine_object = Address(&timing);
        Pointer(Global(RateSite(build).offset + ALN_SET_FPS_TAIL, 3, 7), engine_object);
        g_engine = this;
        Call<void>(read_time + 0x10);
        Restart();
    }
    std::uint8_t* Import(std::uint32_t at) { ///< the slot an import stub, or a jump to one, reads
        while (memory.at[at] == 0xe9) at = Callee(at);
        return Global(at, 2, 6);
    }

    const Load* load = nullptr;
    Outcome out;
    Frame frame;
    int scheduled = 0, variables = 0, renders = 0;
    float variable_delta = 0.0f, render_delta = 0.0f;
    double stepper_end = 0.0;
    std::uint64_t canary = 0x5bd1e995deadbeefull;
    std::vector<std::uint8_t> frame_update = std::vector<std::uint8_t>(0x3000);
    std::uint64_t stepper[8] = {};
    std::uintptr_t fixed_methods[8] = {}, variable_methods[8] = {}, game_methods[8] = {}, render_methods[8] = {}, timing_methods[16] = {};
    std::uint64_t fixed_object[2] = {}, variable_object[2] = {}, game_object[2] = {}, render_object[2] = {}, engine_object = 0;
};

/// A frame that takes at least 1 / fps, whatever holds it: a slow GPU, a frame limit, frame generation.
inline Load Paced(double fps, double step_cost = 0.0005) {
    Load load;
    load.step = [step_cost](double) { return step_cost; };
    load.flip = [fps](double start, double ready) { return std::max(ready, start + 1.0 / fps); };
    return load;
}

/// The guest's own flips: on the next vblank of 60 Hz that `flip_rate` allows.
inline Load OnVblanks(int flip_rate, double step_cost, double render_cost) {
    Load load;
    load.step = [step_cost](double) { return step_cost; };
    load.render = [render_cost](double) { return render_cost; };
    load.flip = [flip_rate, last = std::int64_t(-10)](double, double ready) mutable {
        const std::int64_t next = std::max(std::int64_t(std::ceil(ready / Vblank - 1e-6)), last + flip_rate + 1);
        last = next;
        return double(next) * Vblank;
    };
    return load;
}

/// 30 FPS (Original): a flip every second vblank at most, held to `fps` from outside.
inline Load OriginalFlips(std::function<double(double now)> fps, double step_cost = 0.004, double render_cost = 0.004) {
    Load load = OnVblanks(1, step_cost, render_cost);
    load.flip = [fps, own = load.flip](double start, double ready) mutable { return std::max(own(start, ready), start + 1.0 / fps(start)); };
    return load;
}
inline Load OriginalFlips(double fps, double step_cost = 0.004) {
    return OriginalFlips([fps](double) { return fps; }, step_cost);
}

/// The controller of the game's own code: its update, isDown and wasPressed.
class Pad {
public:
    explicit Pad(Engine& engine_) : engine{engine_}, site{skip_intro_site(engine_.build.c_str())} {
        std::uint8_t* slot = engine.Follow(site->update + 0x49);
        const std::uint64_t read = Address(&Read);
        std::memcpy(slot, &read, 8);
        methods[5] = Address(engine.memory.at + site->is_down);
        const std::uint64_t table = Address(methods);
        std::memcpy(object, &table, 8);
    }
    void Update() {
        g_pad = this;
        ++reads;
        engine.Call<void>(site->update, object);
    }
    bool Down(int button) { return engine.Call<bool>(site->is_down, object, button); }
    bool Pressed(int button) { return engine.Call<bool>(site->was_pressed, object, button); }

    std::function<std::uint32_t()> buttons = [] { return 0u; };
    std::uint64_t reads = 0;
    std::uint8_t* Current() { return object + 0x18; }
    std::uint8_t* Previous() { return object + 0x90; }

private:
    static inline Pad* g_pad = nullptr;
    static GUEST_HOOK_ABI int Read(int, std::uint8_t* data) {
        const std::uint32_t buttons = g_pad->buttons();
        std::memset(data, 0, 0x78);
        std::memcpy(data, &buttons, 4);
        return 0;
    }
    Engine& engine;
    const SkipIntroSite* site;
    std::uintptr_t methods[32] = {};
    alignas(16) std::uint8_t object[0x200] = {};
};

} // namespace m6m8eg
