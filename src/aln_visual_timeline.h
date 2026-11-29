// SPDX-License-Identifier: GPL-2.0-or-later
// The Visual Diagnostics timeline: one line per record in the run's log (session begin and end, a checkpoint every
// 10 s, anomalies as they are found). The launcher reads the records back from the log and compacts them.
#pragma once

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace AlnVisualTimeline {

inline constexpr int Version = 2;
inline constexpr char SessionBeginPrefix[] = "VISUAL DIAGNOSTICS SESSION BEGIN ";
inline constexpr char CheckpointPrefix[] = "VISUAL DIAGNOSTICS CHECKPOINT ";
inline constexpr char AnomalyPrefix[] = "VISUAL DIAGNOSTICS ANOMALY ";
inline constexpr char SessionEndPrefix[] = "VISUAL DIAGNOSTICS SESSION END ";
inline constexpr char CompactedPrefix[] = "VISUAL DIAGNOSTICS COMPACTED ";
inline constexpr char NotePrefix[] = "VISUAL DIAGNOSTICS NOTE ";
inline constexpr char ReportBegin[] = "VISUAL DIAGNOSTICS TIMELINE BEGIN";
inline constexpr char ReportEnd[] = "VISUAL DIAGNOSTICS TIMELINE END";
inline constexpr unsigned CheckpointSeconds = 10;
inline constexpr std::size_t ReportBudgetBytes = 20 * 1024;
// The last 5 minutes of the newest session keep their 10 s resolution.
inline constexpr std::size_t RecentCheckpoints = 30;
inline constexpr std::size_t MostAnomalyKeys = 256;
inline constexpr std::size_t MostDetailBytes = 300;

enum Field : unsigned {
    T0, T1, F0, F1, Done, Submissions, Passes, Clears, Feedback, FeedbackGeneral, GdsDispatches, GdsIndirect, Fills,
    CopiesIn, CopiesOut, IndirectDraws, GpuArgs, IndirectDispatches, Checks, Missed, Stale, ChangedAfterUpload,
    Uploaded, NotCompared, Pending, Reuploads, NewShaders, NewTextures, ReadbackWaits, ReadbackWaitMs, PresentWaits,
    PresentWaitMs, OverShare, Dropped, Merged, FieldCount
};

inline constexpr const char* FieldNames[FieldCount] = {
    "t0",   "t1",   "f0",   "f1",   "done", "sub",  "pass",    "clr",  "fb",   "fbg",   "gds",
    "gdsi", "fill", "cin",  "cout", "ind",  "gpuargs", "idisp", "chk", "miss", "stale", "late",
    "up",   "nc",   "pend", "reup", "newsh", "newtex", "rbwaits", "rbwaitms", "pwaits", "pwaitms", "over", "drop",
    "n"};

// GPU buffer readback waits (scheduler.Finish for a CPU access to GPU-written memory) and presentation frame waits
// (the GPU command thread waiting for a free presentation frame, about one a frame) are different operations; a
// value is unknown (not shown) when the caller has no such counter.
inline constexpr std::uint64_t Unknown = ~0ull;

struct Checkpoint {
    std::array<std::uint64_t, FieldCount> v{};
    std::uint64_t& operator[](Field f) { return v[f]; }
    std::uint64_t operator[](Field f) const { return v[f]; }
};

inline Checkpoint Merge(const Checkpoint& a, const Checkpoint& b) {
    Checkpoint m;
    for (unsigned f = 0; f < FieldCount; ++f) {
        const bool unknown = a.v[f] == Unknown || b.v[f] == Unknown;
        m.v[f] = unknown ? Unknown : a.v[f] + b.v[f];
    }
    m[T0] = std::min(a[T0], b[T0]);
    m[T1] = std::max(a[T1], b[T1]);
    m[F0] = std::min(a[F0], b[F0]);
    m[F1] = std::max(a[F1], b[F1]);
    return m;
}

enum class Confidence : std::uint8_t { Confirmed, Recovered, Unusual, Omission, Error, Inferred };
inline constexpr const char* ConfidenceNames[] = {"confirmed", "recovered", "unusual", "omission", "error", "inferred"};

// Lower is kept longer when the budget runs out.
inline int Priority(Confidence c) {
    switch (c) {
    case Confidence::Error: return 0;
    case Confidence::Confirmed: return 1;
    case Confidence::Omission: return 2;
    case Confidence::Unusual: return 3;
    case Confidence::Inferred: return 4;
    case Confidence::Recovered: return 5;
    }
    return 6;
}

// One anomaly per (kind, key) and session: the first occurrence with its detail, then how often and until when.
struct Anomaly {
    std::string kind, key, detail;
    Confidence confidence = Confidence::Unusual;
    std::uint64_t first_ms = 0, last_ms = 0, f0 = 0, f1 = 0, submit = 0, count = 0;
};

struct SessionModel {
    std::uint64_t id = 0;
    std::string start;  // what follows "start" on its line
    std::string end;    // what follows "end"; empty while the session runs or after it was interrupted
    std::vector<Checkpoint> checkpoints;
    std::vector<Anomaly> anomalies;
    std::vector<std::string> notes;
    std::uint64_t compacted_checkpoints = 0, omitted_anomalies = 0, omitted_anomaly_events = 0;
    bool has_start = false;

    Anomaly* Find(std::string_view kind, std::string_view key) {
        for (Anomaly& a : anomalies)
            if (a.kind == kind && a.key == key) return &a;
        return nullptr;
    }
};

struct Model {
    std::vector<SessionModel> sessions;
    std::size_t partial_lines = 0, unknown_lines = 0;

    SessionModel& Session(std::uint64_t id) {
        for (SessionModel& s : sessions)
            if (s.id == id) return s;
        sessions.push_back({});
        sessions.back().id = id;
        return sessions.back();
    }
};

// --- Rendering ---------------------------------------------------------------------------------------------------

inline std::string Seconds(std::uint64_t ms) {
    char text[32];
    std::snprintf(text, sizeof(text), "%llu.%llu", static_cast<unsigned long long>(ms / 1000),
                  static_cast<unsigned long long>(ms % 1000 / 100));
    return text;
}

inline std::string CheckpointLine(std::uint64_t session, const Checkpoint& c) {
    std::string line = std::string(CheckpointPrefix) + "S" + std::to_string(session) + " t=" + Seconds(c[T0]) + "-" + Seconds(c[T1]) +
                       " f=" + std::to_string(c[F0]) + "-" + std::to_string(c[F1]);
    const std::uint64_t ms = c[T1] > c[T0] ? c[T1] - c[T0] : 0;
    for (unsigned f = Done; f < FieldCount; ++f) {
        const std::uint64_t v = c.v[f];
        const bool always = f == Done || f == Submissions || f == Passes || f == Merged;
        if (v == Unknown || (v == 0 && !always)) continue;
        line += " ";
        line += FieldNames[f];
        line += "=" + std::to_string(v);
        if (f == Done && ms) {
            char fps[32];
            std::snprintf(fps, sizeof(fps), " fps=%.1f", double(v) * 1000.0 / double(ms));
            line += fps;
        }
    }
    return line;
}

inline std::string AnomalyLine(std::uint64_t session, const Anomaly& a) {
    std::string line = std::string(AnomalyPrefix) + "S" + std::to_string(session) + " t=" + Seconds(a.first_ms) + " kind=" + a.kind +
                       " key=" + a.key + " conf=" + ConfidenceNames[unsigned(a.confidence)] +
                       " n=" + std::to_string(a.count) + " last=" + Seconds(a.last_ms) + " f=" + std::to_string(a.f0) +
                       "-" + std::to_string(a.f1) + " sub=" + std::to_string(a.submit);
    if (!a.detail.empty()) line += " | " + a.detail;
    return line;
}

inline std::vector<std::string> SessionLines(const SessionModel& s) {
    std::vector<std::string> lines;
    const std::string id = "S" + std::to_string(s.id);
    if (s.has_start) lines.push_back(SessionBeginPrefix + id + " " + s.start);
    if (s.compacted_checkpoints || s.omitted_anomalies) {
        lines.push_back(CompactedPrefix + id + " cp=" + std::to_string(s.compacted_checkpoints) +
                        " an=" + std::to_string(s.omitted_anomalies) +
                        " anev=" + std::to_string(s.omitted_anomaly_events));
    }
    // Checkpoints and anomalies in time order; an anomaly at the time of its first occurrence.
    std::size_t c = 0, a = 0;
    std::vector<const Anomaly*> by_time;
    for (const Anomaly& an : s.anomalies) by_time.push_back(&an);
    std::stable_sort(by_time.begin(), by_time.end(),
                     [](const Anomaly* x, const Anomaly* y) { return x->first_ms < y->first_ms; });
    while (c < s.checkpoints.size() || a < by_time.size()) {
        if (a < by_time.size() && (c == s.checkpoints.size() || by_time[a]->first_ms < s.checkpoints[c][T1])) {
            lines.push_back(AnomalyLine(s.id, *by_time[a++]));
        } else {
            lines.push_back(CheckpointLine(s.id, s.checkpoints[c++]));
        }
    }
    for (const std::string& n : s.notes) lines.push_back(NotePrefix + id + " " + n);
    if (!s.end.empty()) lines.push_back(SessionEndPrefix + id + " " + s.end);
    return lines;
}

inline std::string Render(const Model& m) {
    std::string out;
    for (const SessionModel& s : m.sessions)
        for (const std::string& line : SessionLines(s)) out += line + "\n";
    return out;
}

// --- Parsing -----------------------------------------------------------------------------------------------------

inline bool Number(std::string_view text, std::uint64_t& out) {
    const auto r = std::from_chars(text.data(), text.data() + text.size(), out);
    return r.ec == std::errc() && r.ptr == text.data() + text.size();
}

inline bool Milliseconds(std::string_view text, std::uint64_t& out) {
    const std::size_t dot = text.find('.');
    std::uint64_t whole = 0, tenth = 0;
    if (!Number(text.substr(0, dot), whole)) return false;
    if (dot != std::string_view::npos && (!Number(text.substr(dot + 1), tenth) || tenth > 9)) return false;
    out = whole * 1000 + tenth * 100;
    return true;
}

inline bool Range(std::string_view text, std::uint64_t& a, std::uint64_t& b, bool seconds) {
    const std::size_t dash = text.find('-');
    if (dash == std::string_view::npos) return false;
    return seconds ? Milliseconds(text.substr(0, dash), a) && Milliseconds(text.substr(dash + 1), b)
                   : Number(text.substr(0, dash), a) && Number(text.substr(dash + 1), b);
}

template <typename Fn>
inline void Tokens(std::string_view text, Fn&& fn) {
    while (!text.empty()) {
        const std::size_t space = text.find(' ');
        const std::string_view token = text.substr(0, space);
        const std::size_t eq = token.find('=');
        if (eq != std::string_view::npos) fn(token.substr(0, eq), token.substr(eq + 1));
        if (space == std::string_view::npos) break;
        text.remove_prefix(space + 1);
    }
}

inline bool ParseCheckpoint(std::string_view rest, Checkpoint& c) {
    bool times = false, frames = false;
    c[Merged] = 1;
    c[ReadbackWaits] = c[ReadbackWaitMs] = c[PresentWaits] = c[PresentWaitMs] = Unknown;
    Tokens(rest, [&](std::string_view key, std::string_view value) {
        if (key == "t") times = Range(value, c.v[T0], c.v[T1], true);
        else if (key == "f") frames = Range(value, c.v[F0], c.v[F1], false);
        else
            for (unsigned f = Done; f < FieldCount; ++f)
                if (key == FieldNames[f]) Number(value, c.v[f]);
    });
    return times && frames;
}

inline bool ParseAnomaly(std::string_view rest, Anomaly& a) {
    const std::size_t bar = rest.find(" | ");
    if (bar != std::string_view::npos) a.detail = std::string(rest.substr(bar + 3));
    bool t = false, kind = false, key = false;
    Tokens(rest.substr(0, bar), [&](std::string_view k, std::string_view v) {
        if (k == "t") t = Milliseconds(v, a.first_ms);
        else if (k == "kind") kind = !(a.kind = std::string(v)).empty();
        else if (k == "key") key = !(a.key = std::string(v)).empty();
        else if (k == "n") Number(v, a.count);
        else if (k == "last") Milliseconds(v, a.last_ms);
        else if (k == "f") Range(v, a.f0, a.f1, false);
        else if (k == "sub") Number(v, a.submit);
        else if (k == "conf")
            for (unsigned i = 0; i < std::size(ConfidenceNames); ++i)
                if (v == ConfidenceNames[i]) a.confidence = Confidence(i);
    });
    return t && kind && key;
}

// Appended copies of an anomaly carry its totals so far: the newest wins, the first occurrence stays.
inline void Fold(SessionModel& s, Anomaly a) {
    if (Anomaly* old = s.Find(a.kind, a.key)) {
        old->count = std::max(old->count, a.count);
        old->last_ms = std::max(old->last_ms, a.last_ms);
        old->first_ms = std::min(old->first_ms, a.first_ms);
        old->f0 = std::min(old->f0, a.f0);
        old->f1 = std::max(old->f1, a.f1);
        if (old->detail.empty()) old->detail = std::move(a.detail);
        return;
    }
    s.anomalies.push_back(std::move(a));
}

enum class LineType { None, Begin, Checkpoint, Anomaly, End, Compacted, Note };

// A log line that is a timeline record, and what follows its prefix.
inline LineType TypeOf(std::string_view line, std::string_view& rest) {
    static constexpr std::pair<const char*, LineType> prefixes[] = {
        {SessionBeginPrefix, LineType::Begin}, {CheckpointPrefix, LineType::Checkpoint}, {AnomalyPrefix, LineType::Anomaly},
        {SessionEndPrefix, LineType::End},     {CompactedPrefix, LineType::Compacted},   {NotePrefix, LineType::Note}};
    const std::size_t at = line.find("VISUAL DIAGNOSTICS ");
    if (at == std::string_view::npos) return LineType::None;
    line.remove_prefix(at);
    for (const auto& [prefix, type] : prefixes) {
        if (line.starts_with(prefix)) {
            rest = line.substr(std::string_view(prefix).size());
            return type;
        }
    }
    return LineType::None;
}

// False for a line that is not a timeline record; a record that cannot be read counts as unknown.
inline bool ParseLine(Model& m, std::string_view line) {
    std::string_view rest;
    const LineType type = TypeOf(line, rest);
    if (type == LineType::None) return true;
    const std::size_t space = rest.find(' ');
    std::uint64_t id = 0;
    if (rest.size() < 2 || rest[0] != 'S' || !Number(rest.substr(1, space == std::string_view::npos ? rest.size() - 1 : space - 1), id) ||
        id == 0)
        return false;
    rest = space == std::string_view::npos ? std::string_view() : rest.substr(space + 1);
    switch (type) {
    case LineType::Checkpoint: {
        Checkpoint c;
        if (!ParseCheckpoint(rest, c)) return false;
        m.Session(id).checkpoints.push_back(c);
        break;
    }
    case LineType::Anomaly: {
        Anomaly a;
        if (!ParseAnomaly(rest, a)) return false;
        Fold(m.Session(id), std::move(a));
        break;
    }
    case LineType::Begin: {
        SessionModel& s = m.Session(id);
        s.start = std::string(rest);
        s.has_start = true;
        break;
    }
    case LineType::End: m.Session(id).end = std::string(rest); break;
    case LineType::Compacted: {
        SessionModel& s = m.Session(id);
        Tokens(rest, [&](std::string_view k, std::string_view v) {
            std::uint64_t n = 0;
            if (!Number(v, n)) return;
            if (k == "cp") s.compacted_checkpoints = std::max(s.compacted_checkpoints, n);
            else if (k == "an") s.omitted_anomalies = std::max(s.omitted_anomalies, n);
            else if (k == "anev") s.omitted_anomaly_events = std::max(s.omitted_anomaly_events, n);
        });
        break;
    }
    case LineType::Note: m.Session(id).notes.push_back(std::string(rest)); break;
    case LineType::None: break;
    }
    return true;
}

// A record without its line break is one the game was still writing when it stopped: left out and counted.
inline Model Parse(std::string_view text) {
    Model m;
    while (!text.empty()) {
        const std::size_t nl = text.find('\n');
        if (nl == std::string_view::npos) {
            std::string_view rest;
            if (TypeOf(text, rest) != LineType::None) ++m.partial_lines;
            break;
        }
        const std::string_view line = text.substr(0, nl);
        if (!line.empty() && !ParseLine(m, line)) ++m.unknown_lines;
        text.remove_prefix(nl + 1);
    }
    return m;
}

// --- Compaction --------------------------------------------------------------------------------------------------

// One pass: pairs of neighbouring checkpoints at the finest resolution left are merged, oldest first; the newest
// `recent` of the last session stay. False when nothing could be merged.
inline bool MergePass(Model& m, std::size_t recent) {
    std::uint64_t finest = ~0ull;
    for (std::size_t si = 0; si < m.sessions.size(); ++si) {
        const auto& cps = m.sessions[si].checkpoints;
        const std::size_t limit = si + 1 == m.sessions.size() ? (cps.size() > recent ? cps.size() - recent : 0) : cps.size();
        for (std::size_t i = 0; i + 1 < limit; ++i) finest = std::min(finest, cps[i][Merged] + cps[i + 1][Merged]);
    }
    if (finest == ~0ull) return false;
    bool merged = false;
    for (std::size_t si = 0; si < m.sessions.size(); ++si) {
        SessionModel& s = m.sessions[si];
        auto& cps = s.checkpoints;
        const std::size_t limit = si + 1 == m.sessions.size() ? (cps.size() > recent ? cps.size() - recent : 0) : cps.size();
        std::vector<Checkpoint> out;
        std::size_t i = 0;
        for (; i < limit; ++i) {
            if (i + 1 < limit && cps[i][Merged] + cps[i + 1][Merged] == finest) {
                if (cps[i][Merged] == 1) ++s.compacted_checkpoints;
                if (cps[i + 1][Merged] == 1) ++s.compacted_checkpoints;
                out.push_back(Merge(cps[i], cps[i + 1]));
                ++i;
                merged = true;
            } else {
                out.push_back(cps[i]);
            }
        }
        for (; i < cps.size(); ++i) out.push_back(cps[i]);
        cps = std::move(out);
    }
    return merged;
}

// Drops the least important anomaly of the oldest session that has one beyond its first; false when none is left.
inline bool DropAnomaly(Model& m) {
    SessionModel* best_session = nullptr;
    std::size_t best = 0;
    for (SessionModel& s : m.sessions) {
        for (std::size_t i = 0; i < s.anomalies.size(); ++i) {
            const Anomaly& a = s.anomalies[i];
            if (!best_session) {
                best_session = &s;
                best = i;
                continue;
            }
            const Anomaly& b = best_session->anomalies[best];
            const int pa = Priority(a.confidence), pb = Priority(b.confidence);
            if (pa > pb || (pa == pb && a.count < b.count)) {
                best_session = &s;
                best = i;
            }
        }
    }
    if (!best_session) return false;
    ++best_session->omitted_anomalies;
    best_session->omitted_anomaly_events += best_session->anomalies[best].count;
    best_session->anomalies.erase(best_session->anomalies.begin() + std::ptrdiff_t(best));
    return true;
}

// Fits the rendered model into `budget` bytes: older checkpoints merge into longer intervals first, the newest keep
// their resolution as long as possible, anomalies go last and least important first. Every change is counted in the
// session's "compacted" line.
inline void Compact(Model& m, std::size_t budget, std::size_t recent = RecentCheckpoints) {
    while (Render(m).size() > budget) {
        if (MergePass(m, recent)) continue;
        if (recent > 2) {
            recent /= 2;
            continue;
        }
        if (MergePass(m, 0)) continue;
        for (SessionModel& s : m.sessions) {
            for (Anomaly& a : s.anomalies)
                if (a.detail.size() > 80) a.detail.resize(a.detail.rfind(' ', 80) == std::string::npos ? 80 : a.detail.rfind(' ', 80));
        }
        if (Render(m).size() <= budget) break;
        if (!DropAnomaly(m)) break;
    }
}

// How a session ended, as far as the file shows.
inline std::string Status(const SessionModel& s, bool last) {
    if (s.end.find("reason=off") != std::string::npos) return "completed (turned off)";
    if (s.end.find("reason=closed") != std::string::npos) return "the game closed while diagnostics were on";
    if (!s.end.empty()) return "ended";
    return last ? "interrupted: no end record (the game stopped unexpectedly or is still running)"
                : "interrupted: no end record";
}

// The timeline as it goes in a Bug Report: a status line per session, then the compacted records.
inline std::string ReportBlock(Model m, std::size_t budget = ReportBudgetBytes) {
    if (m.sessions.empty()) return {};
    std::string head = std::string(ReportBegin) + "\n";
    if (m.partial_lines) head += "timeline: the last record was cut off when the game stopped and is left out\n";
    if (m.unknown_lines) head += "timeline: " + std::to_string(m.unknown_lines) + " unreadable lines left out\n";
    for (std::size_t i = 0; i < m.sessions.size(); ++i) {
        head += "timeline: session " + std::to_string(m.sessions[i].id) + " " + Status(m.sessions[i], i + 1 == m.sessions.size()) + "\n";
    }
    const std::string tail = std::string(ReportEnd) + "\n";
    const std::size_t reserve = head.size() + tail.size();
    if (budget <= reserve + 256) return {};
    Compact(m, budget - reserve, RecentCheckpoints / 3);
    std::string body = Render(m);
    // Compaction cannot go below its starts, ends and a checkpoint per session; whole lines are dropped from the
    // middle then, and said so.
    if (body.size() > budget - reserve) {
        const std::string cut = "timeline: older records left out to fit the report\n";
        std::string kept;
        std::vector<std::string_view> lines;
        for (std::string_view rest = body; !rest.empty();) {
            const std::size_t nl = rest.find('\n');
            lines.push_back(rest.substr(0, nl + 1));
            rest.remove_prefix(nl + 1);
        }
        std::size_t room = budget - reserve - cut.size();
        std::vector<std::string_view> newest;
        for (auto it = lines.rbegin(); it != lines.rend() && it->size() <= room; ++it) {
            newest.push_back(*it);
            room -= it->size();
        }
        kept = cut;
        for (auto it = newest.rbegin(); it != newest.rend(); ++it) kept += *it;
        body = std::move(kept);
    }
    return head + body + tail;
}

inline std::string ReportBlock(std::string_view log_text, std::size_t budget = ReportBudgetBytes) {
    return ReportBlock(Parse(log_text), budget);
}

}  // namespace AlnVisualTimeline
