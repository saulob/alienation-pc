// Which character and which camera the mouse aims from while sessions, seats and menus change, in the three builds: the
// game's own handler that gives a character the frame's controls runs from the prepared stream.dat, with the real trap in
// it, on a computer with up to four players. The aiming sources are switched copies on the test's clock.

#include "mutant_switch.h"
#undef CHECK

#define g_checks vm_checks
#define g_failures vm_failures
#define main script_hook_tests_main
#include "script_hook_tests.cpp"
#undef g_checks
#undef g_failures
#undef main
#undef CHECK

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <functional>
#include <new>
#include <optional>
#include <thread>

#include "aim_camera.h"
#include "aim_player.h"

namespace {
std::atomic<long> g_allocations{0};
}
void* operator new(std::size_t size) {
  ++g_allocations;
  if (void* p = std::malloc(size ? size : 1)) return p;
  throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

namespace {

using namespace std::chrono_literals;

constexpr uint32_t kTrolling = 0x11543021u, kPlayerScript = 0xdc9d5df1u, kPause = 0x59541529u;
constexpr const char* kBuildKeys[] = {"CUSA00062-1.00", "CUSA00062-1.06", "CUSA04430-1.00"};

struct Person {
  int seat = 0;
  int controller = 0;
  bool local = true;
  bool elsewhere = false;    ///< another computer runs this character
  bool menu = false;         ///< their player has a menu open while the game goes on
  bool has_place = true;
  Vec3 pos{};
  bool trolling = false;     ///< the script's own variable
};

struct Camera {
  alignas(16) std::array<float, 16> clip{};
};

// One build's handler, from `is_local_player` to where the character takes the controls.
class Handler {
 public:
  explicit Handler(const char* key) : key_(key), build_(script_hook_build(key)) {
    ready_ = build_ && LoadRealBlock(key, data_);
    if (!ready_) return;
    original_ = data_;
    const unsigned bits = SCRIPT_AIM_BIT | kNoClip;
    ready_ = script_sites_apply(data_.data(), data_.size(), build_, bits) == bits;
    for (size_t i = 0; i < build_->site_count; ++i) {
      if (build_->sites[i].action == SCRIPT_ACTION_AIM_PLAYER) site_ = build_->sites[i].offset;
      if (build_->sites[i].action == SCRIPT_ACTION_NOCLIP_RESUME) moves_ = build_->sites[i].offset;
    }
    constexpr uint8_t kStart[] = {0x00, 0x01, 0x17, 0x0f, 0x5c, 0xa4, 0x66, 0x1c};
    const uint8_t* code = Code();
    for (uint32_t at = site_; at-- > 0 && !start_;)
      if (!std::memcmp(code + at, kStart, sizeof(kStart))) start_ = at;
    constants_.assign(600, 0);
    constants_[build_->player_const] = S(kPlayerHash);
    const uint64_t constants = reinterpret_cast<uint64_t>(constants_.data()), block = reinterpret_cast<uint64_t>(data_.data());
    std::memcpy(frame_.data() + frame_.size() - 0x3d0, &constants, 8);
    std::memcpy(frame_.data() + frame_.size() - 0x3c8, &block, 8);
    const uint64_t stack = reinterpret_cast<uint64_t>(stack_.data());
    std::memcpy(machine_.data() + 0xa0, &stack, 8);
    const uint64_t top = stack + 64;
    std::memcpy(machine_.data() + 0x98, &top, 8);
  }
  bool Ready() const { return ready_ && start_ && site_ - start_ < kReach; }
  bool Controllers() const { return std::strcmp(key_, "CUSA00062-1.00") != 0; }
  const char* Key() const { return key_; }

  // One frame of a character: its handler, then the movement code every frame reaches. True when it took the controls.
  bool Tick(Person& person, bool paused, bool controls) {
    machine_table_.Set(Fields(person));
    const uint64_t self = machine_table_.Value();
    std::memcpy(machine_.data() + 0x80, &self, 8);
    const bool took = !person.elsewhere || !paused ? Run(person, paused, controls) : false;
    if (!paused) Trap(moves_);
    return took;
  }

  // The character's fields as the traps read them, then the aim's trap alone, or the one a cheat has on every frame.
  void Stand(const Person& person) {
    machine_table_.Set(Fields(person));
    const uint64_t self = machine_table_.Value();
    std::memcpy(machine_.data() + 0x80, &self, 8);
  }
  void Walk(float to) { place_[4] = place_[5] = place_[6] = to; }
  void AimTrap() { Trap(site_); }
  void OtherTrap() { Trap(moves_); }

 private:
  static constexpr uint32_t kReach = 0x300, kHandler = 0x420;
  enum class Kind { Nil, Bool, Int, Name, Message, Other };
  struct Value {
    Kind kind = Kind::Nil;
    int64_t n = 0;
    bool operator==(const Value&) const = default;
  };

  const uint8_t* Code() const { return original_.data() + build_->code_base; }
  uint32_t Word(size_t at) const {
    uint32_t v;
    std::memcpy(&v, original_.data() + at, 4);
    return v;
  }
  std::string Name(uint32_t index) const {
    return reinterpret_cast<const char*>(original_.data() + Word(Word(32) + 8 * index + 4));
  }

  std::vector<Entry> Fields(const Person& person) {
    std::vector<Entry> fields{{kStateMachine, 0, S(kPlayerHash)},
                              {kLocalPlayer, 0, person.local ? kTrue : kFalse},
                              {kPlayerIdx, 0, I(person.seat)}};
    if (Controllers()) fields.push_back({kControllerIdx, 0, I(person.controller)});
    if (person.has_place) {
      place_[4] = person.pos.x, place_[5] = person.pos.y, place_[6] = person.pos.z;
      fields.push_back({kPos, 0, kVec3 | reinterpret_cast<uint64_t>(place_.data())});
    }
    std::sort(fields.begin(), fields.end(), [](const Entry& a, const Entry& b) { return a.hash < b.hash; });
    return fields;
  }

  void Trap(uint32_t site) {
    GuestRegs regs{};
    regs.rbp = reinterpret_cast<uint64_t>(frame_.data() + frame_.size());
    regs.r10 = reinterpret_cast<uint64_t>(machine_.data());
    regs.r11 = reinterpret_cast<uint64_t>(data_.data()) + build_->code_base + site;
    regs.rbx = SCRIPT_TRAP_OPCODE;
    script_trap_handler(&regs);
    if (regs.rbx != Code()[site]) throw std::runtime_error("the trap did not resume the game's instruction");
  }

  bool Run(Person& person, bool paused, bool controls) {
    std::vector<Value> stack;
    std::vector<uint32_t> returns;
    const auto pop = [&] {
      if (stack.empty()) throw std::runtime_error("the handler's stack ran empty");
      const Value v = stack.back();
      stack.pop_back();
      return v;
    };
    const auto truth = [](bool b) { return Value{Kind::Bool, b}; };
    const uint8_t* code = Code();
    uint32_t pc = start_;
    for (int steps = 0; steps < 1000; ++steps) {
      if (pc == site_) {
        Trap(site_);
        return true;
      }
      const uint8_t op = code[pc], byte = code[pc + 1];
      uint16_t half;
      uint32_t word;
      std::memcpy(&half, code + pc + 1, 2);
      std::memcpy(&word, code + pc + 1, 4);
      const uint32_t next = pc + (op < 0x40 ? script_loader_lengths()[op] : 1);
      pc = next;
      switch (op) {
        case 0x00: break;
        case 0x03: stack.push_back(truth(false)); break;
        case 0x04: stack.push_back(truth(true)); break;
        case 0x06: stack.push_back({Kind::Int, int8_t(byte)}); break;
        case 0x08: stack.push_back({Kind::Name, half}); break;
        case 0x09: returns.push_back(word); break;
        case 0x0b: stack.push_back(stack.at(stack.size() - 1 - byte)); break;
        case 0x0e: {
          const Value top = pop();
          for (int i = 0; i < byte; ++i) pop();
          stack.push_back(top);
          break;
        }
        case 0x0f: for (int i = 0; i < byte; ++i) pop(); break;
        case 0x11:
          pop();
          if (word != kPause) throw std::runtime_error("an unexpected field");
          stack.push_back(truth(paused));
          break;
        case 0x16:
          if (word != kPlayerScript) throw std::runtime_error("an unexpected test");
          stack.push_back(truth(false));
          break;
        case 0x17:
          if (word == kLocalPlayer) stack.push_back(truth(person.local));
          else if (word == kTrolling) stack.push_back(truth(person.trolling));
          else if (word == kPlayerIdx) stack.push_back({Kind::Int, person.seat});
          else if (word == kControllerIdx) stack.push_back({Kind::Int, person.controller});
          else throw std::runtime_error("an unexpected variable");
          break;
        case 0x19:
          if (word != kTrolling) throw std::runtime_error("an unexpected assignment");
          person.trolling = pop() == truth(true);
          break;
        case 0x1b:
          if (word - start_ < kHandler) {
            pc = word;
          } else if (!returns.empty() && code[returns.back()] == 0x11) { // Game_Systems, whose Pause is read next
            pc = returns.back();
            returns.pop_back();
            stack.push_back({Kind::Other});
          } else {
            return false; // on with the frame, or the blank controls of a player in a menu
          }
          break;
        case 0x1c: if (pop() == truth(true)) pc = word; break;
        case 0x1d: if (pop() == truth(false)) pc = word; break;
        case 0x2c: stack.push_back(truth(pop() == pop())); break;
        case 0x2d: stack.push_back(truth(!(pop() == pop()))); break;
        case 0x33: break;
        case 0x35: pop(); break; // an empty list
        case 0x42: stack.push_back({Kind::Other}); break;
        case 0x1f: {
          const size_t import = Word(12) + 4 * half;
          uint16_t name;
          std::memcpy(&name, original_.data() + import, 2);
          std::vector<Value> args(original_[import + 2]);
          for (size_t i = args.size(); i-- > 0;) args[i] = pop();
          const std::string native = Name(name);
          if (native == "is_sm_remotely_owned_synced") {
            stack.push_back(truth(person.elsewhere));
          } else if (native == "is_reference") {
            stack.push_back(truth(args.at(0).kind == Kind::Message));
          } else if (native == "q_single_v3") {
            const std::string key = Name(uint32_t(args.at(2).n)), value = Name(uint32_t(args.at(3).n));
            bool there;
            if (key == "id" && value == "pause") there = person.menu;
            else if (key == "tag" && value == "player_controls") there = controls && !paused && args.at(5).n == (Controllers() ? person.controller : 0);
            else throw std::runtime_error("an unexpected query " + key + "=" + value);
            stack.push_back(there ? Value{Kind::Message} : Value{});
          } else if (native == "q_v2" || native == "list_join") {
            stack.push_back({Kind::Other});
          } else {
            throw std::runtime_error("an unexpected native " + native);
          }
          break;
        }
        default: throw std::runtime_error("an unexpected instruction " + std::to_string(op));
      }
      if ((word - start_ >= kHandler) && (op == 0x1c || op == 0x1d) && pc == word) return false;
    }
    throw std::runtime_error("the handler did not end");
  }

  const char* key_;
  const ScriptBuild* build_;
  std::vector<uint8_t> data_, original_;
  uint32_t site_ = 0, moves_ = 0, start_ = 0;
  bool ready_ = false;
  Table machine_table_;
  std::array<uint8_t, 0x100> machine_{};
  std::array<uint64_t, 16> stack_{};
  std::array<uint8_t, 0x400> frame_{};
  std::vector<uint64_t> constants_;
  alignas(16) std::array<float, 8> place_{};
};

// A computer running a session. Every frame the aim is compared with where this computer's Player 1 stands.
struct Session {
  Handler& handler;
  std::vector<Person> people;
  std::deque<Camera> cameras;
  Camera* camera = nullptr;
  bool camera_moves = true, camera_first = false, backwards = false, paused = false, controls = true;
  std::string wrong;

  Session(Handler& h, bool online) : handler(h) {
    TestClock::now_value += 10s;
    runtime_cheats_set_online(online ? 1 : 0);
    aim_camera_reset();
    aim_observer_set(1);
  }
  ~Session() {
    aim_observer_set(0);
    runtime_cheats_set_online(0);
  }

  Person& Join(int seat, bool local, int controller, float x) {
    people.push_back({.seat = seat, .controller = controller, .local = local, .elsewhere = !local, .pos = {x, 1.0f, 2.0f}});
    return people.back();
  }
  void Leave(int seat) { std::erase_if(people, [&](const Person& p) { return p.seat == seat; }); }
  void NewCamera() {
    static float number = 100.0f;
    camera = &cameras.emplace_back();
    camera->clip.fill(number += 1.0f);
    aim_camera_note(uintptr_t(camera), "game_camera", 11);
  }
  const Person* One() const {
    for (const Person& p : people)
      if (p.local && p.controller == 0) return &p;
    return nullptr;
  }

  void Frame() {
    TestClock::now_value += 16ms;
    if (camera && camera_moves && camera_first) aim_camera_moved(uintptr_t(camera), camera->clip.data());
    for (size_t i = 0; i < people.size(); ++i) {
      Person& p = people[backwards ? people.size() - 1 - i : i];
      p.pos.x += 0.01f;
      handler.Tick(p, paused, controls);
    }
    if (camera && camera_moves && !camera_first) aim_camera_moved(uintptr_t(camera), camera->clip.data());
    // The moon is a camera of the game too.
    static Camera light;
    aim_camera_moved(uintptr_t(&light), light.clip.data());
    AlnAimWorld world;
    if (!aim_world_read(&world) || !wrong.empty()) return;
    const Person* one = One();
    if (one && one->has_place && !one->menu && !paused && controls && world.player[0] != one->pos.x) wrong = "aims from " + Whose(world.player[0]) + "; ";
    if (one && camera && world.clip[0] != camera->clip[0]) wrong += "aims through the wrong camera; ";
  }
  std::string Whose(float x) const {
    for (const Person& p : people)
      if (p.pos.x == x) return "the player in seat " + std::to_string(p.seat);
    return "a place nobody stands at";
  }

  // `frames` frames, after which the aim has to come from Player 1 or, without one in play, from nobody.
  std::string After(int frames, bool in_play, const char* when, bool from_world = true) {
    for (int i = 0; i < frames; ++i) Frame();
    if (!wrong.empty()) return std::string(when) + ": " + wrong;
    AlnAimWorld world;
    if ((aim_in_play() != 0) != in_play) return std::string(when) + ": " + (in_play ? "nobody is in play" : "the aim is active");
    if (aim_world_read(&world) != (in_play && from_world)) return std::string(when) + (from_world ? ": no origin" : ": an origin without its camera");
    return {};
  }
};

constexpr int kMoment = 3, kGone = 20;  ///< frames: right away; past the time a place counts
#define STEP(expression) \
  if (std::string seen = (expression); !seen.empty()) return seen

using Check = std::string (*)(Handler&);
struct Scenario {
  const char* name;
  Check run;
};

std::string Solo(Handler& h) {
  Session s(h, false);
  STEP(s.After(kGone, false, "before the mission"));
  s.NewCamera();
  s.Join(0, true, 0, 10.0f);
  STEP(s.After(kMoment, true, "in the mission"));
  return s.After(2000, true, "later in the mission");
}

std::string Host(Handler& h) {
  Session s(h, true);
  s.NewCamera();
  s.Join(0, true, 0, 10.0f);
  STEP(s.After(kMoment, true, "alone"));
  for (int seat = 1; seat < 4; ++seat) {
    s.Join(seat, false, 0, 10.0f * float(seat + 1));
    for (const bool backwards : {false, true}) {
      s.backwards = backwards;
      STEP(s.After(30, true, "another computer joined"));
    }
  }
  s.Leave(2);
  return s.After(30, true, "a player left");
}

std::string Client(Handler& h) {
  for (int mine = 1; mine < 4; ++mine) {
    for (const bool backwards : {false, true}) {
      Session s(h, true);
      s.backwards = backwards;
      s.NewCamera();
      for (int seat = 0; seat < 4; ++seat) s.Join(seat, seat == mine, 0, 10.0f * float(seat + 1));
      STEP(s.After(30, true, "as a client"));
      s.Leave(mine == 1 ? 2 : 1);
      STEP(s.After(30, true, "another client left"));
    }
  }
  return {};
}

std::string LocalPlayers(Handler& h) {
  if (!h.Controllers()) return {};  // 1.00 has one player per computer
  for (int count = 2; count <= 4; ++count) {
    for (const bool backwards : {false, true}) {
      Session s(h, false);
      s.backwards = backwards;
      s.NewCamera();
      for (int i = 0; i < count; ++i) s.Join(i, true, i, 10.0f * float(i + 1));
      STEP(s.After(30, true, "local players"));
      s.Leave(0);  // Player 1 is dead: never one of the others
      STEP(s.After(kGone, false, "only the others are in play"));
      s.Join(0, true, 0, 70.0f);
      STEP(s.After(kMoment, true, "Player 1 is back"));
    }
  }
  return {};
}

std::string LocalAndOnline(Handler& h) {
  if (!h.Controllers()) return {};
  for (const bool backwards : {false, true}) {
    Session s(h, true);
    s.backwards = backwards;
    s.NewCamera();
    s.Join(0, false, 0, 10.0f);
    s.Join(1, true, 1, 20.0f);  // Player 2 of this computer has the lower seat
    s.Join(3, true, 0, 40.0f);
    STEP(s.After(30, true, "two players of this computer online"));
    s.Leave(3);
    STEP(s.After(kGone, false, "Player 1 is dead and Player 2 plays on"));
    s.Join(2, true, 0, 60.0f);
    STEP(s.After(kMoment, true, "Player 1 is back in another seat"));
  }
  return {};
}

std::string LateJoin(Handler& h) {
  Session s(h, true);
  s.NewCamera();
  for (int seat = 0; seat < 2; ++seat) s.Join(seat, false, 0, 10.0f * float(seat + 1));
  STEP(s.After(60, false, "watching a match in progress"));
  s.Join(2, true, 0, 50.0f);
  STEP(s.After(kMoment, true, "in play"));
  s.Join(3, false, 0, 90.0f);
  return s.After(kMoment, true, "someone else joined late");
}

// The host left: another computer takes over, and this one runs a character nobody here controls.
std::string HostLost(Handler& h) {
  for (const bool backwards : {false, true}) {
    Session s(h, true);
    s.backwards = backwards;
    s.NewCamera();
    s.Join(0, false, 0, 10.0f);
    s.Join(2, true, 0, 30.0f);
    STEP(s.After(30, true, "before"));
    s.people[0].elsewhere = false;
    STEP(s.After(60, true, "this computer runs the lost player's character"));
    s.Leave(2);
    STEP(s.After(kGone, false, "only the lost player's character is left"));
  }
  return {};
}

std::string Reconnect(Handler& h) {
  for (const int seat : {2, 0, 3}) {
    Session s(h, true);
    s.NewCamera();
    s.Join(1, false, 0, 10.0f);
    s.Join(2, true, 0, 30.0f);
    STEP(s.After(30, true, "before"));
    s.people.clear();
    s.camera_moves = false;
    STEP(s.After(kGone, false, "disconnected"));
    s.Join(seat, true, 0, 80.0f);  // in the match before the new camera moved
    STEP(s.After(kMoment, true, "back, with the old camera", false));
    s.NewCamera();
    STEP(s.After(kMoment, true, "back, with a camera that has not moved", false));
    s.camera_moves = true;
    STEP(s.After(kMoment, true, "back"));
  }
  return {};
}

std::string OtherRoom(Handler& h) {
  for (const bool backwards : {false, true}) {
    Session s(h, true);
    s.backwards = backwards;
    s.NewCamera();
    s.Join(3, true, 0, 30.0f);
    STEP(s.After(30, true, "in the first room"));
    s.camera_moves = false;
    s.people.clear();
    s.Join(1, true, 0, 60.0f);
    s.Join(3, false, 0, 90.0f);  // somebody else has the seat this player had
    STEP(s.After(kMoment, true, "in the other room at once, with the old camera", false));
    s.NewCamera();
    s.camera_moves = true;
    STEP(s.After(kMoment, true, "in the other room"));
    STEP(s.After(400, true, "later in the other room"));
  }
  return {};
}

// The old character runs on for a while beside the new one.
std::string SeatChange(Handler& h) {
  for (const bool backwards : {false, true}) {
    for (const auto& [from, to] : {std::pair{2, 0}, std::pair{0, 2}}) {
      Session s(h, true);
      s.backwards = backwards;
      s.NewCamera();
      s.Join(from, true, 0, 30.0f);
      STEP(s.After(30, true, "before"));
      Person old = s.people[0];
      s.people.clear();
      s.Join(to, true, 0, 60.0f);
      STEP(s.After(1, true, "in the new seat"));
      for (int i = 0; i < 40; ++i) {
        old.pos.x += 0.5f;
        s.Frame();
        s.handler.Tick(old, false, true);
        AlnAimWorld world;
        if (!aim_world_read(&world) || world.player[0] != s.people[0].pos.x) return "the old seat is the origin";
      }
      STEP(s.After(kMoment, true, "after the old character is gone"));
    }
  }
  return {};
}

std::string DeathAndRespawn(Handler& h) {
  for (const bool online : {false, true}) {
    Session s(h, online);
    s.NewCamera();
    s.Join(0, true, 0, 10.0f);
    s.Join(1, false, 0, 20.0f);
    STEP(s.After(30, true, "alive"));
    const Person fallen = s.people[0];
    s.Leave(0);
    STEP(s.After(kGone, false, "dead, the camera on the others"));
    STEP(s.After(200, false, "still dead"));
    s.people.push_back(fallen);
    STEP(s.After(kMoment, true, "revived where they fell"));
    s.Leave(0);
    s.Join(0, true, 0, 300.0f);
    STEP(s.After(1, true, "respawned elsewhere"));
    s.people.back().pos = {-50.0f, 1.0f, 2.0f};
    STEP(s.After(1, true, "teleported"));
  }
  return {};
}

std::string OtherCharacter(Handler& h) {
  Session s(h, false);
  s.NewCamera();
  s.Join(0, true, 0, 10.0f);
  STEP(s.After(30, true, "with the first character"));
  s.people.clear();
  s.camera_moves = false;
  STEP(s.After(kGone, false, "in the main menu"));
  STEP(s.After(600, false, "in the character selection"));
  s.Join(0, true, 0, 500.0f);
  STEP(s.After(kMoment, true, "the next character, with the old camera", false));
  s.NewCamera();
  s.camera_moves = true;
  return s.After(kMoment, true, "in the next match");
}

std::string Invasion(Handler& h) {
  Session s(h, true);
  s.NewCamera();
  for (int seat = 0; seat < 3; ++seat) s.Join(seat, false, 0, 10.0f * float(seat + 1));
  s.Join(3, true, 0, 90.0f);
  STEP(s.After(60, true, "as the invader"));
  s.Leave(3);
  STEP(s.After(kGone, false, "the invader is dead"));
  Session host(h, true);
  host.NewCamera();
  host.Join(0, true, 0, 10.0f);
  host.Join(3, false, 0, 90.0f);
  return host.After(60, true, "invaded");
}

std::string LateData(Handler& h) {
  Session s(h, true);
  s.NewCamera();
  s.Join(0, false, 0, 10.0f);
  s.Join(1, true, 0, 20.0f);
  STEP(s.After(30, true, "before"));
  s.people[1].has_place = false;
  STEP(s.After(2, true, "no place for two frames"));
  STEP(s.After(kGone, false, "no place for a while"));
  s.people[1].has_place = true;
  STEP(s.After(1, true, "a place again"));
  s.camera_moves = false;  // a cutscene has its own camera
  STEP(s.After(kGone, true, "the mission's camera stands still", false));
  s.camera_moves = true;
  STEP(s.After(1, true, "it follows the character again"));
  s.camera_first = true;
  return s.After(kMoment, true, "the camera first");
}

// Pause, inventory, equipment, shop and map are one screen of the game: offline it stops, online it goes on.
std::string Menus(Handler& h) {
  for (const bool online : {true, false}) {
    Session s(h, online);
    s.NewCamera();
    s.Join(0, true, 0, 10.0f);
    s.Join(1, false, 0, 20.0f);
    for (int i = 0; i < 3; ++i) {
      STEP(s.After(30, true, "in play"));
      s.people[0].menu = true;
      s.paused = !online;
      STEP(s.After(kGone, false, "in a menu of the game"));
      STEP(s.After(600, false, "for long in a menu of the game"));
      s.people[0].menu = false;
      s.paused = false;
      STEP(s.After(2, true, "the menu closed"));
    }
    s.people[1].menu = true;
    STEP(s.After(60, true, "someone else has a menu open"));
    s.controls = false;
    STEP(s.After(kGone, false, "the game takes no controls (loading, cutscene, results)"));
    s.controls = true;
    STEP(s.After(1, true, "play goes on"));
  }
  return {};
}

// The game's thread writes the place and the camera while the pad's reads them: never half of one.
std::string Threads(Handler& h) {
  Session s(h, false);
  s.NewCamera();
  s.Join(0, true, 0, 1.0f);
  STEP(s.After(kMoment, true, "before"));
  h.Stand(s.people[0]);
  const auto step = [&](float to) {
    alignas(16) std::array<float, 16> clip;
    clip.fill(to);
    h.Walk(to);
    h.AimTrap();
    aim_camera_moved(uintptr_t(s.camera), clip.data());
  };
  step(1.0f);
  std::atomic<bool> stop{false};
  std::thread game([&] {
    for (int i = 0; !stop; i = (i + 1) % 1000) step(float(i + 1));
  });
  int torn = 0, changes = 0;
  float last = 0.0f;
  for (int i = 0; i < 50000 || (changes < 200 && i < 50000000); ++i) {
    AlnAimWorld world{};
    if (!aim_world_read(&world)) continue;
    torn += world.player[0] != world.player[1] || world.player[1] != world.player[2] ||
            std::adjacent_find(world.clip, world.clip + 16, std::not_equal_to<>()) != world.clip + 16;
    changes += world.player[0] != last;
    last = world.player[0];
  }
  stop = true;
  game.join();
  if (torn) return std::to_string(torn) + " reads mix two places";
  if (changes < 200) return "the two threads never met";
  return {};
}

// Printed, never judged; that a frame allocates nothing is.
std::string Costs(Handler& h) {
  Session s(h, false);
  s.NewCamera();
  s.Join(0, true, 0, 1.0f);
  STEP(s.After(kMoment, true, "before"));
  h.Stand(s.people[0]);
  std::string wrong;
  const auto measure = [&](const char* what, auto&& work) {
    constexpr int kTimes = 200000;
    work();
    const long before = g_allocations;
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < kTimes; ++i) work();
    const std::chrono::duration<double, std::nano> took = std::chrono::steady_clock::now() - start;
    std::printf("cost: %s: %s: %.0f ns, %ld allocations\n", h.Key(), what, took.count() / kTimes, g_allocations - before);
    if (g_allocations != before) wrong += std::string(what) + " allocates; ";
  };
  measure("the trap that reads the character's place", [&] { h.AimTrap(); });
  measure("a cheat's trap passed with every cheat off", [&] { h.OtherTrap(); });
  measure("the camera moved", [&] { aim_camera_moved(uintptr_t(s.camera), s.camera->clip.data()); });
  measure("the place and the camera read for the pad", [] {
    AlnAimWorld world;
    aim_world_read(&world);
  });
  measure("whether a character is in play", [] { aim_in_play(); });
  return wrong;
}

constexpr Scenario kScenarios[] = {
    {"one player offline", Solo},
    {"the host of a session", Host},
    {"a client in every seat", Client},
    {"two to four players on this computer", LocalPlayers},
    {"two players on this computer, online", LocalAndOnline},
    {"joining a match in progress", LateJoin},
    {"the host is lost", HostLost},
    {"reconnecting", Reconnect},
    {"another room", OtherRoom},
    {"another seat", SeatChange},
    {"death, revival, respawn", DeathAndRespawn},
    {"another character and a new match", OtherCharacter},
    {"an invasion", Invasion},
    {"late data", LateData},
    {"the game's menus", Menus},
    {"the game's thread and the pad's", Threads},
};

std::string All(Handler& h) {
  for (const Scenario& s : kScenarios)
    if (const std::string seen = s.run(h); !seen.empty()) return std::string(s.name) + ": " + seen;
  return {};
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  StartOnly(Cheat::InfiniteHealth, 0);
  // Traps belong to one build at a time: each build's are put in place before its scenarios.
  for (const char* key : kBuildKeys) {
    CheckedInput input{std::string("build ") + key};
    Handler build(key);
    CHECK_SEEN(build.Ready(), "the build is not prepared or its handler differs");
    if (!build.Ready()) continue;
    std::string baseline;
    for (const Scenario& s : kScenarios) baseline += CheckProperty(s.name, [&] { return s.run(build); });
    CheckProperty("a frame allocates nothing", [&] { return Costs(build); });
    const auto proof = [&](const char* mutant, const char* property, const char* symptom, Check run = All) {
      const std::string claim = std::string(property) + " (" + key + ")";
      CheckMutant({mutant, claim.c_str(), symptom}, baseline, [&] {
        ActiveMutant active(mutant);
        return run(build);
      });
    };
    proof("remote-position-used", "another computer's player is never the origin", "the player in seat");
    proof("position-off-online", "online the local player is the origin", "nobody is in play");
    proof("place-kept-after-the-player-left", "a place counts only while its character plays", "the aim is active");
    proof("new-character-not-noticed", "a new character is not aimed for with the old camera", "an origin without its camera");
    proof("first-seat-kept", "the new seat counts at once", "aims from");
    proof("old-seat-reused", "a seat this player left is never the origin", "the old seat is the origin");
    proof("old-camera-with-new-character", "a new character is not aimed for with the old camera", "an origin without its camera");
    proof("stopped-camera-used", "a camera that no longer follows is not used", "an origin without its camera");
    proof("any-camera-taken", "only the mission's camera is used", "the wrong camera");
    proof("aim-read-in-menus", "a menu of the game ends the aim", "in a menu of the game: the aim is active");
    proof("place-written-in-parts", "the pad's thread never reads half a place", "reads mix two places", Threads);
    if (build.Controllers()) proof("second-local-player-used", "Player 2 is never the origin", "seat");
  }
  std::printf("mouse aiming sessions: %d checks, %d failures\n", g_checks + vm_checks, g_failures + vm_failures);
  return g_failures + vm_failures == 0 ? 0 : 1;
}
