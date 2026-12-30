// Included once per copy of the tick waits, in a namespace that uses it: the GPU gets from `known` to `reached` while the
// wait for `tick` runs, and then the device is lost.
BugReports01::WaitOutcome LoseDeviceWhileWaiting(u64 known, u64 reached, u64 tick) {
    using namespace Common::DeviceLost;
    struct Stopped {};
    Monitor monitor{Hooks{
        [](const char*) {},
        [](const RootCause&) {},
        [](FaultInfo&) {},
        [](const char*, int) { throw Stopped{}; },
        [] { throw Stopped{}; },
    }};
    TimelineTicks ticks;
    ticks.gpu_tick = known;
    ticks.current_tick = tick + 1;
    u64 counter = known;
    u32 waits = 0;
    try {
        WaitForTick(
            ticks, monitor, Common::GpuTrace::Timeline::Draw, tick,
            [&]() -> s32 {
                ++waits;
                if (counter == reached) {
                    return DeviceLostResult;
                }
                ++counter;
                return Timeout;
            },
            [&](u64& value) {
                value = counter;
                return Success;
            },
            [](const char*, s32, u64) { throw Stopped{}; });
    } catch (const Stopped&) {
        return {ticks.gpu_tick.load(), waits};
    }
    return {};
}
