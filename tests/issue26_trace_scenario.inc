// Included once per copy of the GPU trace, in a namespace that uses it: records one scenario and prints its trace.
static void Submit(Timeline timeline, u64 tick) {
    Record(Event::Submit, tick, 1, tick - 1, u64(timeline) << 32);
    SetSubmittedTick(timeline, tick);
}

static void Dispatches(u32 first, u32 count, Issue26::Shape shape) {
    for (u32 i = first; i < first + count; ++i) {
        const Issue26::Dispatch d = Issue26::MakeDispatch(i, shape);
        SetLastDispatch(d.cs, d.args ? PackIndirect(d.args) : PackGroups(d.x, d.y, d.z));
        NoteResources(PipelineKind::Compute, nullptr, 0, d.barrier, 1);
    }
}

static void WriteConcurrently() {
    std::atomic<u32> writing{Issue26::Writers};
    std::vector<std::thread> threads;
    for (u32 writer = 0; writer < Issue26::Writers; ++writer) {
        threads.emplace_back([&writing, writer] {
            for (u32 i = 0; i < Issue26::DispatchesPerWriter; ++i) {
                SetLastDispatch(0x100u * (writer + 1) + i, PackGroups(writer + 1, i + 1, 1));
            }
            writing.fetch_sub(1);
        });
    }
    threads.emplace_back([&writing] {
        for (u64 tick = Issue26::PresentTick; writing.load() != 0; ++tick) {
            Submit(Timeline::Present, tick);
        }
    });
    for (std::thread& thread : threads) {
        thread.join();
    }
}

void RunScenario(Issue26::Scenario scenario) {
    using Issue26::LostTick;
    using Issue26::Scenario;
    using Issue26::Shape;
    Dispatches(500, 5, Shape::Mixed);
    Submit(Timeline::Draw, LostTick - 1);
    SetCompletedTick(Timeline::Draw, LostTick - 1);
    switch (scenario) {
    case Scenario::LostSubmission:
        for (const u32 cs : Issue26::Shaders) {
            NoteShaders(PipelineKind::Compute, cs, cs == 0x2d04be9f ? 4 : 0);
        }
        Dispatches(0, 25, Shape::Mixed);
        Submit(Timeline::Present, Issue26::PresentTick);
        Submit(Timeline::Flip, 7);
        Dispatches(25, 15, Shape::Mixed);
        Submit(Timeline::Draw, LostTick);
        Dispatches(600, 2, Shape::Direct);
        break;
    case Scenario::FullHistory:
        Dispatches(0, Issue26::NumShaders + 88, Shape::Direct);
        Submit(Timeline::Draw, LostTick);
        break;
    case Scenario::OneTooMany:
        Dispatches(0, Issue26::NumShaders + 89, Shape::Direct);
        Submit(Timeline::Draw, LostTick);
        break;
    case Scenario::Wraparound:
        Dispatches(0, 1000, Shape::Indirect);
        Submit(Timeline::Draw, LostTick);
        break;
    case Scenario::LongStall:
        Dispatches(0, Issue26::NumShaders, Shape::Mixed);
        Submit(Timeline::Draw, LostTick);
        for (u32 i = 1; i < 80; ++i) {
            Dispatches(700 + i, 1, Shape::Direct);
            Submit(Timeline::Draw, LostTick + i);
        }
        break;
    case Scenario::Neighbours:
        Dispatches(0, Issue26::NumShaders, Shape::Mixed);
        Submit(Timeline::Draw, LostTick);
        Dispatches(100, 3, Shape::Mixed);
        Submit(Timeline::Draw, LostTick + 1);
        NoteShaders(PipelineKind::Graphics, 0xba848b76, 0, 0xb1b00b34);
        Submit(Timeline::Draw, LostTick + 2);
        break;
    case Scenario::ConcurrentWriters:
        WriteConcurrently();
        Submit(Timeline::Draw, LostTick);
        break;
    case Scenario::Count:
        return;
    }
    VulkanFailure("semwait", -4, LostTick);
    VulkanFailure("present", -4, Issue26::PresentTick, Timeline::Present);
}
