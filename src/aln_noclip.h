// No Clip: switches the player machine's own developer free-movement mode (the `wallhack` handler, which moves a marker
// with the stick and places the character on the highest ground its layer-20 ray finds from 100 above to 100 below it).
// No Clip steers that marker at the character's walking speed and gives the placement the character's own height, so it
// goes through obstacles instead of onto them, and only leaves free movement where ground holds it. The rigid body is
// never changed: floors keep holding it. Logic only, no game memory.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>

namespace aln::noclip {

// Player 1 only: the shared co-op camera makes another slot's free movement unreliable.
inline constexpr int kSlot = 0;

inline constexpr int64_t kOwnerStaleMs = 500;    // a second machine for the slot takes over only after this silence
inline constexpr float kFreeDistance = 1.0f;     // walking this far after leaving free movement proves the spot
inline constexpr int64_t kSettleLimitMs = 30000;
inline constexpr int64_t kStuckMs = 750;         // stick held without moving this long: stuck in geometry
inline constexpr float kStickHeld = 0.5f;
inline constexpr float kStuckDistance = 0.25f;
inline constexpr float kEjectStep = 2.5f;        // one frame's horizontal jump that walking cannot make
inline constexpr float kFallDrop = 3.0f;         // this far below the ground it stood on, the character is not on it
inline constexpr float kOnGround = 1.0f;         // the character's height this close to the held height
// The handler moves the marker by to_3d_dir(move_dir) * 10 * delta_t * move_speed * ramp, the ramp growing while the stick
// is held; No Clip divides the ramp out and replaces the 10 with the character's measured walking speed.
inline constexpr float kFreeMoveBaseRate = 10.0f;
inline constexpr float kMaxMoveSpeed = 2.0f;     // the top of move_speed the locomotion maps to the behaviour velocity
inline constexpr float kMaxStepSeconds = 0.1f;   // one frame's step never covers more walking than this (a hitch)
inline constexpr int64_t kWalkWindowMs = 400;    // normal walking measured over at least this long
inline constexpr int64_t kWalkHitchMs = 100;     // a longer gap between frames restarts the measurement
// Ground this far above or below the held height is a stair step or a slope, followed at kMaxSlope per unit of
// horizontal movement; anything further is an obstacle's top or a gap, and the height is kept.
inline constexpr float kStepUp = 0.4f;
inline constexpr float kStepDown = 0.4f;
inline constexpr float kMaxSlope = 1.0f;
inline constexpr float kFollowMin = 0.02f;
inline constexpr float kOnSurface = 0.1f;        // the held height this close to the ground under it: standing on it
inline constexpr float kHeldSpot = 0.5f;         // the body this close to a placement on ground: that spot holds it
// The body is read a physics step after each placement. With nothing under it, it ends that step a steady distance under
// the placed height (alienation_235: 0.50 rising to 0.58, never more), which the next placement undoes; a fall is the body
// getting further under from one frame to the next.
inline constexpr float kSagLimit = 0.5f;         // the body this far under the held height after the physics step
inline constexpr int64_t kSagPersistMs = 500;    // ... watched for this long
inline constexpr float kSagGrowth = 0.5f;        // ... and getting this much further under in that time: a fall
inline constexpr float kFollowDistance = 1.5f;   // the character followed the marker this far: movement works
inline constexpr float kArrived = 1.5f;
inline constexpr float kBehind = 4.0f;           // the character this far behind the marker for kBehindMs: report it
inline constexpr int64_t kBehindMs = 2000;
inline constexpr int kPlaceAttempts = 3;         // frames the game gets to put the character back at the safe spot
inline constexpr int kRecoveries = 2;            // restored spots that fail again before No Clip stays on instead
inline constexpr float kWorldLimit = 1.0e6f;

struct Vec3 {
    float x = 0.0f, y = 0.0f, z = 0.0f;
};

// Y is up in the game's world.
inline float Horizontal(const Vec3& a, const Vec3& b) {
    return std::hypot(a.x - b.x, a.z - b.z);
}

inline bool Usable(const Vec3& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) && std::fabs(v.x) < kWorldLimit &&
           std::fabs(v.y) < kWorldLimit && std::fabs(v.z) < kWorldLimit;
}

// What the game shows this frame for the slot's player machine.
struct Frame {
    int64_t now_ms = 0;
    uint32_t machine = 0;   ///< the machine's handle; another one is another player object
    bool wanted = false;
    bool scripted = false;  ///< dead or under scripted control (vehicle, climb, vault, grab, ragdoll, respawn, teleport)
    bool free_mode = false; ///< the game's `wallhack` flag
    bool has_pos = false;
    Vec3 pos;
    bool has_marker = false;
    Vec3 marker;
    float move_speed = 0.0f;
    bool rushing = false;
    float walk_rate = 0.0f; ///< the character's measured walking speed per unit of move_speed; 0 when not measured
};

// The free-movement ground probe's answer for the marker, before the game places the character there.
struct Probe {
    uint32_t machine = 0;
    bool hit = false;
    bool has_at = false;
    Vec3 at;            ///< the ground point the game would place the character on
    bool has_marker = false;
    Vec3 marker;
};

