// Included once per copy of the GPU trace, in a namespace that uses it: submits one history and loses the device.
static void SubmitTick(u64 tick) {
    Record(Event::Submit, tick, 1, tick - 1, u64(Timeline::Draw) << 32);
    SetSubmittedTick(Timeline::Draw, tick);
}

static void RecordTick(const BugReports01::Tick& tick) {
    for (u32 n = 0; n < tick.compute; ++n) {
        NoteShaders(PipelineKind::Compute, BugReports01::ShaderOf(tick, n));
    }
    for (u32 n = 0; n < tick.graphics; ++n) {
        NoteShaders(PipelineKind::Graphics, 0xA0000000u + n, 0, 0xB0000000u + n);
    }
    for (u32 n = 0; n < tick.dispatches; ++n) {
        const BugReports01::Dispatch d = BugReports01::DispatchOf(tick, n);
        SetLastDispatch(d.cs, d.x == 0 ? PackIndirect(0) : PackGroups(d.x, d.y, d.z));
        NoteResources(PipelineKind::Compute, nullptr, 0, true, 1);
    }
    SubmitTick(tick.tick);
}

void Replay(u32 history) {
    if (history == BugReports01::LongStall) {
        SubmitTick(BugReports01::FirstStalledTick - 1);
        SetCompletedTick(Timeline::Draw, BugReports01::FirstStalledTick - 1);
        for (u32 n = 0; n < BugReports01::StallTicks; ++n) {
            RecordTick(BugReports01::StalledTick(n));
        }
        VulkanFailure("semwait", -4, BugReports01::FirstStalledTick + BugReports01::StallTicks - 1);
        return;
    }
    const BugReports01::Report& report = BugReports01::Reports[history];
    SubmitTick(report.completed);
    SetCompletedTick(Timeline::Draw, report.completed);
    for (const BugReports01::Tick& tick : report.ticks) {
        RecordTick(tick);
    }
    VulkanFailure("semwait", -4, report.waited);
}
