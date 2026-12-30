// A game that ends itself through sceSystemServiceLoadExec while it saves, in a process of its own: the real call, the real
// end of the online layer, the real save library and integrity record, in a temporary folder. The lobby, the video core and
// the log are stand-ins. And the online protocol a game announces for the parts of its scripts it got. With counter-proofs.
//   aln-load-exec-tests
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "aln_cheats.h"
#include "alngpu.h"
#include "file_lock.h"
#include "helper_process.h"
#include "mutant_switch.h"
#include "online_settings.h"
#include "runtime_invasion.h"
#include "runtime_online.h"
#include "runtime_unx.h"
#include "save_builds_game.h"
#include "trophies/trophy_runtime.h"
#include "unx/cheat_listener.h"
#include "unx/unx_integrity.h"
#include "unx/whole_file.h"

namespace {

std::string g_events; // the file the ending game writes what it does to
std::mutex g_events_mutex;
bool g_online = false;
int g_presence = 0;

void Event(const char* what) {
  const std::lock_guard<std::mutex> lock(g_events_mutex);
  if (g_events.empty()) return;
  if (std::FILE* f = std::fopen(g_events.c_str(), "ab")) std::fputs(what, f), std::fputc('\n', f), std::fclose(f);
}
void TellTheChange() {
  static std::atomic<bool> told{false};
  if (g_mutation_reached && !told.exchange(true)) Event("changed");
}

} // namespace

// ---- stand-ins for the rest of the port ----
extern "C" {
int mutant_on(const char* id) {
  const int on = MutantOn(id);
  if (on) TellTheChange();
  return on;
}
void runtime_log_mark_clean_exit(void) { Event("clean"); }
void runtime_log_finalize(void) { TellTheChange(), Event("log closed"); }
void runtime_log_fatal(const char*, int status) { std::_Exit(status); }
void runtime_np_configure(int, uint64_t, const char*, uint32_t) {}
void runtime_np_set_pump(void (*)(void)) {}
void runtime_np_set_unx_ready(int (*)(void)) {}
void runtime_hosting_configure(const char*, const char*) {}
void runtime_invasion_set_blocker(const char* (*)(void)) {}
const char* runtime_symbol(const char*) { return nullptr; }
int runtime_user_player(int32_t) { return 0; }
int runtime_user_events_polled(void) { return 1; }
int alngpu_text_input_begin(const char*, const char*) { return 0; }
int alngpu_text_input_poll(char*, uint64_t) { return 0; }
int alngpu_choice_begin(const char*, const char* const*, const char* const*, int, int) { return 0; }
int alngpu_choice_poll(void) { return 0; }
int32_t trophy_runtime_create_context(int32_t*, int32_t, uint32_t, uint64_t) { return 0; }
int32_t trophy_runtime_create_handle(int32_t*) { return 0; }
int32_t trophy_runtime_register_context(int32_t, int32_t, uint64_t) { return 0; }
int32_t trophy_runtime_destroy_handle(int32_t) { return 0; }
int32_t trophy_runtime_destroy_context(int32_t) { return 0; }
int32_t trophy_runtime_unlock(int32_t, int32_t, int32_t, int32_t*) { return 0; }
int32_t trophy_runtime_game_info(int32_t, int32_t, void*, void*) { return 0; }
int32_t trophy_runtime_trophy_info(int32_t, int32_t, int32_t, void*, void*) { return 0; }
int32_t trophy_runtime_unlock_state(int32_t, int32_t, uint32_t*, uint32_t*) { return 0; }
}
namespace aln {
net::OnlineConfig ReadOnlineConfig(const std::filesystem::path&) {
  net::OnlineConfig config;
  config.enabled = g_online;
  return config;
}
namespace online {
void pump() {}
void matching2_configure() {}
void start_presence() { ++g_presence; }
void leave_for_exit() {
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  Event("left the lobby");
}
void load_pending_join(const std::string&) {}
uintptr_t matching2_export(const std::string&) { return 0; }
uintptr_t webapi_export(const std::string&) { return 0; }
uintptr_t p2p_export(const std::string&) { return 0; }
bool unx_service_ready() { return false; }
void score_install() {}
void unx_set_integrity_source(int (*)(const std::string&)) {}
void unx_set_integrity_recovery(std::string (*)(const std::string&), void (*)(const std::string&, const net::Json&)) {}
} // namespace online
} // namespace aln