enum class Event : uint8_t {
    None,
    Enabled,
    Disabled,
    Rejected,
    RecoveryFailed,
    MovementActive,
    MovementBlocked,
    GroundRejected,
    BelowGround,
    Restored,
    Confirmed,
    Crossing,
    Returning,
    FallSkipped,
    GroundReset,
    GroundResetFailed,
};

// The body found under the held height while free movement places it: what was wanted, where the body was, and what No
// Clip did about it.
struct Correction {
    bool report = false;
    bool kept = true;        ///< left to the next placement where the marker is; false: back to the last safe ground
    bool supported = false;  ///< the probe found ground at the held height under the character
    Vec3 wanted, body, to;
    float first = 0.0f, last = 0.0f;  ///< how far under the held height the body was at the start and the end of the watch
    int64_t ms = 0;
};

struct Decision {
    bool ignored = false; ///< another machine owns the slot; nothing changes
    bool toggle = false;  ///< flip the game's free-movement flag this frame
    bool place = false;   ///< the next free-movement step starts from `at`
    Vec3 at;
    Event event = Event::None;
    Correction correction;
};

inline int DescribeCorrection(const Correction& c, char* out, size_t size) {
    const char* ground = c.supported ? "yes" : "no";
    if (c.kept)
        return std::snprintf(out, size,
                             "No Clip body offset steady: held height %.2f, body %.2f (%.2f under, %.2f at the start of %lld "
                             "ms), ground at that height %s; one physics step after each placement, the crossing goes on",
                             c.wanted.y, c.body.y, c.last, c.first, static_cast<long long>(c.ms), ground);
    return std::snprintf(out, size,
                         "No Clip falling: held height %.2f, body %.2f, %.2f under after %.2f at the start of %lld ms (%.2f "
                         "further), ground at that height %s; back to the last safe ground (%.2f, %.2f, %.2f)",
                         c.wanted.y, c.body.y, c.last, c.first, static_cast<long long>(c.ms), c.last - c.first, ground,
                         c.to.x, c.to.y, c.to.z);
}

struct GroundDecision {
    bool accept = true;      ///< false: the game takes its own "no ground" path and places nothing this frame
    bool set_height = false; ///< the hit point's height becomes `height` before the game places the character there
    float height = 0.0f;
    bool place = false;      ///< the next free-movement step starts from `at` (the last accepted marker)
    Vec3 at;
    Event event = Event::None;
};

// The character's own walking speed per unit of move_speed, from its normal movement (the game moves it by animation, so
// no script value holds it). The fastest steady window counts, never more than the free-movement base.
class WalkRate {
public:
    // `normal`: alive, under the player's control, not rushing and not in free movement. `factor`: the speed factor
    // the body moves at; the rate is kept per unit of it, from windows that held one factor throughout.
    void Observe(int64_t now_ms, bool normal, const Vec3& pos, float move_speed, float factor = 1.0f) {
        if (!normal || move_speed < kStickHeld || !Usable(pos) || !(factor > 0.0f) || !std::isfinite(factor)) {
            active_ = false;
            return;
        }
        const int64_t gap = now_ms - last_ms_;
        if (!active_ || gap <= 0 || gap > kWalkHitchMs || Horizontal(pos, last_) > kEjectStep ||
            std::fabs(factor - factor_) > kFactorTolerance * factor_) {
            Start(now_ms, pos);
            factor_ = factor;
            return;
        }
        distance_ += Horizontal(pos, last_);
        stick_seconds_ += move_speed * float(gap) / 1000.0f;
        last_ = pos;
        last_ms_ = now_ms;
        if (now_ms - start_ms_ < kWalkWindowMs) return;
        const float rate = distance_ / stick_seconds_ / factor_;
        if (rate > rate_ && rate <= kFreeMoveBaseRate) rate_ = rate;
        Start(now_ms, pos);
    }

    float rate() const { return rate_; }

private:
    void Start(int64_t now_ms, const Vec3& pos) {
        active_ = true;
        start_ms_ = last_ms_ = now_ms;
        last_ = pos;
        distance_ = stick_seconds_ = 0.0f;
    }

    static constexpr float kFactorTolerance = 0.01f;

    bool active_ = false;
    int64_t start_ms_ = 0, last_ms_ = 0;
    Vec3 last_;
    float distance_ = 0.0f, stick_seconds_ = 0.0f;
    float factor_ = 1.0f;
    float rate_ = 0.0f;
};

inline constexpr int kSteps = 5;          // the instruction after the toggle branch, getv, true, eq, the test
inline constexpr int kTraceFrame = 2;     // the free-movement frame whose checkpoints are listed in order
inline constexpr int kTraceLength = 12;
inline constexpr size_t kLiveBytes = 14;  // from the instruction after the toggle branch to the end of the test

