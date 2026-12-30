// The one recovery of characters version 0.3.0 marked, on the player's computer: the old mark goes only when the Worker says
// so, a cheat's mark never does, and neither an old copy of the record nor another run of 0.3.0 changes that. The Worker's
// answers are made up here; integrity_amnesty_worker_tests.cpp asks a real one. With counter-proofs.

#include <set>
#include <thread>

#include "integrity_computer.h"
#include "net/online_version.h"
#include "unx/cheat_listener.h"
#include "unx/mission_runs.h"
#include "unx/whole_file.h"

namespace {

using Text = std::string;
constexpr const char* kBuilds[] = {"CUSA00062-1.06", "CUSA00062-1.00", "CUSA04430-1.00"};
const std::string kNoDecision = "{\"status\":\"ok\",\"result\":{\"id\":1}}";

std::string Decided(const std::string& state, bool verified = true) {
  return "{\"status\":\"ok\",\"result\":{\"id\":1},\"recovery\":{\"state\":\"" + state + "\",\"verified\":" + (verified ? "true" : "false") + "}}";
}

// A computer updated from version 0.3.0, whose characters have marks of it.
struct Updated : Computer {
  explicit Updated(const std::string& record = kReleasedMark) : Computer("updated") {
    Get(kHero), Get(kOther);
    WriteSave();
    Put(RecordOf(*this), record);
    Start();
  }
  // A login that the Worker answers with `text`.
  void Login(const std::string& text, const std::string& id = kHero) {
    answer = text;
    LoginSays(id);
    answer = kNoDecision;
  }
};

// Another squad each time: one that was joined or refused keeps its answer.
bool MayInvade() {
  static uint64_t room = 100;
  const std::string squad = "squad-" + std::to_string(++room);
  runtime_invasion_set_available(1);
  runtime_invasion_set_intent(squad.c_str());
  runtime_invasion_session_room(squad.c_str(), room);
  const bool joins = runtime_invasion_session_join(squad.c_str()) != 0;
  const bool invader = runtime_invasion_take_role(room) == INVASION_ROLE_INVADER;
  if (invader) runtime_invasion_room_result(room, 1, "ok");
  runtime_invasion_cancel("test");
  return joins && invader;
}

// "flags, mark" of the next login, with an answer that decides nothing.
std::string Says(Computer& pc, const std::string& id = kHero) {
  const int flags = pc.LoginSays(id);
  const net::Json& client = pc.sent["client"];
  if (client["integrity_rule"].as_int() != aln::unx::kMarkRevision) return "no rule is sent: " + client.dump();
  return std::to_string(flags) + ", " + (client.has("mark") ? client["mark"].as_string() : "no mark");
}
std::string Expect(Computer& pc, const std::string& wanted, const std::string& id = kHero) {
  const std::string seen = Says(pc, id);
  return seen == wanted ? std::string{} : "the login says \"" + seen + "\", not \"" + wanted + "\"";
}
#define MUST(when, check)                                                         \
  if (const std::string seen_ = (check); !seen_.empty()) return std::string(when) + ": " + seen_

void CheatIn(Computer& pc, const Used& used, const std::string& id = kHero) {
  if (!UseOnce(used)) throw std::runtime_error(std::string(used.name) + " did not change the game");
  ++pc.Get(id).level;
  pc.Commit();
}
const Used kHealthCheat{"Infinite Health", Cheat::InfiniteHealth, {}};

std::string CauseName(const Used& used) {
  for (const auto& info : aln::cheats::kCheats)
    if (used.cheat == info.cheat) return info.key;
  return "menu_action";
}
std::string CauseIn(const fs::path& file, const std::string& id = kHero) {
  const auto json = net::Json::parse(Contents(file));
  return json ? (*json)["marks"][id]["cause"].as_string() : "no file";
}

// ---- the recovery ----
std::string RecoveredWhenTold() {
  Updated pc;
  const std::string save = Contents(pc.dir / "save" / "savedata.dat");
  MUST("before", Expect(pc, "1, legacy"));
  if (pc.LeagueAndInvasion(kHero)) return "before: the character may compete";
  pc.Login(Decided("recovered"));
  if (pc.sent["client"]["mark"].as_string() != "legacy") return "the login that is answered says no mark";
  if (!MayInvade()) return "an invasion right after the answer is refused";
  for (int start = 0; start < 3; ++start) {
    MUST("after " + std::to_string(start) + " restarts", Expect(pc, "0, no mark"));
    if (!pc.LeagueAndInvasion(kHero)) return "after the recovery the character may not compete";
    if (Contents(pc.dir / "save" / "savedata.dat") != save) return "the save changed";
    pc.Start(start == 1);
  }
  const auto record = net::Json::parse(Contents(RecordOf(pc)));
  if (!record || (*record)["version"].as_int() != 1 || Contents(RecordOf(pc)).find(kHero + "\":0,\"") == Text::npos || (*record)["characters"]["recovered " + kHero].as_int(-1) != 0)
    return "the record is " + Contents(RecordOf(pc));
  pc.Play(kHero);
  return Expect(pc, "0, no mark");
}

std::string UnknownStaysUnknown() {
  Updated pc;
  pc.Login(Decided("recovered", false));
  MUST("after the recovery", Expect(pc, "4, no mark"));
  pc.Start();
  pc.Play(kHero);
  MUST("played again", Expect(pc, "4, no mark"));
  if (MayInvade()) return "an unknown character may invade";
  CheatIn(pc, kHealthCheat);
  return Expect(pc, "5, cheat");
}

std::string OnlyTheMarkGoes() {
  const struct { int marked; const char *verified, *unknown; } kFlags[] = {
      {1, "0, no mark", "4, no mark"}, {3, "2, no mark", "2, no mark"}, {5, "0, no mark", "4, no mark"}, {7, "6, no mark", "6, no mark"}};
  for (const auto& flags : kFlags)
    for (const bool verified : {true, false}) {
      Updated pc(MarksOf({{kHero, flags.marked}}));
      pc.Login(Decided("recovered", verified));
      const std::string after = verified ? flags.verified : flags.unknown, when = "flags " + std::to_string(flags.marked) + (verified ? ", verified" : ", not verified");
      MUST(when, Expect(pc, after));
      if (MayInvade() != (after[0] == '0')) return when + ": the invasion does not follow the flags";
      pc.Start();
      MUST(when + ", restarted", Expect(pc, after));
    }
  for (const int flags : {0, 2, 4, 6}) {
    Updated pc(MarksOf({{kHero, flags}}));
    pc.Login(Decided("recovered"));
    MUST("without the mark, flags " + std::to_string(flags), Expect(pc, std::to_string(flags) + ", no mark"));
  }
  return {};
}

std::string OnlyTheAnswerDecides() {
  const std::string answers[] = {kNoDecision, "", "{\"status\":\"bad_req\"}", "{\"status\":\"bad_req\",\"recovery\":{\"state\":\"recovered\",\"verified\":true}}",
                                 Decided("marked"), Decided("refused"), Decided("unsettled"), Decided(""), Decided("Recovered"),
                                 "{\"status\":\"ok\",\"recovery\":\"recovered\"}", "{\"status\":\"ok\",\"recovery\":[\"recovered\"]}", "{\"status\":\"ok\",\"recovery\":{\"state\":1}}"};
  for (const std::string& text : answers) {
    Updated pc;
    pc.Login(text);
    MUST("the answer " + text, Expect(pc, "1, legacy"));
    pc.Start();
    MUST("the answer " + text + ", restarted", Expect(pc, "1, legacy"));
    if (Contents(RecordOf(pc)) != kReleasedMark || fs::exists(HistoryOf(pc))) return "the answer " + text + " changed the record";
  }
  return {};
}

std::string OnlyItsCharacter() {
  Updated pc(MarksOf({{kHero, 1}, {kOther, 1}, {kOld, 1}}));
  pc.Login(Decided("recovered"));
  MUST("the character", Expect(pc, "0, no mark"));
  MUST("another one", Expect(pc, "1, legacy", kOther));
  pc.Start();
  MUST("another one, restarted", Expect(pc, "1, legacy", kOther));
  pc.Login(Decided("recovered", false), kOther);
  MUST("the second recovery", Expect(pc, "4, no mark", kOther));
  MUST("the first after it", Expect(pc, "0, no mark"));
  return Expect(pc, "1, legacy", kOld);
}

// ---- cheats ----
std::string CheatsStayMarked(const Used& used) {
  Computer pc("cheater");
  pc.Start();
  pc.Create(kHero);
  CheatIn(pc, used);
  MUST("a cheat", Expect(pc, "1, cheat"));
  const std::string record = Contents(RecordOf(pc));
  for (int start = 0; start < 2; ++start) {
    pc.answer = Decided("recovered");
    pc.LoginSays(kHero);
    pc.answer = kNoDecision;
    MUST("told that it is recovered", Expect(pc, "1, cheat"));
    if (Contents(RecordOf(pc)) != record) return "the record changed";
    pc.Start();
  }
  return CauseIn(RecordOf(pc)) == CauseName(used) && CauseIn(HistoryOf(pc)) == CauseName(used) ? "" : "the cause is lost";
}
std::string EveryCheatStays() {
  for (const Used& used : EveryCheat()) MUST(used.name, CheatsStayMarked(used));
  return {};
}

std::string CheatsAfterTheRecovery(const Used& used) {
  Updated pc;
  pc.Login(Decided("recovered"));
  pc.Play(kHero);
  if (used.cheat) {  // on, never in effect, off
    runtime_cheat_change(int(*used.cheat), 1);
    while (runtime_cheat_value(int(*used.cheat)) != aln::cheats::OffValue(*used.cheat)) runtime_cheat_change(int(*used.cheat), 0);
  }
  pc.Play(kHero);
  MUST("on without an effect", Expect(pc, "0, no mark"));
  CheatIn(pc, used);
  MUST("used once and switched off before the save", Expect(pc, "1, cheat"));
  if (CauseIn(RecordOf(pc)) != CauseName(used)) return "its cause is \"" + CauseIn(RecordOf(pc)) + "\"";
  MUST("another character", Expect(pc, "-1, no mark", kOther));
  for (const bool online : {false, true, true}) {
    pc.Start(online);
    pc.Play(kHero);
    pc.Login(Decided("recovered"));
    MUST("a second recovery", Expect(pc, "1, cheat"));
    if (pc.LeagueAndInvasion(kHero)) return "the character may compete";
  }
  return {};
}
std::string EveryCheatMarksAgain() {
  for (const Used& used : EveryCheat()) MUST(used.name, CheatsAfterTheRecovery(used));
  return {};
}

std::string LocalPlayers() {
  for (int seat = 0; seat < 4; ++seat) {
    Updated pc;
    pc.Login(Decided("recovered"));
    pc.Play(kHero, 1, LocalSeat(seat));
    MUST("player " + std::to_string(seat + 1) + ", no cheat", Expect(pc, "0, no mark"));
    runtime_cheat_change(int(Cheat::InfiniteHealth), 1);
    pc.Play(kHero, 1, NonLocalSeat(seat));
    MUST("a player of another computer", Expect(pc, "0, no mark"));
    if (!HealthChanged(LocalSeat(seat))) return "the cheat of player " + std::to_string(seat + 1) + " did not work";
    ++pc.Get(kHero).level;
    pc.Commit();
    runtime_cheat_change(int(Cheat::InfiniteHealth), 0);
    MUST("player " + std::to_string(seat + 1) + ", a cheat", Expect(pc, "1, cheat"));
  }
  return {};
}

std::string NothingElseMarks() {
  for (const bool online : {false, true}) {
    Updated pc;
    pc.Start(online);
    aln::aim::SetObserved(true);
    g_mouse = true;
    pc.Play(kHero);
    g_mouse = false;
    aln::aim::SetObserved(false);
    MUST("mouse aiming before the recovery", Expect(pc, "1, legacy"));
    pc.Login(Decided("recovered"));
    aln::aim::SetObserved(true);
    g_mouse = true;
    pc.Play(kHero, 20);
    g_mounted((pc.dir / "save").string().c_str());  // back at the menu
    g_mouse = false;
    aln::aim::SetObserved(false);
    pc.Play(kHero);
    pc.Create(kOld);
    MUST("mouse aiming, menus and missions", Expect(pc, "0, no mark"));
    MUST("a new character", Expect(pc, "0, no mark", kOld));
  }
  return {};
}

// Every hook of the game's own scripts in each build, passed with every cheat off after a recovery.
std::string EveryBuild() {
  for (const char* key : kBuilds) {
    std::vector<uint8_t> data;
    if (!LoadRealBlock(key, data)) return std::string(key) + " is not prepared";
    const ScriptBuild* build = script_hook_build(key);
    Updated pc;
    pc.Login(Decided("recovered"));
    Vm player;
    const unsigned bits = kEveryCheat | SCRIPT_AIM_BIT | SCRIPT_MISSION_BIT;
    if (script_sites_apply(data.data(), data.size(), build, bits) != bits) return std::string(key) + ": hooks were refused";
    std::vector<uint64_t> constants(600, 0);
    constants[build->player_const] = S(kPlayerHash);
    const uint64_t table = reinterpret_cast<uint64_t>(constants.data()), block = reinterpret_cast<uint64_t>(data.data());
    std::memcpy(player.frame.data() + player.frame.size() - 0x3d0, &table, 8);
    std::memcpy(player.frame.data() + player.frame.size() - 0x3c8, &block, 8);
    size_t passed = 0;
    for (size_t i = 0; i < build->site_count; ++i) {
      const ScriptSite& site = build->sites[i];
      if (!(script_site_cheat_bit(site.action) & kEveryCheat) && site.action != SCRIPT_ACTION_AIM_PLAYER) continue;
      player.Push({I(0), I(1), I(2), I(3), I(4), I(5), I(6), kFalse, I(0)});
      player.regs.r11 = block + build->code_base + site.offset;
      player.regs.rbx = SCRIPT_TRAP_OPCODE;
      script_trap_handler(&player.regs);
      ++passed;
    }
    if (passed < aln::cheats::kCheatCount) return std::string(key) + ": only " + std::to_string(passed) + " hooks";
    ++pc.Get(kHero).level;
    pc.Commit();
    MUST(std::string(key) + ", every hook", Expect(pc, "0, no mark"));
  }
  return {};
}

// ---- old copies, other computers, version 0.3.0 again ----
std::string OldCopies() {
  Updated pc;
  pc.Login(Decided("recovered"));
  const std::string clean = Contents(RecordOf(pc));
  if (clean.find("recovered " + kHero) == Text::npos) return "the record does not keep the recovery: " + clean;
  for (int copy = 0; copy < 3; ++copy) {
    Put(RecordOf(pc), kReleasedMark);  // the record from before the recovery, put back again and again
    pc.Start();
    MUST("the old record after the recovery", Expect(pc, "1, legacy"));
    pc.Login(copy ? kNoDecision : "");
    MUST("the old record, the Worker silent", Expect(pc, "1, legacy"));
    pc.Login(Decided("recovered"));
    MUST("the old record, told of the recovery it had", Expect(pc, "0, no mark"));
    if (Contents(RecordOf(pc)) != clean) return "the record after it is " + Contents(RecordOf(pc));
    if (!MayInvade()) return "an invasion after the old record was settled is refused";
  }
  CheatIn(pc, kHealthCheat);
  for (const std::string& copy : {clean, kReleasedMark, MarksOf({{kHero, 0}}), MarksOf({{kHero, 4}})}) {
    Put(RecordOf(pc), copy);
    pc.Start();
    const std::string seen = Says(pc);
    if (seen != "1, cheat" && seen != "5, cheat") return "an old copy of the record after a cheat: \"" + seen + "\"";
    pc.Play(kHero);
    if (CauseIn(RecordOf(pc)) != "cheat_infinite_health") return "after an old copy of the record its cause is \"" + CauseIn(RecordOf(pc)) + "\"";
  }
  // The whole folder from before the update: only the Worker still knows.
  fs::remove(HistoryOf(pc));
  Put(RecordOf(pc), kReleasedMark);
  pc.Start();
  MUST("the old folder", Expect(pc, "1, legacy"));
  pc.Login(Decided("marked", false));
  MUST("the old folder, told that it is marked", Expect(pc, "1, legacy"));
  fs::remove(RecordOf(pc));  // a new installation
  pc.Start();
  pc.Play(kHero);
  return Expect(pc, "-1, no mark");
}

// Every state the two files of a recovered character can come back in: what the next login says, and says once the Worker
// answered that the character was recovered.
std::string EveryStateOfTheFiles() {
  const std::string recovered = RecoveredRecord(0), marked = RecoveredRecord(1), broken = "{ not json", none = "";
  const std::string cheat = MarkWithCause("cheat_infinite_health", "verified", "0.3.1");
  const std::string history = "{\"version\":1,\"marks\":{\"" + kHero + "\":{\"by\":2,\"version\":\"0.3.1\",\"cause\":\"cheat_infinite_health\",\"was\":\"verified\"}}}";
  const struct { const char* what; const std::string &record, &history; const char *before, *after; } kStates[] = {
      {"as it was left", recovered, none, "0, no mark", "0, no mark"},
      {"the old record", kReleasedMark, none, "1, legacy", "0, no mark"},
      {"the old record with a damaged history", kReleasedMark, broken, "1, legacy", "0, no mark"},
      {"the record as it was, with a damaged history", recovered, broken, "0, no mark", "0, no mark"},
      {"version 0.3.0 marked it again", marked, none, "1, late", "1, late"},
      {"version 0.3.0 marked it again, a damaged history", marked, broken, "1, late", "1, late"},
      {"a cheat since", cheat, history, "1, cheat", "1, cheat"},
      {"a cheat since, the old record", kReleasedMark, history, "1, cheat", "1, cheat"},
      {"a cheat since, the record from right after the recovery", recovered, history, "1, cheat", "1, cheat"},
      {"a cheat since, then version 0.3.0", marked, history, "1, cheat", "1, cheat"},
      {"a cheat since, only the record left", cheat, none, "1, cheat", "1, cheat"},
      {"a cheat since, only the history left", none, history, "1, cheat", "1, cheat"},
      {"a cheat since, a damaged record", broken, history, "1, cheat", "1, cheat"},
      {"no files: a new installation", none, none, "-1, no mark", "-1, no mark"},
      {"a damaged record", broken, none, "-1, no mark", "-1, no mark"},
  };
  for (const auto& state : kStates) {
    Updated pc(recovered);
    fs::remove(RecordOf(pc));
    if (!state.record.empty()) Put(RecordOf(pc), state.record);
    if (!state.history.empty()) Put(HistoryOf(pc), state.history);
    pc.Start();
    MUST(state.what, Expect(pc, state.before));
    for (int start = 0; start < 2; ++start) {
      pc.Login(Decided("recovered"));
      MUST(std::string(state.what) + ", told that it was recovered", Expect(pc, state.after));
      pc.Start();
      MUST(std::string(state.what) + ", restarted", Expect(pc, state.after));
    }
  }
  return {};
}

std::string ReleasedVersionAgain() {
  Updated pc;
  pc.Login(Decided("recovered"));
  if (Contents(RecordOf(pc)) != RecoveredRecord(0)) return "the record is " + Contents(RecordOf(pc));
  pc.Start();  // version 0.3.0 without a mission leaves it like this (integrity_released_tests.cpp)
  MUST("version 0.3.0 without a mission", Expect(pc, "0, no mark"));
  Put(RecordOf(pc), RecoveredRecord(1));  // and after a mission like this, with a cheat and without
  pc.Start();
  MUST("marked by version 0.3.0 again", Expect(pc, "1, late"));
  for (const char* state : {"recovered", "unsettled", "marked"}) {
    pc.Login(Decided(state));
    MUST(Text("marked by version 0.3.0 again, told \"") + state + "\"", Expect(pc, "1, late"));
  }
  if (MayInvade()) return "marked by version 0.3.0 again it may invade";

  // A computer without a mark learns of the recovery too, before version 0.3.0 marks the character there.
  Computer second("second");
  Put(RecordOf(second), MarksOf({{kHero, 0}}));
  second.Get(kHero);
  second.WriteSave();
  second.Start();
  second.answer = Decided("recovered");
  second.LoginSays(kHero);
  if (Contents(RecordOf(second)) != RecoveredRecord(0)) return "a computer without a mark does not keep the recovery: " + Contents(RecordOf(second));

  Computer cheater("cheater");
  cheater.Start();
  cheater.Create(kHero);
  CheatIn(cheater, kHealthCheat);
  Put(RecordOf(cheater), kReleasedMark);  // 0.3.0 drops the cause
  cheater.Start();
  MUST("a cheat, then version 0.3.0", Expect(cheater, "1, cheat"));
  return CauseIn(HistoryOf(cheater)) == "cheat_infinite_health" ? "" : "its cause is lost";
}

// Whatever becomes of the record, a cause in the history counts, and one more is kept there.
std::string RecordsThatGoMissing(const Used& used) {
  const std::string later = "{\"version\":2,\"characters\":{}}";
  const std::pair<const char*, std::string> records[] = {{"no record", ""}, {"a damaged record", "{ not json"}, {"flags out of range", "{\"version\":1,\"characters\":{\"x\":99}}"},
                                                         {"a record of a later version", later}, {"a record without the character", MarksOf({{kOther, 0}})},
                                                         {"the record of 0.3.0", kReleasedMark}, {"a record that vouches", MarksOf({{kHero, 0}})}};
  for (const auto& [what, record] : records) {
    Computer pc("cheater");
    pc.Start();
    pc.Create(kHero);
    CheatIn(pc, used);
    if (record.empty()) fs::remove(RecordOf(pc));
    else Put(RecordOf(pc), record);
    for (int start = 0; start < 2; ++start) {
      pc.Start();
      MUST(what, Expect(pc, "1, cheat"));
      pc.answer = Decided("recovered");
      pc.LoginSays(kHero);
      pc.answer = kNoDecision;
      MUST(std::string(what) + ", told that it is recovered", Expect(pc, "1, cheat"));
      if (pc.LeagueAndInvasion(kHero)) return std::string(what) + ": the character may compete";
    }
    if (record == later && Contents(RecordOf(pc)) != later) return "a record of a later version was written over";
    if (CauseIn(HistoryOf(pc)) != CauseName(used)) return std::string(what) + ": its cause is lost";
  }
  // The cheat comes when the record cannot be read already.
  Computer pc("cheater");
  Put(RecordOf(pc), later);
  pc.Get(kHero);
  pc.WriteSave();
  pc.Start();
  CheatIn(pc, used);
  pc.Start();
  MUST("a cheat beside a record of a later version", Expect(pc, "1, cheat"));
  return Contents(RecordOf(pc)) == later ? "" : "a record of a later version was written over";
}
std::string EveryCheatOutlivesTheRecord() {
  for (const Used& used : EveryCheat()) MUST(used.name, RecordsThatGoMissing(used));
  return {};
}

// The process ends between the two files, and version 0.3.0 runs next.
std::string EndedBetweenTheFiles() {
  for (const bool history : {false, true}) {
    Updated pc;
    pc.Login(Decided("recovered"));
    const std::string clean = Contents(RecordOf(pc));
    const fs::path blocked = HistoryOf(pc).string() + ".tmp";
    if (history) {
      fs::create_directories(blocked / "in the way");
    } else {
      // Nothing is written from the record's turn on: a later write of the history would hide the order of the two.
      const fs::path record = RecordOf(pc).filename().string() + ".tmp";
      aln::unx::g_file_step = [record, ended = false](const char*, const fs::path& file) mutable {
        ended = ended || file.filename() == record;
        return !ended;
      };
    }
    CheatIn(pc, kHealthCheat);
    aln::unx::g_file_step = nullptr;
    if (!history && Contents(RecordOf(pc)) != clean) return "the record was written";
    fs::remove_all(blocked);
    if (!history) Put(RecordOf(pc), RecoveredRecord(1));
    pc.Start();
    MUST(history ? "only the record has the cheat" : "only the history has the cheat, then version 0.3.0", Expect(pc, "1, cheat"));
    if (CauseIn(HistoryOf(pc)) != "cheat_infinite_health") return "its cause is not in the history";
  }
  return {};
}

// ---- when a mission began ----

// The game's connection to the Worker, whose clock says kThen.
constexpr int64_t kThen = 1'798'632'000'000;
struct Line {
  net::Json sent;
  bool reachable = true;
  aln::unx::Router router{[this](const net::Json& request) {
    sent = request;
    aln::unx::BackendReply reply;
    reply.reachable = reachable;
    if (reachable) reply.body = *net::Json::parse("{\"status\":\"ok\",\"result\":{\"id\":1},\"time\":" + std::to_string(kThen) + "}");
    return reply;
  }};
  static uint32_t Name(const char* name) { return *aln::unx::name_hash(name); }
  void Ask(const char* what, aln::unx::Value data) {
    aln::unx::Value request = aln::unx::Value::Table();
    request.set(Name("req"), aln::unx::Value::String(what));
    request.set(Name("seq"), aln::unx::Value::Int(0));
    request.set(Name("data"), std::move(data));
    router.handle(request);
  }
  void SignIn() {
    aln::unx::Value character = aln::unx::Value::Table(), data = aln::unx::Value::Table();
    character.set(Name("id"), aln::unx::Value::String(kHero));
    data.set(Name("character"), std::move(character));
    Ask("login", std::move(data));
  }
  // The end of a mission: when its request says that it began, or its age, in milliseconds.
  int64_t Finish(const char* said = "began", int xp = 100, int retry = 0) {
    aln::unx::Value data = aln::unx::Value::Table();
    data.set(Name("score"), aln::unx::Value::Int(xp));
    data.set(Name("aliens_killed"), aln::unx::Value::Int(1));
    data.set(Name("retry_count"), aln::unx::Value::Int(retry));
    Ask("submitMissionEndStats", std::move(data));
    return sent[said].as_int(-1);
  }
};

// A mission that goes on for so long before the login that recovers its character, and one begun after that login.
std::string PausesOfAMission() {
  constexpr int64_t kSecond = 1000, kHour = 3600 * kSecond;
  auto& mission = aln::unx::GameMission();
  int xp = 5000;
  for (const int64_t pause : {kSecond, 5 * kSecond, 6 * kSecond, 30 * kSecond, 300 * kSecond, kHour / 2, 2 * kHour, 12 * kHour, 240 * kHour}) {
    const std::string when = "a mission paused for " + std::to_string(pause / kSecond) + " s";
    RestartMissionClock();
    const int64_t before = aln::unx::elapsed_ms();
    mission.Began(before - pause);
    Line alone;
    const int64_t age = alone.Finish("age", ++xp);
    if (age < pause || age > pause + aln::unx::elapsed_ms() - before) return when + ", no login yet, has the age " + std::to_string(age);
    Line line;
    line.SignIn();
    for (const char* then : {"the login came in it", "a second login came in it"}) {
      const int64_t began = line.Finish("began", ++xp);
      if (began > kThen - pause || began < kThen - pause - (aln::unx::elapsed_ms() - before))
        return when + ", " + then + ", began " + std::to_string(began - kThen) + " ms from the login";
      line.SignIn();
    }
    mission.Ended();
    const int64_t shown = line.Finish("began", ++xp);
    if (shown > kThen - pause) return when + ", its result on the screen: began " + std::to_string(shown - kThen) + " ms from the login";
    mission.Began();
    if (const int64_t next = line.Finish("began", ++xp); next < kThen) return when + ", then the next one: began " + std::to_string(next - kThen) + " ms from the login";
    const int64_t resent = line.Finish("began", xp - 1, 1);
    if (resent != shown) return when + ", sent again after the next one began: began " + std::to_string(resent - kThen) + " ms from the login";
  }
  RestartMissionClock();
  Line none;
  none.SignIn();
  none.Finish();
  return none.sent.has("began") || none.sent.has("age") ? "a mission nobody saw begin: " + none.sent.dump() : "";
}

// The Worker's clock from answers that took long, in any order: a mission never looks younger than it is.
std::string ClockOfTheWorker() {
  for (const int64_t computer : {0ll, 900'000'000ll}) {
    aln::unx::MissionClock clock;
    clock.Began(computer + 10'000);
    int64_t slowest = 0;
    for (const int64_t took : {4000, 250, 9000, 30, 700}) {
      static int64_t at = 0;
      at += 20'000;
      clock.WorkerSaid(kThen + at, computer + at + took);
      slowest = slowest ? std::min(slowest, took) : took;
      net::Json body = net::Json::Object();
      clock.Tell(body, clock.began(), computer + at + took);
      if (const int64_t early = kThen + 10'000 - body["began"].as_int(); early != slowest) return "after an answer of " + std::to_string(took) + " ms the start is " + std::to_string(early) + " ms early";
    }
  }
  return {};
}

// The state machine that holds the game's mission in each build, read from its own scripts.
struct Machine {
  static constexpr uint32_t kStates = 26, kStay = 0xffff;
  enum : uint32_t { kMenu = 0, kResult = 9, kShutdown = 7, kInit = 13, kGame = 15, kPause = 3, kNextLevel = 2, kSync = 25 };
  std::vector<uint8_t> data, original;
  const ScriptBuild* build = nullptr;
  uint32_t table = 0;

  bool Load(const char* key) {
    constexpr std::pair<const char*, uint32_t> kTables[] = {{"CUSA00062-1.00", 0x83d550}, {"CUSA00062-1.06", 0x6ca064}, {"CUSA04430-1.00", 0x852390}};
    for (const auto& [name, at] : kTables)
      if (!std::strcmp(name, key)) table = at;
    build = script_hook_build(key);
    if (!build || !LoadRealBlock(key, data)) return false;
    original = data;
    return true;
  }
  uint32_t Word(size_t at) const {
    uint32_t value;
    std::memcpy(&value, data.data() + at, 4);
    return value;
  }
  std::string Name(uint32_t state) const {
    return reinterpret_cast<const char*>(data.data() + Word(Word(0x20) + 4 + 8 * Word(table + 0x3c * state)));
  }
  // What a state runs when it is entered (0) or may leave with (2): {the next state, code}.
  std::vector<std::pair<uint32_t, uint32_t>> Handlers(uint32_t state, int kind) const {
    std::vector<std::pair<uint32_t, uint32_t>> all;
    const uint32_t row = table + 0x3c * state + 4 + 8 * kind;
    for (uint32_t i = 0; i < Word(row + 4); ++i) all.emplace_back(Word(Word(row) + 24 * i), Word(Word(row) + 24 * i + 4));
    return all;
  }
  std::set<uint32_t> From(uint32_t start, uint32_t closed) const {
    std::set<uint32_t> seen{start};
    std::vector<uint32_t> open{start};
    while (!open.empty()) {
      const uint32_t state = open.back();
      open.pop_back();
      if (state == closed) continue;
      for (const auto& [next, code] : Handlers(state, 2))
        if (next != kStay && seen.insert(next).second) open.push_back(next);
    }
    return seen;
  }
  bool Enters(uint32_t state, uint32_t code) const {
    for (const auto& [next, at] : Handlers(state, 0))
      if (at == code) return true;
    return false;
  }
  // The code offsets of the two traps, that of the start first.
  std::vector<uint32_t> Trap() {
    data = original;
    const char* why = "";
    std::vector<uint32_t> at;
    if (script_sites_verify(data.data(), data.size(), build, SCRIPT_MISSION_BIT, &why) != SCRIPT_MISSION_BIT) return at;
    if (script_sites_apply(data.data(), data.size(), build, SCRIPT_MISSION_BIT) != SCRIPT_MISSION_BIT || script_traps_deferred()) return at;
    for (size_t i = 0; i < data.size(); ++i)
      if (data[i] != original[i]) at.push_back(uint32_t(i - build->code_base));
    if (at.size() == 2 && !Enters(kInit, at[0])) std::swap(at[0], at[1]);
    return at;
  }
  void Pass(Vm& vm, uint32_t code) const {
    const uint64_t block = reinterpret_cast<uint64_t>(data.data());
    std::memcpy(vm.frame.data() + vm.frame.size() - 0x3c8, &block, 8);
    vm.regs.r11 = reinterpret_cast<uint64_t>(data.data()) + build->code_base + code;
    vm.regs.rbx = SCRIPT_TRAP_OPCODE;
    script_trap_handler(&vm.regs);
    if (vm.regs.rbx != 0) throw std::runtime_error("the game's own instruction does not follow the trap");
  }
};

// Whatever happens in a mission, the game leaves it through Shutdown_Game and begins one through Game_Init only.
std::string TheGamesMachine() {
  for (const char* key : kBuilds) {
    Machine game;
    if (!game.Load(key)) return std::string(key) + " is not prepared";
    const std::string names = game.Name(Machine::kMenu) + " " + game.Name(Machine::kInit) + " " + game.Name(Machine::kGame) + " " + game.Name(Machine::kPause) + " " + game.Name(Machine::kResult) + " " +
                              game.Name(Machine::kShutdown) + " " + game.Name(Machine::kNextLevel) + " " + game.Name(Machine::kSync);
    if (names != "Menu Game_Init Game Pause Result Shutdown_Game Checkpoint Wait_Network_Sync") return std::string(key) + ": the states are " + names;
    const std::vector<uint32_t> at = game.Trap();
    if (at.size() != 2 || !game.Enters(Machine::kInit, at[0]) || !game.Enters(Machine::kShutdown, at[1])) return std::string(key) + ": the traps are not where those states are entered";
    const std::set<uint32_t> mission = game.From(Machine::kInit, Machine::kShutdown);
    if (mission != std::set<uint32_t>{1, 2, 3, 7, 9, 13, 15, 18}) return std::string(key) + ": a mission reaches " + std::to_string(mission.size()) + " states";
    if (game.From(Machine::kMenu, Machine::kInit).contains(Machine::kGame)) return std::string(key) + ": a mission begins without Game_Init";
    for (uint32_t state = 0; state < Machine::kStates; ++state)
      for (const auto& [next, code] : game.Handlers(state, 2))
        if (next == Machine::kInit && state != Machine::kNextLevel && state != Machine::kSync) return std::string(key) + ": " + game.Name(state) + " leads to Game_Init";
    script_traps_reset();
  }
  return {};
}

// The traps on the game's own code, with every other hook in between.
std::string LevelsOfAMission() {
  auto& mission = aln::unx::GameMission();
  int xp = 9000;
  for (const char* key : kBuilds) {
    Machine game;
    if (!game.Load(key)) return std::string(key) + " is not prepared";
    Vm vm;  // before the traps: it brings its own
    const std::vector<uint32_t> at = game.Trap();
    if (at.size() != 2) return std::string(key) + ": the traps were refused";
    RestartMissionClock();
    Line line;
    line.SignIn();
    if (mission.running()) return std::string(key) + ": a mission runs in the menu";
    game.Pass(vm, at[0]);
    if (!mission.running()) return std::string(key) + ": no mission runs after Game_Init";
    const int64_t began = line.Finish("began", ++xp);
    if (began < kThen) return std::string(key) + ": a mission after the login began " + std::to_string(began - kThen) + " ms from it";
    const auto wait = [] { for (const int64_t until = aln::unx::elapsed_ms() + 3; aln::unx::elapsed_ms() < until;) std::this_thread::yield(); };
    for (int level = 2; level <= 4; ++level) {
      wait();
      RunSites(LocalSeat(level - 1), true);  // the players live, die and respawn, here and on other computers
      RunSites(NonLocalSeat(level - 1), true);
      game.Trap();
      game.Pass(vm, at[0]);
      if (line.Finish("began", ++xp) != began || !mission.running()) return std::string(key) + ": level " + std::to_string(level) + " is another mission";
    }
    game.Pass(vm, at[1]);
    if (mission.running() || line.Finish("began", ++xp) != began) return std::string(key) + ": the mission that ended is another one";
    wait();
    game.Pass(vm, at[0]);
    if (line.Finish("began", ++xp) <= began) return std::string(key) + ": the next mission began with the last one";
    script_traps_reset();
  }
  return {};
}

// ---- failures, races ----
std::string CheatWhileAnswering() {
  Updated pc;
  pc.while_answering = [&] { CheatIn(pc, kHealthCheat); };
  pc.Login(Decided("recovered"));
  pc.while_answering = nullptr;
  MUST("a cheat before the answer", Expect(pc, "1, cheat"));
  pc.Start();
  MUST("restarted", Expect(pc, "1, cheat"));
  // A cheat that took effect but is not saved yet.
  Updated later;
  UseOnce(kHealthCheat);
  later.Login(Decided("recovered"));
  if (MayInvade()) return "an invasion after a cheat of this session";
  ++later.Get(kHero).level;
  later.Commit();
  return Expect(later, "1, cheat");
}

std::string WritesThatFail() {
  for (const bool history : {false, true}) {
    Updated pc;
    const fs::path blocked = (history ? HistoryOf(pc) : RecordOf(pc)).string() + ".tmp";
    fs::create_directories(blocked / "in the way");
    pc.Login(Decided("recovered"));
    MUST("in the same session", Expect(pc, "0, no mark"));
    const std::string before = Contents(RecordOf(pc));
    if (!history && before != kReleasedMark) return "a write that failed changed the record";
    {  // the process ends here
      Updated ended(before);
      MUST("the next start", Expect(ended, history ? "0, no mark" : "1, legacy"));
      ended.Login(Decided("recovered"));
      MUST("the next start, told again", Expect(ended, "0, no mark"));
    }
    pc.Start();  // of this computer
    if (history) continue;
    pc.Login(Decided("recovered"));
    fs::remove_all(blocked);
    pc.Play(kHero);  // the next save of the game writes it
    pc.Start();
    MUST("after the next save", Expect(pc, "0, no mark"));
    if (Contents(RecordOf(pc)) != RecoveredRecord(0)) return "after the next save the record is " + Contents(RecordOf(pc));
  }
  // Records and histories nobody can read decide nothing.
  for (const std::string& text : {std::string(), std::string("{ not json"), std::string("[]"), std::string("{\"marks\":7,\"recovered\":{}}"), std::string("{\"recovered\":[5,null]}")}) {
    Updated pc;
    Put(HistoryOf(pc), text);
    pc.Start();
    MUST("a damaged history \"" + text + "\"", Expect(pc, "1, legacy"));
    pc.Login(Decided("recovered"));
    pc.Start();
    MUST("a damaged history \"" + text + "\", recovered", Expect(pc, "0, no mark"));
  }
  Updated newer("{\"version\":2,\"characters\":{}}");
  newer.Login(Decided("recovered"));
  if (Contents(RecordOf(newer)) != "{\"version\":2,\"characters\":{}}") return "a record of a later version was written over";
  return Expect(newer, "-1, no mark");
}

std::string ManyThreads() {
  Computer pc("threads");
  pc.Start();
  const fs::path file = pc.dir / "threads" / "record.json";
  net::Json marks = net::Json::Object(), root = net::Json::Object();
  for (int i = 0; i < 24; ++i) marks.set(std::to_string(i), 1);
  root.set("version", 1);
  root.set("characters", std::move(marks));
  Put(file, root.dump());
  {
    aln::unx::IntegrityStore store(file);
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
      threads.emplace_back([&store, t] {
        for (int i = 0; i < 24; ++i) {
          const std::string id = std::to_string(i);
          if (t % 2) store.recover(id, true);
          else if (i % 2) store.mark_cheat(id, "cheat_" + std::to_string(t));
          (void)store.flags(id), (void)store.mark_kind(id);
        }
      });
    }
    for (std::thread& thread : threads) thread.join();
  }
  const aln::unx::IntegrityStore again(file);
  for (int i = 0; i < 24; ++i) {
    const std::string id = std::to_string(i);
    const std::string seen = std::to_string(again.flags(id)) + again.mark_kind(id);
    if (seen != (i % 2 ? "1cheat" : "0")) return "character " + id + " is " + seen;
  }
  return {};
}

struct Property {
  const char* name;
  std::string (*check)();
};
constexpr Property kProperties[] = {
    {"a character is recovered when the Worker says so, over restarts, and its save stays", RecoveredWhenTold},
    {"a recovery to unknown is not one to verified", UnknownStaysUnknown},
    {"only the mark goes: an editor's stays, with and without unknown", OnlyTheMarkGoes},
    {"nothing but that answer lifts the mark", OnlyTheAnswerDecides},
    {"a recovery is of one character", OnlyItsCharacter},
    {"a mark with a cause stays, whatever the answer, for each cheat", EveryCheatStays},
    {"each cheat marks a recovered character for good", EveryCheatMarksAgain},
    {"one to four players on one computer", LocalPlayers},
    {"mouse aiming, menus and missions leave the recovery alone", NothingElseMarks},
    {"every hook of the three builds leaves it alone", EveryBuild},
    {"old copies of the record", OldCopies},
    {"every state the two files can come back in", EveryStateOfTheFiles},
    {"version 0.3.0 used again", ReleasedVersionAgain},
    {"a cheat while the Worker answers", CheatWhileAnswering},
    {"writes that fail and files nobody can read", WritesThatFail},
    {"four threads", ManyThreads},
    {"each cheat outlives its record: lost, damaged, of a later version or written by 0.3.0", EveryCheatOutlivesTheRecord},
    {"the process ends between the two files", EndedBetweenTheFiles},
    {"a mission says when it began, however long it was paused, and its resends say the same", PausesOfAMission},
    {"slow answers never make a mission look younger", ClockOfTheWorker},
    {"in the scripts of each build every mission begins and ends at the two traps", TheGamesMachine},
    {"the levels of a mission are one mission, the next mission is another", LevelsOfAMission},
};

struct Proof {
  const char* mutant;
  std::string (*check)();
  const char* symptom;
};
constexpr Proof kProofs[] = {
    {"marks-as-version-030", NothingElseMarks, "mouse aiming before the recovery: the login says \"1, cheat\""},
    {"cheat-mark-recovered", EveryCheatStays, "Infinite Health: told that it is recovered: the login says \"0, no mark\""},
    {"unknown-becomes-verified", UnknownStaysUnknown, "after the recovery: the login says \"0, no mark\""},
    {"editor-mark-recovered", OnlyTheMarkGoes, "flags 3, verified: the login says \"0, no mark\""},
    {"every-character-recovered", OnlyItsCharacter, "another one: the login says \"0, no mark\""},
    {"recovery-not-written", RecoveredWhenTold, "after 1 restarts: the login says \"1, legacy\""},
    {"failed-write-forgotten", WritesThatFail, "after the next save: the login says \"1, legacy\""},
    {"late-mark-called-old", ReleasedVersionAgain, "marked by version 0.3.0 again: the login says \"1, legacy\""},
    {"cause-lost-with-the-record", ReleasedVersionAgain, "a cheat, then version 0.3.0: the login says \"1, legacy\""},
    {"old-record-lifts-a-cheat", OldCopies, "an old copy of the record after a cheat: \"0, no mark\""},
    {"history-not-written", OldCopies, "an old copy of the record after a cheat: \"0, no mark\""},
    {"old-copy-stays-marked", OldCopies, "the old record, told of the recovery it had: the login says \"1, late\""},
    {"recovery-forgotten-by-030", OldCopies, "the record does not keep the recovery"},
    {"late-mark-lifted", EveryStateOfTheFiles, "version 0.3.0 marked it again, told that it was recovered: the login says \"0, no mark\""},
    {"only-new-recoveries-are-kept", ReleasedVersionAgain, "a computer without a mark does not keep the recovery"},
    {"mark-lifted-without-an-answer", OnlyTheAnswerDecides, "the login says \"0, no mark\""},
    {"new-cheat-not-marked", EveryCheatMarksAgain, "used once and switched off before the save: the login says \"0, no mark\""},
    {"cause-not-kept", EveryCheatMarksAgain, "used once and switched off before the save: the login says \"1, late\""},
    {"cause-needs-the-record", EveryCheatOutlivesTheRecord, "Infinite Health: no record: the login says \"-1, no mark\""},
    {"record-before-its-history", EndedBetweenTheFiles, "only the history has the cheat, then version 0.3.0: the login says \"1, late\""},
    {"start-not-said", PausesOfAMission, "a mission paused for 1 s, no login yet, has the age -1"},
    {"pause-ends-a-mission", PausesOfAMission, "a mission paused for 6 s, no login yet, has the age 0"},
    {"worker-time-forgotten", PausesOfAMission, "a mission paused for 1 s, the login came in it, began -"},
    {"resend-begins-again", PausesOfAMission, "sent again after the next one began"},
    {"each-level-is-a-mission", LevelsOfAMission, "level 2 is another mission"},
    {"mission-never-ends", LevelsOfAMission, "the mission that ended is another one"},
    {"any-frame-ends-a-mission", LevelsOfAMission, "level 2 is another mission"},
    {"mark-not-sent", RecoveredWhenTold, "before: the login says \"1, no mark\""},
    {"refused-login-recovers", OnlyTheAnswerDecides, "\"bad_req\",\"recovery\":{\"state\":\"recovered\",\"verified\":true}}: the login says \"0, no mark\""},
    {"any-answer-recovers", OnlyTheAnswerDecides, "\"marked\",\"verified\":true}}: the login says \"0, no mark\""},
    {"invasion-keeps-the-old-flags", RecoveredWhenTold, "an invasion right after the answer is refused"},
};

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  CHECK(VerifyBody());
  std::map<std::string (*)(), std::string> baselines;
  std::map<std::string (*)(), const char*> names;
  for (const Property& p : kProperties) {
    baselines[p.check] = CheckProperty(p.name, p.check);
    names[p.check] = p.name;
  }
  for (const Proof& proof : kProofs) {
    CheckMutant({proof.mutant, names[proof.check], proof.symptom}, baselines[proof.check], [&] {
      ActiveMutant active(proof.mutant);
      return proof.check();
    });
  }
  CHECK_SEEN(vm_failures == 0, std::to_string(vm_failures) + " of " + std::to_string(vm_checks) + " checks of the script machines");
  std::printf("integrity amnesty: %d checks, %d failures\n", g_checks + vm_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