namespace {

using namespace save_game;
using aln::unx::IntegrityStore;
using namespace std::chrono_literals;

#ifdef _WIN32
constexpr char kNowhere[] = "NUL";
#else
constexpr char kNowhere[] = "/dev/null";
#endif
constexpr char kFolder[] = "aln-load-exec-";
constexpr int kLoadExecExit = 30;
constexpr auto kLongestEnd = 8s; // a second for the lobby, three for a save, and a slow computer
std::string g_program;

bool StartLibrary() {
  g_mount = MountFn(runtime_savedata_resolve("sceSaveDataMount2"));
  g_umount = UmountFn(runtime_savedata_resolve("sceSaveDataUmount"));
  const auto init = reinterpret_cast<int32_t(ABI*)(const void*)>(runtime_savedata_resolve("sceSaveDataInitialize3"));
  runtime_savedata_set_test_flush(0);
  return g_mount && g_umount && init && init(nullptr) == 0;
}
bool Wait(const std::atomic<bool>& until) {
  for (const auto end = std::chrono::steady_clock::now() + 20s; !until; std::this_thread::sleep_for(1ms))
    if (std::chrono::steady_clock::now() > end) return false;
  return true;
}
bool WaitForFile(const std::string& file) {
  for (const auto end = std::chrono::steady_clock::now() + 20s; !fs::exists(file); std::this_thread::sleep_for(2ms))
    if (std::chrono::steady_clock::now() > end) return false;
  return true;
}

// ---- the game that ends ----
void EndTheGame() {
  using LoadExec = void(ABI*)(const char*, char* const*);
  const auto load_exec = reinterpret_cast<LoadExec>(runtime_services_resolve("sceSystemServiceLoadExec"));
  if (!load_exec) std::_Exit(94);
  load_exec("/app0/eboot.bin", nullptr);
}

std::atomic<bool> g_saving{false}, g_records_work{true};
std::chrono::milliseconds g_pause{0};
bool g_ends_inside = false;

void Phase(const char* phase) {
  if (std::strcmp(phase, "file sync") != 0 || g_saving.exchange(true)) return;
  Event("saving");
  if (g_ends_inside) EndTheGame();
  std::this_thread::sleep_for(g_pause);
  Event("saved");
}

// <scenario> <mutant> <profile folder> <events file>
int Child(const std::vector<std::string>& a) {
  if (a.size() != 4 || a[2].find(kFolder) == std::string::npos || !std::freopen(kNowhere, "w", stdout) || !StartLibrary()) return 90;
  const std::string& scenario = a[0];
  Profile p(a[2], "CUSA00062");
  runtime_integrity_configure(a[2].c_str());
  g_online = scenario == "online";
  runtime_online_configure("", a[2].c_str(), kEur106);
  { Game g(p, kEur106); if (g.Play("anna", 9000) != 0) return 91; }
  aln::unx::note_cheat_applied(aln::cheats::Bit(aln::cheats::Cheat::InfiniteHealth));
  Game game(p, kEur106);
  if (scenario == "busy") {
    std::ofstream(a[3] + ".ready") << "ready";
    if (!WaitForFile(a[3] + ".go")) return 92;
  }
  aln::unx::g_file_step = [](const char*, const fs::path& file) { return g_records_work || file.filename().string().rfind("unx_integrity", 0) != 0; };
  g_events = a[3];
  if (a[1] != "-") g_active_mutant = a[1].c_str();
  std::thread([] { for (;; std::this_thread::sleep_for(5ms)) TellTheChange(); }).detach();
  if (scenario == "idle") {
    EndTheGame();
  } else if (scenario == "marks" || scenario == "busy") {
    g_records_work = scenario == "busy";
    if (game.Play("dora", 7) != 0) return 93;
    g_records_work = true;
    EndTheGame();
  }
  g_pause = scenario == "endless" ? 30000ms : 400ms;
  g_ends_inside = scenario == "inside";
  runtime_savedata_set_test_hooks(nullptr, Phase);
  std::thread([&game] { game.Play("dora", 7); }).detach();
  if (!Wait(g_saving)) return 95;
  if (scenario == "twice") std::thread(EndTheGame).detach();
  if (!g_ends_inside) EndTheGame();
  std::this_thread::sleep_for(20s);
  return 96;
}

struct Ended {
  Profile profile;
  std::string events;
  int code = -1;
  std::chrono::steady_clock::duration took{};
  fs::path Record() const { return profile.user / "unx_integrity.json"; }
  uint32_t Xp(const char* id) { return Game(profile, kEur106).Xp(id); }
  bool Marked() const { return IntegrityStore(Record()).mark_kind("dora") == aln::unx::kMarkCheat; }
  size_t At(const char* event) const { return events.find("\n" + std::string(event) + "\n"); }
  bool Before(const char* first, const char* second) const { return At(first) != std::string::npos && At(second) != std::string::npos && At(first) < At(second); }
};

std::unique_ptr<Ended> EndDuring(const char* scenario) {
  auto e = std::make_unique<Ended>();
  const std::string file = e->profile.user.string() + ".events";
  const char* mutant = g_active_mutant.load();
  const auto start = std::chrono::steady_clock::now();
  HelperProcess game(g_program, {"--child", scenario, mutant ? mutant : "-", e->profile.user.string(), file});
  FileLock held = NO_FILE_LOCK;
  if (std::strcmp(scenario, "busy") == 0) {
    if (!WaitForFile(file + ".ready") || file_lock_take((e->Record().string() + ".aln-lock").c_str(), 1000, &held) != FILE_LOCK_HELD)
      throw std::runtime_error("the test cannot hold the record");
    std::ofstream(file + ".go") << "go";
  }
  e->code = game.Finished(std::strcmp(scenario, "busy") == 0 ? 2 * kLongestEnd : kLongestEnd);
  file_lock_release(&held);
  e->took = std::chrono::steady_clock::now() - start;
  const Bytes seen = Contents(file);
  e->events = "\n" + std::string(seen.begin(), seen.end());
  if (e->At("changed") != std::string::npos) MutationReached();
  return e;
}

// ---- properties ----
std::string EndsAtOnce() {
  const auto e = EndDuring("idle");
  EXPECT(e->code == kLoadExecExit, Tell("the game ended with", e->code));
  EXPECT(e->Before("clean", "log closed") && e->At("left the lobby") == std::string::npos, "the end of a game without Online Play:" + e->events);
  EXPECT(e->took < 5s && e->Xp("anna") == 9000, "a game that saves nothing waits, or lost its save");
  return "";
}

std::string SaveIsFinished() {
  for (const char* scenario : {"saving", "twice", "online"}) {
    const auto e = EndDuring(scenario);
    const std::string in = std::string(" (") + scenario + ")";
    EXPECT(e->code == kLoadExecExit, Tell("the game ended with", e->code) + in);
    EXPECT(e->Xp("anna") == 9000, "the last save is gone" + in);
    EXPECT(e->Xp("dora") == 7, "the progress being saved is lost" + in);
    EXPECT(e->Before("saved", "log closed"), "the log is closed before the save is written" + in);
    EXPECT(e->Marked(), "the character saved last has no mark" + in);
    EXPECT(std::strcmp(scenario, "online") != 0 || e->Before("left the lobby", "log closed"), "the other players are not told" + in);
  }
  return "";
}

std::string SaveThatNeverEnds() {
  for (const char* scenario : {"endless", "inside"}) {
    const auto e = EndDuring(scenario);
    EXPECT(e->code == kLoadExecExit, std::string("the game does not end while a save hangs, ") + scenario);
    EXPECT(e->Xp("anna") == 9000 && e->Xp("dora") == 0, std::string("the last save is not whole, ") + scenario);
    EXPECT(e->Before("saving", "log closed"), "the save was not in progress: this proves nothing");
  }
  return "";
}

std::string MarkIsKept() {
  const auto e = EndDuring("marks");
  EXPECT(e->code == kLoadExecExit && e->Xp("dora") == 7, Tell("the game ended with", e->code));
  EXPECT(e->Marked(), "a mark that waited for its file is lost");
  return "";
}

std::string RecordInUse() {
  const auto e = EndDuring("busy");
  EXPECT(e->code == kLoadExecExit, Tell("the game waits for another one's record:", e->code));
  EXPECT(e->Xp("dora") == 7 && e->Marked(), "a mark is lost while another game has the record");
  return "";
}

std::string ProtocolFollowsTheScripts() {
  const fs::path user = g_root / "online";
  fs::create_directories(user);
  g_online = true;
  for (const char* build : {kEur100, kKr, kEur106})
    for (const int corrections : {0, 1})
      for (const int levels : {0, 1}) {
        runtime_online_configure("", user.string().c_str(), build);
        const std::string in = std::string(build) + (corrections ? " with" : " without") + " corrections and with" + (levels ? "" : "out") + " levels ";
        EXPECT(runtime_online_active(), in + "is offline");
        g_presence = 0;
        runtime_online_scripts_ready(corrections, levels);
        const aln::online::Settings& s = aln::online::settings();
        const int want = build == kEur106 || (!corrections && !levels) ? 1 : corrections && levels ? 2 : corrections ? 3 : 4;
        const int seen = aln::net::online_protocol(s.build, s.simulation);
        EXPECT(seen == want, in + "announces protocol " + std::to_string(seen) + ", not " + std::to_string(want));
        EXPECT(g_presence == 1, in + "is not announced once");
      }
  g_online = false;
  runtime_online_configure("", user.string().c_str(), kEur100);
  g_presence = 0;
  runtime_online_scripts_ready(1, 1);
  EXPECT(g_presence == 0 && !runtime_online_active(), "a game without Online Play is announced");
  return "";
}

struct Property {
  const char* name;
  std::string (*check)();
};
constexpr Property kProperties[] = {
    {"a game that saves nothing ends at once", EndsAtOnce},
    {"a save in progress, its marks and the log are finished before the end", SaveIsFinished},
    {"a save that hangs does not stop the end, and the last save stays", SaveThatNeverEnds},
    {"a mark that waited for its file is written at the end", MarkIsKept},
    {"another game's use of the record delays the end, and no mark is lost", RecordInUse},
    {"the protocol announced follows the parts of the scripts a game got", ProtocolFollowsTheScripts},
};
struct Proof {
  const char* mutant;
  const char* symptom;
  int property;
};
constexpr Proof kProofs[] = {
    {"exit-does-not-wait", "the progress being saved is lost", 1},
    {"exit-waits-too-late", "the log is closed before the save is written", 1},
    {"leave-without-the-save", "the progress being saved is lost", 1},
    {"leave-keeps-the-seat", "the other players are not told", 1},
    {"leave-waits-without-an-end", "the game does not end while a save hangs", 2},
    {"leave-without-the-marks", "a mark that waited for its file is lost", 3},
    {"groups-mixed-up", "without corrections and with levels announces protocol 3, not 4", 5},
};

} // namespace

int main(int argc, char** argv) {
  if (argc > 1 && std::string(argv[1]) == "--child") return Child(std::vector<std::string>(argv + 2, argv + argc));
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  std::error_code ec;
  g_program = fs::absolute(argv[0], ec).string();
#ifdef _WIN32
  if (!g_program.ends_with(".exe")) g_program += ".exe";
#endif
  g_root = fs::temp_directory_path() / (kFolder + std::to_string(std::random_device{}()));
  if (!fs::create_directory(g_root)) return std::puts("FAIL: no temporary folder"), 2;
  CHECK(StartLibrary());
  std::string seen[std::size(kProperties)];
  for (size_t i = 0; i < std::size(kProperties); ++i) seen[i] = CheckProperty(kProperties[i].name, kProperties[i].check);
  for (const Proof& proof : kProofs)
    CheckMutant({proof.mutant, kProperties[proof.property].name, proof.symptom}, seen[proof.property], [&] {
      const ActiveMutant on(proof.mutant);
      return kProperties[proof.property].check();
    });
  fs::remove_all(g_root, ec);
  std::printf("load exec: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