// What the free-movement handler did since No Clip went on, counted at its traps. Player 1's machine unless "any".
struct Flow {
    bool hooks = false;       ///< both checkpoints (after the toggle branch, the block's test) are trapped
    uint32_t owner = 0;       ///< Player 1's machine
    uint32_t other = 0;       ///< the first other machine seen at a checkpoint
    int frames = 0;           ///< the toggle branch ran with free movement on
    int wallhack_on = 0;      ///< ... with `wallhack` set
    int after_toggle = 0;     ///< the instruction after the toggle branch ran
    int any_after_toggle = 0;
    int entered = 0;          ///< the block's `wallhack == true` test ran and was true
    int skipped = 0;          ///< ... and was false
    int any_tests = 0;
    int stores = 0;           ///< the marker store ran
    int moved = 0;            ///< ... with a marker that differs from the stored one
    int replaced = 0;         ///< ... with No Clip's own marker
    int probes = 0;           ///< the ground probe's branch ran
    int unreadable = 0;       ///< ... without a bool on top
    int hits = 0;
    int accepted = 0;         ///< hits the game was let place the character on
    int test_unreadable = 0;  ///< the test ran without a bool on top
    int steps[kSteps] = {};   ///< Player 1's arrivals at each instruction from the toggle branch to the test
    int depth[kSteps] = {};   ///< the VM stack depth at the first arrival
    uint32_t trace[kTraceLength] = {};
    int trace_len = 0;
    bool has_live = false, live_matches = false;
    uint8_t live[kLiveBytes] = {};
};

inline const char* StepName(int index) {
    static const char* const names[kSteps] = {"reserve 2", "getv wallhack", "true", "eq", "jt (the block's test)"};
    return index >= 0 && index < kSteps ? names[index] : "";
}

// The first of the test's instructions Player 1 never reached after reaching the one before it, or -1.
inline int FirstMissedStep(const Flow& f) {
    for (int i = 1; i < kSteps; ++i)
        if (f.steps[i - 1] > 0 && f.steps[i] == 0) return i;
    return -1;
}

// One frame of evidence for where the character stops following the marker, gathered at the start of the next frame:
// the probe and the placement request of the last frame, and where the physics step left the body.
struct Sample {
    float stick = 0.0f;
    Vec3 marker;
    bool probed = false, hit = false, accepted = false;
    Vec3 ground;                ///< the point the probe found
    bool body_read = false;     ///< the rigid body's own set-transform request could be read
    bool pending = false;       ///< that request still waits for the physics sync
    Vec3 request;
    bool has_body = false;
    Vec3 body;                  ///< the character's `pos`: its rigid body after the physics step
    bool has_view = false;
    Vec3 view;                  ///< the script's `transform`: what the scene was given
    Flow flow;
};

enum class Stage : uint8_t {
    Following,
    NoProbe,
    NoGround,
    Refused,
    Unreadable,
    NotRequested,
    NotApplied,
    MovedBack,
    HookUnverified,
    NotObserved,
    OtherInstance,
    TestNotReached,
    LiveBytesDiffer,
    StepNotReached,
    ConditionFalse,
    BlockAborted,
    MarkerNotUpdated,
    ProbeNotReached,
    ProbeUnreadable,
};

inline constexpr int kSnapshotSamples = 1;
inline constexpr float kSameSpot = 0.25f;

// Only what the counts show: a checkpoint that counted nothing says nothing about the condition after it.
inline Stage Classify(const Sample& s) {
    const Flow& f = s.flow;
    if (!f.hooks) return Stage::HookUnverified;
    const int tests = f.entered + f.skipped;
    if (f.frames > 0 && f.after_toggle == 0 && tests == 0)
        return f.any_after_toggle + f.any_tests > 0 ? Stage::OtherInstance : Stage::NotObserved;
    if (f.has_live && !f.live_matches) return Stage::LiveBytesDiffer;
    if (FirstMissedStep(f) > 0) return Stage::StepNotReached;
    if (f.after_toggle > 0 && tests == 0) return Stage::TestNotReached;
    if (f.entered == 0 && f.skipped > 0) return Stage::ConditionFalse;
    if (f.entered > 0 && f.stores == 0) return Stage::BlockAborted;
    if (f.stores > 0 && f.moved == 0 && f.replaced == 0) return Stage::MarkerNotUpdated;
    if (f.stores > 0 && f.probes == 0) return Stage::ProbeNotReached;
    if (f.probes > 0 && f.unreadable == f.probes) return Stage::ProbeUnreadable;
    if (!s.probed) return Stage::NoProbe;
    if (!s.hit) return Stage::NoGround;
    if (!s.accepted) return Stage::Refused;
    if (!s.body_read) return Stage::Unreadable;
    if (Horizontal(s.request, s.ground) > kSameSpot) return Stage::NotRequested;
    if (s.pending) return Stage::NotApplied;
    if (!s.has_body || Horizontal(s.body, s.ground) > kArrived) return Stage::MovedBack;
    return Stage::Following;
}

inline const char* StageText(Stage stage) {
    switch (stage) {
    case Stage::Following: return "nothing: the character is at the placement";
    case Stage::NoProbe: return "the free-movement placement did not run (no ground probe last frame)";
    case Stage::NoGround: return "the ground probe found no ground under the marker";
    case Stage::Refused: return "No Clip refused the ground under the marker";
    case Stage::Unreadable: return "unknown: the rigid body's request could not be read";
    case Stage::NotRequested: return "the game did not request the placement on the rigid body";
    case Stage::NotApplied: return "the placement request is still waiting: the physics sync did not apply it";
    case Stage::MovedBack: return "the request was applied, then the physics step moved the body away from it";
    case Stage::HookUnverified: return "ENTRY_HOOK_UNVERIFIED: the checkpoints are not trapped in this script";
    case Stage::NotObserved:
        return "ENTRY_NOT_OBSERVED: no machine ran the instruction after the toggle branch or the block's test";
    case Stage::OtherInstance:
        return "ENTRY_NOT_OBSERVED: only another machine ran the checkpoints, not the one the toggle branch belongs to";
    case Stage::TestNotReached:
        return "ENTRY_NOT_OBSERVED: the instruction after the toggle branch runs, the block's wallhack test does not";
    case Stage::LiveBytesDiffer:
        return "ENTRY_NOT_OBSERVED: the bytes the game runs after the toggle branch are not the patched script";
    case Stage::StepNotReached:
        return "ENTRY_NOT_OBSERVED: the first instruction never reached is named in `first missed`";
    case Stage::ConditionFalse: return "CONDITION_FALSE: the block's wallhack test ran and was false";
    case Stage::BlockAborted: return "BLOCK_ABORTED: CONDITION_TRUE, then the block stops before the marker store";
    case Stage::MarkerNotUpdated: return "MARKER_NOT_UPDATED: the marker store runs but never moves the marker";
    case Stage::ProbeNotReached: return "GROUND_PROBE_NOT_REACHED: the marker moves, the block stops before the probe";
    case Stage::ProbeUnreadable: return "the ground probe runs but No Clip cannot read its answer";
    }
    return "";
}

// The one snapshot line of an activation (game coordinates, Y up); returns snprintf's count.
inline int Describe(const Sample& s, char* out, size_t size) {
    char probe[96], request[96], body[96], view[64];
    if (!s.probed) std::snprintf(probe, sizeof(probe), "did not run");
    else if (!s.hit) std::snprintf(probe, sizeof(probe), "no ground");
    else
        std::snprintf(probe, sizeof(probe), "ground (%.2f, %.2f, %.2f) %s", s.ground.x, s.ground.y, s.ground.z,
                      s.accepted ? "accepted" : "refused");
    if (!s.body_read) std::snprintf(request, sizeof(request), "unreadable");
    else
        std::snprintf(request, sizeof(request), "(%.2f, %.2f, %.2f) %s", s.request.x, s.request.y, s.request.z,
                      s.pending ? "pending" : "applied");
    if (!s.has_body) std::snprintf(body, sizeof(body), "unknown");
    else
        std::snprintf(body, sizeof(body), "(%.2f, %.2f, %.2f), %.2f from the probe's ground", s.body.x, s.body.y,
                      s.body.z, Horizontal(s.body, s.ground));
    if (!s.has_view) std::snprintf(view, sizeof(view), "unknown");
    else std::snprintf(view, sizeof(view), "(%.2f, %.2f, %.2f)", s.view.x, s.view.y, s.view.z);
    const Flow& f = s.flow;
    char steps[160], trace[160], live[64];
    int at = 0;
    for (int i = 0; i < kSteps; ++i)
        at += std::snprintf(steps + at, sizeof(steps) - size_t(at), "%s%s %d (depth %d)", i ? ", " : "", StepName(i),
                            f.steps[i], f.depth[i]);
    const int missed = FirstMissedStep(f);
    at = 0;
    trace[0] = 0;
    for (int i = 0; i < f.trace_len && i < kTraceLength; ++i)
        at += std::snprintf(trace + at, sizeof(trace) - size_t(at), "%s%#x", i ? " " : "", f.trace[i]);
    at = 0;
    live[0] = 0;
    for (size_t i = 0; f.has_live && i < kLiveBytes; ++i) at += std::snprintf(live + at, sizeof(live) - size_t(at), "%02x", f.live[i]);
    char extra[512];
    std::snprintf(extra, sizeof(extra), "steps: %s; first missed %s; frame %d trace [%s]; live bytes %s (%s)", steps,
                  missed > 0 ? StepName(missed) : "none", kTraceFrame, trace, f.has_live ? live : "unread",
                  !f.has_live ? "-" : f.live_matches ? "as patched" : "NOT as patched");
    return std::snprintf(
        out, size,
        "No Clip snapshot: checkpoints %s, machine %#x (other %#x); frames %d with wallhack set %d, after the toggle "
        "branch %d (any machine %d), block test true %d false %d (any machine %d), marker stores %d moved %d by No Clip "
        "%d, probes %d unreadable %d hits %d accepted %d; stick %.2f, marker (%.2f, %.2f, %.2f), last probe %s, body "
        "request %s, character %s, scene %s; %s; stops at: %s",
        f.hooks ? "trapped" : "missing", f.owner, f.other, f.frames, f.wallhack_on, f.after_toggle, f.any_after_toggle,
        f.entered, f.skipped, f.any_tests, f.stores, f.moved, f.replaced, f.probes, f.unreadable, f.hits, f.accepted,
        s.stick, s.marker.x, s.marker.y, s.marker.z, probe, request, body, view, extra, StageText(Classify(s)));
}

enum class Phase : uint8_t { Off, Free, Settling, Recovering };

enum class Problem : uint8_t { None, Stuck, Ejected, Fell };

class Control {
public:
    Decision Step(const Frame& f) {
        Decision d;
        reset_pending_ = false;
        if (phase_ != Phase::Free) reset_requested_ = false;
        if (!Adopt(f)) {
            d.ignored = true;
            return d;
        }
        const bool pos_ok = f.has_pos && Usable(f.pos);
        if (!f.wanted) asked_ = false;
        switch (phase_) {
        case Phase::Off: StepOff(f, pos_ok, false, d); break;
        case Phase::Free: StepFree(f, pos_ok, d); break;
        case Phase::Settling: StepSettling(f, pos_ok, d); break;
        case Phase::Recovering: StepRecovering(f, pos_ok, d); break;
        }
        return d;
    }

    // The ground the probe found under this frame's marker gives the placement its height: ground near the held height is
    // followed gradually; an obstacle's top above it or a gap below it keeps the height. Nothing found at all (the edge of
    // the level) keeps the character where it is and the marker there.
    GroundDecision Ground(const Probe& p) {
        GroundDecision g;
        if (!owned_ || p.machine != owner_ || (phase_ != Phase::Free && phase_ != Phase::Recovering)) return g;
        if (phase_ == Phase::Free && reset_pending_) {
            reset_pending_ = false;
            if (!p.hit || !p.has_at || !Usable(p.at) || !p.has_marker || Horizontal(p.marker, reset_at_) > kSameSpot) {
                g.accept = false;
                g.event = Event::GroundResetFailed;
                return g;
            }
            const Vec3 at{reset_at_.x, p.at.y, reset_at_.z};
            height_ = p.at.y;
            good_ = at;
            // The probe hit is only a placement; the next free step confirms the body holds it before it becomes safe.
            has_candidate_ = true;
            candidate_ = at;
            unsupported_ = false;
            sag_since_ms_ = sag_check_ms_ = behind_since_ms_ = -1;
            g.set_height = true;
            g.height = height_;
            g.place = true;
            g.at = at;
            g.event = Event::GroundReset;
            return g;
        }
        if (!p.hit || !p.has_at || !Usable(p.at)) {
            g.accept = false;
            if (phase_ == Phase::Free) {
                g.place = true;
                g.at = good_;
            }
            if (!ground_reported_) {
                ground_reported_ = true;
                g.event = Event::GroundRejected;
            }
            return g;
        }
        g.set_height = true;
        if (phase_ == Phase::Recovering) {
            g.height = target_.y;
            return g;
        }
        const bool marker_ok = p.has_marker && Usable(p.marker);
        const float rise = p.at.y - height_;
        const bool level = rise <= kStepUp && rise >= -kStepDown;
        if (level) {
            const float limit = kFollowMin + (marker_ok ? Horizontal(p.marker, good_) : 0.0f) * kMaxSlope;
            height_ += std::clamp(rise, -limit, limit);
        }
        unsupported_ = !level || std::fabs(p.at.y - height_) > kOnSurface;
        g.height = height_;
        if (marker_ok) good_ = {p.marker.x, height_, p.marker.z};
        has_candidate_ = !unsupported_ && marker_ok;
        candidate_ = good_;
        if (!level && !crossing_reported_) {
            crossing_reported_ = true;
            g.event = Event::Crossing;
        }
        return g;
    }

    // The marker this frame stores: the game's own step from `stored` to `next` without its ramp, at the walking speed
    // times Movement Speed's multiplier, at the held height. Only while the slot's machine moves freely; otherwise `next`
    // as the game made it.
    Vec3 Steer(uint32_t machine, const Vec3& stored, const Vec3& next, float ramp, int multiplier = 1) const {
        if (!owned_ || machine != owner_ || phase_ != Phase::Free || !Usable(stored) || !Usable(next)) return next;
        const float speed = rate_ * float(std::max(multiplier, 1));
        const float scale = speed / (kFreeMoveBaseRate * (std::isfinite(ramp) && ramp > 1.0f ? ramp : 1.0f));
        float dx = (next.x - stored.x) * scale, dz = (next.z - stored.z) * scale;
        const float length = std::hypot(dx, dz), cap = speed * kMaxMoveSpeed * kMaxStepSeconds;
        if (length > cap) {
            dx *= cap / length;
            dz *= cap / length;
        }
        return {stored.x + dx, height_, stored.z + dz};
    }

    // The game's own fall_through drop of the free-movement handler: skipped while No Clip moves the slot's machine, as
    // the character crosses pit triggers at the held height. Returns the event to log (once per enable).
    bool SkipsFall(uint32_t machine) const {
        return owned_ && machine == owner_ && (phase_ == Phase::Free || phase_ == Phase::Recovering);
    }
    Event FallSkipped() {
        if (fall_reported_) return Event::None;
        fall_reported_ = true;
        return Event::FallSkipped;
    }

    // The next free-movement frame probes the ground under the character and places it there, keeping its horizontal
    // position. Ignored unless the slot is moving freely.
    void RequestGroundReset() { reset_requested_ = true; }

    // The slot's machine is gone (level change, quit): the next one starts clean.
    void Reset() { *this = Control{}; }

    Phase phase() const { return phase_; }
    bool idle() const { return phase_ == Phase::Off; }
    uint32_t owner() const { return owner_; }
    bool held() const { return held_; }
    bool has_safe() const { return has_safe_; }
    const Vec3& safe() const { return safe_; }
    float height() const { return height_; }
    float rate() const { return rate_; }
    bool measured() const { return measured_; }
    // Free movement keeps leaving the character behind: the next frames are sampled once per enable.
    bool sampling() const { return phase_ == Phase::Free && samples_left_ > 0; }
    int TakeSample() { return samples_left_ > 0 ? kSnapshotSamples - --samples_left_ : 0; }

private:
    bool Adopt(const Frame& f) {
        if (owned_ && f.machine != owner_ && f.now_ms - last_seen_ <= kOwnerStaleMs) return false;
        if (!owned_ || f.machine != owner_) {
            const bool asked = asked_;
            *this = Control{};
            asked_ = asked;
            owned_ = true;
            owner_ = f.machine;
        }
        last_seen_ = f.now_ms;
        return true;
    }

    // `keep_safe`: back On while the last spot is still being judged; the spot reached through a wall is never safe.
    void Enable(const Frame& f, bool pos_ok, bool keep_safe, Decision& d) {
        if (f.scripted || !pos_ok) {
            if (!asked_) d.event = Event::Rejected;
            asked_ = true;
            return;
        }
        if (!keep_safe || !has_safe_) {
            safe_ = origin_ = f.pos;
            has_safe_ = true;
            recoveries_ = 0;
        }
        asked_ = true;
        followed_ = false;
        behind_reported_ = below_reported_ = ground_reported_ = crossing_reported_ = fall_reported_ = false;
        steady_reported_ = false;
        behind_since_ms_ = sag_since_ms_ = last_free_ms_ = -1;
        samples_left_ = 0;
        height_ = f.pos.y;
        good_ = f.pos;
        unsupported_ = has_candidate_ = false;
        measured_ = f.walk_rate > 0.0f && f.walk_rate <= kFreeMoveBaseRate;
        rate_ = measured_ ? f.walk_rate : kFreeMoveBaseRate;
        if (!f.free_mode) d.toggle = true;
        d.event = Event::Enabled;
        phase_ = Phase::Free;
    }

    void StepOff(const Frame& f, bool pos_ok, bool keep_safe, Decision& d) {
        if (f.wanted) {
            Enable(f, pos_ok, keep_safe, d);
            return;
        }
        if (f.free_mode) Leave(f, pos_ok, d);
    }

    void StepFree(const Frame& f, bool pos_ok, Decision& d) {
        if (!f.free_mode) {
            phase_ = Phase::Off;
            if (f.wanted) StepOff(f, pos_ok, false, d);
            return;
        }
        if (f.scripted) {
            d.toggle = true;
            held_ = false;
            phase_ = Phase::Off;
            return;
        }
        if (reset_requested_) {
            reset_requested_ = false;
            if (f.wanted && pos_ok) {
                reset_pending_ = true;
                reset_at_ = {f.pos.x, height_, f.pos.z};
                d.place = true;
                d.at = reset_at_;
                return;
            }
        }
        if (f.wanted) held_ = false;
        if (pos_ok) ConfirmCandidate(f.pos);
        if (!f.wanted && !held_) {
            if (unsupported_) {
                ReturnFirst(d);
                return;
            }
            Leave(f, pos_ok, d);
            d.event = Event::Disabled;
            return;
        }
        if (!pos_ok) return;
        if (!f.has_marker || !Usable(f.marker)) {
            d.place = true;
            d.at = good_;
            return;
        }
        if (Sagging(f, d)) return;
        const bool on_ground = std::fabs(f.pos.y - height_) <= kOnGround;
        if (!followed_ && on_ground && Horizontal(f.pos, origin_) >= kFollowDistance &&
            Horizontal(f.pos, f.marker) <= kArrived) {
            followed_ = true;
            d.event = Event::MovementActive;
            return;
        }
        if (Horizontal(f.pos, f.marker) <= kBehind) {
            behind_since_ms_ = -1;
        } else if (behind_since_ms_ < 0) {
            behind_since_ms_ = f.now_ms;
        } else if (!behind_reported_ && f.now_ms - behind_since_ms_ >= kBehindMs) {
            behind_reported_ = true;
            samples_left_ = kSnapshotSamples;
            d.event = Event::MovementBlocked;
        }
    }

    // The body under the held height after a physics step: a solver push or a long frame is undone by the next
    // placement where the marker is, so the progress stays. Only when it stays under for kSagPersistMs, placed again
    // every frame, does nothing hold it: then it goes back to the last safe ground, whose floor stops the fall.
    bool Sagging(const Frame& f, Decision& d) {
        const bool hitch = last_free_ms_ >= 0 && f.now_ms - last_free_ms_ > kWalkHitchMs;
        last_free_ms_ = f.now_ms;
        const float sag = height_ - f.pos.y;
        if (sag <= kSagLimit) {
            sag_since_ms_ = -1;
            return false;
        }
        has_candidate_ = false;
        if (hitch) return false;
        if (sag_since_ms_ < 0) {
            sag_since_ms_ = sag_check_ms_ = f.now_ms;
            sag_first_ = sag;
            return false;
        }
        sag_first_ = std::min(sag_first_, sag);
        if (f.now_ms - sag_check_ms_ < kSagPersistMs) return false;
        sag_check_ms_ = f.now_ms;
        Correction c;
        c.wanted = {good_.x, height_, good_.z};
        c.body = f.pos;
        c.supported = !unsupported_;
        c.first = sag_first_;
        c.last = sag;
        c.ms = f.now_ms - sag_since_ms_;
        if (sag - c.first <= kSagGrowth) {
            c.report = !steady_reported_;
            steady_reported_ = true;
            d.correction = c;
            return false;
        }
        sag_since_ms_ = -1;
        d.place = true;
        d.at = good_ = c.to = safe_;
        height_ = safe_.y;
        unsupported_ = false;
        c.kept = false;
        c.report = true;
        d.correction = c;
        if (!below_reported_) d.event = Event::BelowGround;
        below_reported_ = true;
        return true;
    }

    // A placement on ground at the held height that the body was found at a frame later: that spot holds it.
    void ConfirmCandidate(const Vec3& pos) {
        if (has_candidate_ && Horizontal(pos, candidate_) <= kHeldSpot && std::fabs(pos.y - candidate_.y) <= kOnGround) {
            safe_ = candidate_;
            has_safe_ = true;
        }
        has_candidate_ = false;
    }

    // Off inside an obstacle or over a gap: free movement first carries the character back to the last spot that held it.
    void ReturnFirst(Decision& d) {
        phase_ = Phase::Recovering;
        returning_ = true;
        target_ = safe_;
        attempts_ = 1;
        d.place = true;
        d.at = target_;
        d.event = Event::Returning;
    }

    // Free movement goes off where the character is; the next frames show whether that spot holds it.
    void Leave(const Frame& f, bool pos_ok, Decision& d) {
        d.toggle = true;
        if (!pos_ok || !has_safe_ || f.scripted) {
            phase_ = Phase::Off;
            return;
        }
        Settle(f, f.pos);
    }

    void Settle(const Frame& f, const Vec3& at) {
        phase_ = Phase::Settling;
        settle_start_ms_ = f.now_ms;
        left_at_ = at;
        last_ = at;
        held_since_ms_ = -1;
    }

    Problem Watch(const Frame& f) {
        const Vec3 previous = last_;
        last_ = f.pos;
        if (f.pos.y < left_at_.y - kFallDrop) return Problem::Fell;
        if (!f.rushing && Horizontal(previous, f.pos) > kEjectStep) return Problem::Ejected;
        if (f.move_speed < kStickHeld || f.rushing) {
            held_since_ms_ = -1;
            return Problem::None;
        }
        if (held_since_ms_ < 0) {
            held_since_ms_ = f.now_ms;
            held_at_ = f.pos;
            return Problem::None;
        }
        if (Horizontal(held_at_, f.pos) > kStuckDistance) {
            held_since_ms_ = f.now_ms;
            held_at_ = f.pos;
            return Problem::None;
        }
        return f.now_ms - held_since_ms_ >= kStuckMs ? Problem::Stuck : Problem::None;
    }

    void StepSettling(const Frame& f, bool pos_ok, Decision& d) {
        if (f.wanted) {
            phase_ = Phase::Off;
            StepOff(f, pos_ok, true, d);
            return;
        }
        if (f.free_mode) {
            Leave(f, pos_ok, d);
            return;
        }
        if (f.scripted || f.now_ms - settle_start_ms_ > kSettleLimitMs) {
            phase_ = Phase::Off;
            return;
        }
        if (!pos_ok) return;
        if (Watch(f) == Problem::None) {
            if (Horizontal(left_at_, f.pos) > kFreeDistance && std::fabs(f.pos.y - left_at_.y) <= kFallDrop) {
                phase_ = Phase::Off;
                recoveries_ = 0;
                d.event = Event::Confirmed;
            }
            return;
        }
        if (recoveries_ >= kRecoveries) {
            FailClosed(f, d);
            return;
        }
        // The last spot that held the character first, then the one No Clip was turned on at.
        target_ = recoveries_ == 0 ? safe_ : origin_;
        ++recoveries_;
        phase_ = Phase::Recovering;
        returning_ = false;
        attempts_ = 1;
        d.toggle = true;
        d.place = true;
        d.at = target_;
    }

    // Arrival counts in all three axes: a character under the floor at the right x and z is not back.
    bool AtTarget(const Frame& f, bool pos_ok) const { return pos_ok && SameSpot(f.pos, target_); }

    void StepRecovering(const Frame& f, bool pos_ok, Decision& d) {
        if (f.wanted) {
            phase_ = f.free_mode ? Phase::Free : Phase::Off;
            if (!f.free_mode) StepOff(f, pos_ok, true, d);
            return;
        }
        if (f.free_mode && AtTarget(f, pos_ok)) {
            d.toggle = true;
            d.event = returning_ ? Event::Disabled : Event::Restored;
            Settle(f, f.pos);
            return;
        }
        if (f.scripted) {
            if (f.free_mode) d.toggle = true;
            phase_ = Phase::Off;
            return;
        }
        if (attempts_ >= kPlaceAttempts) {
            // A spot the body cannot be placed at (a solid the ray does not see pushes it out): the enable spot is next.
            if (SameSpot(target_, origin_)) {
                FailClosed(f, d);
                return;
            }
            target_ = origin_;
            attempts_ = 0;
        }
        ++attempts_;
        if (!f.free_mode) d.toggle = true;
        d.place = true;
        d.at = target_;
    }

    static bool SameSpot(const Vec3& a, const Vec3& b) {
        return Horizontal(a, b) <= kArrived && std::fabs(a.y - b.y) <= kOnGround;
    }

    // Never back to normal movement in an unknown spot: free movement stays on at the last target's height and the cheat
    // shows On again.
    void FailClosed(const Frame& f, Decision& d) {
        if (!f.free_mode) d.toggle = true;
        d.place = true;
        d.at = target_;
        d.event = Event::RecoveryFailed;
        held_ = true;
        phase_ = Phase::Free;
        height_ = target_.y;
        good_ = target_;
        unsupported_ = has_candidate_ = false;
        followed_ = true;
        behind_since_ms_ = -1;
    }

    Phase phase_ = Phase::Off;
    bool owned_ = false;
    uint32_t owner_ = 0;
    int64_t last_seen_ = 0;
    bool asked_ = false;
    bool held_ = false;
    bool followed_ = false;
    bool behind_reported_ = false, below_reported_ = false, ground_reported_ = false, crossing_reported_ = false;
    bool fall_reported_ = false, steady_reported_ = false;
    int64_t behind_since_ms_ = -1, sag_since_ms_ = -1, sag_check_ms_ = -1, last_free_ms_ = -1;
    float sag_first_ = 0.0f;
    bool has_safe_ = false;
    Vec3 safe_, origin_, target_;
    float height_ = 0.0f;
    Vec3 good_;
    bool unsupported_ = false;   ///< the last probe found no ground at the held height under the character
    bool has_candidate_ = false; ///< the last placement was on such ground; the next frame shows whether it held
    Vec3 candidate_;
    bool returning_ = false;
    bool reset_requested_ = false; ///< a manual ground reset waits for the next free frame
    bool reset_pending_ = false;   ///< ... and its probe, at the character's own horizontal position
    Vec3 reset_at_;
    float rate_ = kFreeMoveBaseRate;
    bool measured_ = false;
    int64_t settle_start_ms_ = 0;
    Vec3 left_at_, last_, held_at_;
    int64_t held_since_ms_ = -1;
    int attempts_ = 0;
    int recoveries_ = 0;
    int samples_left_ = 0;
};

inline const char* EventText(Event event) {
    switch (event) {
    case Event::Enabled: return "No Clip enabled";
    case Event::Disabled: return "No Clip disabled";
    case Event::Rejected: return "No Clip rejected";
    case Event::RecoveryFailed: return "No Clip safe-position recovery failed: free movement stays on at the safe position";
    case Event::MovementActive: return "No Clip movement active: the character follows the free-movement marker";
    case Event::MovementBlocked: return "No Clip movement blocked: the character stays behind the free-movement marker";
    case Event::GroundRejected: return "No Clip movement held: the ground probe found nothing under the free-movement marker";
    case Event::BelowGround: return "No Clip height not held: the character kept falling, placing it back on the last ground";
    case Event::FallSkipped: return "No Clip: the game's fall-through drop was skipped while moving freely";
    case Event::Crossing: return "No Clip crossing: the character keeps its height through an obstacle or over a gap";
    case Event::Returning: return "No Clip off: returning to the last spot with ground at the character's height first";
    case Event::Restored: return "No Clip safe position restored";
    case Event::Confirmed: return "No Clip off: normal movement confirmed";
    case Event::GroundReset: return "No Clip ground reset: placed on the ground under the character";
    case Event::GroundResetFailed: return "No Clip ground reset failed: no ground under the character";
    case Event::None: break;
    }
    return nullptr;
}

} // namespace aln::noclip
