// Early UNX Assignments on each prepared build's real Stated bytecode (game\prepared\<build>\stream.dat): the patch only
// lowers the world level constants of the Assignments tab, its entry and its request, leaves every other byte alone, refuses
// anything it does not recognise, and the other script patches and the cheat sites still verify on its result. A build
// that is not prepared is skipped. No game is run.
// Run: aln-unx-assignments-tests

#include <cstdint>
#include <cstdio>
#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

#include <zlib.h>

#include "exit_game_script.h"
#include "online_status_script.h"
#include "room_leave_script.h"
#include "script_hook.h"
#include "store_shortcut_script.h"
#include "ultrawide_script.h"
#include "unx_assignments_script.h"

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                 \
  do {                                                              \
    ++g_checks;                                                     \
    if (!(cond)) {                                                  \
      ++g_failures;                                                 \
      std::printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
    }                                                               \
  } while (0)

uint32_t Get32(const uint8_t* at) {
  return uint32_t(at[0]) | uint32_t(at[1]) << 8 | uint32_t(at[2]) << 16 | uint32_t(at[3]) << 24;
}

bool LoadBlock(const char* build, std::vector<uint8_t>& out) {
  const ExitGameScriptSite* site = exit_game_script_site(build);
  const std::string path = std::string(ALN_SOURCE_DIR) + "/game/prepared/" + build + "/stream.dat";
  FILE* f = site ? std::fopen(path.c_str(), "rb") : nullptr;
  if (!f) return false;
  std::vector<uint8_t> header(EXIT_GAME_BLOCK_HEADER), packed(site->zsize);
  bool ok = !std::fseek(f, long(site->block), SEEK_SET) && std::fread(header.data(), 1, header.size(), f) == header.size() &&
            Get32(header.data() + 4) == site->zsize && std::fread(packed.data(), 1, packed.size(), f) == packed.size();
  std::fclose(f);
  out.assign(site->dsize, 0);
  uLongf size = site->dsize;
  return ok && crc32(0L, packed.data(), uInt(packed.size())) == site->crc &&
         uncompress(out.data(), &size, packed.data(), uLong(packed.size())) == Z_OK && size == site->dsize;
}

// The same deflate settings as aln_script_stream_install: the patched block must still fit the original's units.
size_t DeflatedSize(const std::vector<uint8_t>& data) {
  z_stream stream{};
  if (deflateInit2(&stream, 9, Z_DEFLATED, 15, 8, Z_DEFAULT_STRATEGY) != Z_OK) return SIZE_MAX;
  std::vector<uint8_t> out(deflateBound(&stream, uLong(data.size())));
  stream.next_in = const_cast<Bytef*>(data.data());
  stream.avail_in = uInt(data.size());
  stream.next_out = out.data();
  stream.avail_out = uInt(out.size());
  const int result = deflate(&stream, Z_FINISH);
  const size_t size = stream.total_out;
  deflateEnd(&stream);
  return result == Z_STREAM_END ? size : SIZE_MAX;
}

// Every script patch of a game start, in the order of aln_script_stream_install; false when one does not apply.
bool PatchAll(const char* build, std::vector<uint8_t>& block, bool with_unx) {
  const char* why = "";
  const ExitGameScriptSite* exit_site = exit_game_script_site(build);
  const ScriptBuild* script = script_hook_build(build);
  const size_t original = block.size();
  block.resize(original + exit_game_script_extra(exit_site) + online_status_script_extra() + room_leave_script_extra() +
               stale_missions_script_extra());
  const unsigned cheats = script_sites_verify(block.data(), original, script, script_build_cheats(script), &why);
  const unsigned wanted = script_build_invasion(script) | script_build_hosting(script);
  const unsigned online = script_sites_verify(block.data(), original, script, script_build_invasion(script), &why) |
                          script_sites_verify(block.data(), original, script, script_build_hosting(script), &why);
  bool ok = cheats != 0 && ultrawide_script_patch(block.data(), original, build, &why) == 1 &&
            store_shortcut_script_patch(block.data(), original, build, &why) != STORE_SHORTCUT_FAILED;
  if (with_unx) ok = ok && unx_assignments_script_patch(block.data(), original, build, &why) == 1;
  size_t size = ok ? exit_game_script_patch(block.data(), block.size(), exit_site, &why) : 0;
  size = size ? online_status_script_patch(block.data(), size, block.size(), &why) : 0;
  size = size ? room_leave_script_patch(block.data(), size, block.size(), &why) : 0;
  size = size ? stale_missions_script_patch(block.data(), size, block.size(), &why) : 0;
  size = size && unx_assignments_event_patch(block.data(), original, build, &why) ? size : 0;
  // Online play traps the Invasion and Hosting groups, observers included, on the block the other patches rewrote.
  if (size) {
    std::vector<uint8_t> trapped = block;
    ok = ok && online == wanted && script_sites_apply(trapped.data(), size, script, online) == wanted;
    script_traps_reset();
  }
  ok = ok && size && script_sites_apply(block.data(), size, script, cheats) != 0;
  block.resize(size);
  return ok;
}

// What the game's compare does at a gate: the tab and the entry need level >= operand; the request needs level > operand.
bool Open(UnxAssignmentsGateRole role, int operand, int world_level) {
  return role == UNX_GATE_NETWORK || role == UNX_GATE_PUSH ? world_level > operand : !(world_level < operand);
}

std::vector<uint8_t> shifted_header(std::vector<uint8_t> block) {
  block[0x14] ^= 0x01;
  return block;
}

void TestTable() {
  const char* why = "";
  uint8_t scrap[64] = {0};
  CHECK(unx_assignments_script_build("CUSA00062-1.00") && unx_assignments_script_build("CUSA00062-1.00")->gate_count == 3);
  CHECK(unx_assignments_script_build("CUSA04430-1.00") && unx_assignments_script_build("CUSA04430-1.00")->gate_count == 3);
  CHECK(unx_assignments_script_build("CUSA00062-1.06") && unx_assignments_script_build("CUSA00062-1.06")->gate_count == 4);
  CHECK(unx_assignments_script_build("CUSA00062-1.06")->level_too_low && !unx_assignments_script_build("CUSA00062-1.00")->level_too_low);
  CHECK(!unx_assignments_script_build("CUSA00062-1.05") && !unx_assignments_script_build(nullptr));
  CHECK(unx_assignments_script_patch(scrap, sizeof(scrap), "CUSA00062-1.05", &why) == 0);
  CHECK(unx_assignments_script_patch(scrap, sizeof(scrap), "CUSA00062-1.06", &why) == 0);
  for (UnxAssignmentsGateRole role : {UNX_GATE_MENU, UNX_GATE_NETWORK, UNX_GATE_ENTRY, UNX_GATE_PUSH}) {
    CHECK(!Open(role, unx_assignments_gate_original(role), 0));
    CHECK(Open(role, unx_assignments_gate_original(role), 1) && Open(role, unx_assignments_gate_original(role), 2));
    for (int level = 0; level <= 9; ++level) CHECK(Open(role, unx_assignments_gate_patched(role), level));
  }
}

void TestBuild(const char* build, int& run) {
  const UnxAssignmentsBuild* b = unx_assignments_script_build(build);
  std::vector<uint8_t> original;
  if (!b || !LoadBlock(build, original)) {
    std::printf("skipped %s: its prepared stream.dat is missing or not the build's\n", build);
    return;
  }
  ++run;
  const char* why = "";

  std::vector<uint8_t> patched = original;
  CHECK(unx_assignments_script_patch(patched.data(), patched.size(), build, &why) == 1);
  size_t changed = 0;
  for (size_t i = 0; i < original.size(); ++i) {
    if (original[i] == patched[i]) continue;
    ++changed;
    bool at_gate = false;
    for (int g = 0; g < b->gate_count; ++g) at_gate |= i == size_t(b->code_base) + b->gates[g].offset + 1;
    CHECK(at_gate);
  }
  CHECK(changed == size_t(b->gate_count));
  for (int g = 0; g < b->gate_count; ++g) {
    const UnxAssignmentsGate& gate = b->gates[g];
    const size_t at = size_t(b->code_base) + gate.offset;
    CHECK(original[at] == 0x06 && original[at + 1] == uint8_t(unx_assignments_gate_original(gate.role)));
    CHECK(patched[at + 1] == uint8_t(unx_assignments_gate_patched(gate.role)));
    CHECK(!Open(gate.role, int8_t(original[at + 1]), 0) && Open(gate.role, int8_t(original[at + 1]), 1));
    CHECK(Open(gate.role, int8_t(patched[at + 1]), 0));
  }

  std::vector<uint8_t> again = patched;
  CHECK(unx_assignments_script_patch(again.data(), again.size(), build, &why) == 0 && again == patched);

  // The bountiesUpdated handler: 1.06 reads a `user` variable nothing sets; the patch reads user_idx like the getBounties answer.
  const std::vector<uint8_t> read_user = {0x17, 0x2e, 0x40, 0xad, 0x87};
  const std::vector<uint8_t> read_user_idx = {0x17, 0xf3, 0xb3, 0x5e, 0x5b};
  const size_t code_end = size_t(b->code_base) + Get32(original.data() + 0x18);
  auto count = [&](const std::vector<uint8_t>& data, const std::vector<uint8_t>& needle) {
    size_t n = 0;
    for (size_t i = b->code_base; i + needle.size() <= code_end; ++i) n += std::equal(needle.begin(), needle.end(), data.begin() + long(i));
    return n;
  };
  const bool has_user_read = std::string(build) == "CUSA00062-1.06";
  CHECK(count(original, read_user) == (has_user_read ? 1u : 0u));

  std::vector<uint8_t> fixed = original;
  CHECK(unx_assignments_event_patch(fixed.data(), fixed.size(), build, &why) == 1);
  size_t event_changes = 0, first_event_change = 0;
  for (size_t i = 0; i < original.size(); ++i)
    if (original[i] != fixed[i] && !event_changes++) first_event_change = i;
  CHECK(event_changes <= (has_user_read ? 10u : 0u));
  if (has_user_read) {
    const size_t user_read = first_event_change - 1;  // the `var` opcode itself is unchanged
    CHECK(count(fixed, read_user) == 0 && std::equal(read_user_idx.begin(), read_user_idx.end(), fixed.begin() + long(user_read)));
    CHECK(fixed[user_read + 5] == 0x1b &&
          Get32(fixed.data() + user_read + 6) == user_read + 10 - b->code_base);  // to the very next instruction
    CHECK(original[user_read + 5] == 0x11 && original[user_read + 10] == 0x0b);  // `get .idx`, then `pick`
    std::vector<uint8_t> twice = fixed;
    CHECK(unx_assignments_event_patch(twice.data(), twice.size(), build, &why) == 0 && twice == fixed);
    for (size_t at : {size_t(0), size_t(5), size_t(10)}) {
      std::vector<uint8_t> tampered = original;
      tampered[user_read + at] ^= 0x01;
      const std::vector<uint8_t> before = tampered;
      CHECK(unx_assignments_event_patch(tampered.data(), tampered.size(), build, &why) == 0 && tampered == before);
    }
  }
  CHECK(unx_assignments_event_patch(shifted_header(original).data(), original.size(), build, &why) == 0);

  // One changed byte anywhere in a gate's window, a header word or a name refuses the patch and writes nothing.
  for (int g = 0; g < b->gate_count; ++g) {
    for (int delta : {-10, -1, 0, 1, 2, 3, 8, 11}) {
      std::vector<uint8_t> tampered = original;
      tampered[size_t(int64_t(b->code_base) + b->gates[g].offset + delta)] ^= 0x01;
      const std::vector<uint8_t> before = tampered;
      CHECK(unx_assignments_script_patch(tampered.data(), tampered.size(), build, &why) == 0 && tampered == before);
    }
  }
  std::vector<uint8_t> shifted = original;
  shifted[0x14] ^= 0x01;
  CHECK(unx_assignments_script_patch(shifted.data(), shifted.size(), build, &why) == 0);
  const uint32_t names = Get32(original.data() + 0x20);
  for (uint16_t index : {b->bounties, b->get_bounties, b->new_bounties}) {
    std::vector<uint8_t> renamed = original;
    renamed[Get32(renamed.data() + names + 8u * index + 4u)] ^= 0x20;
    CHECK(unx_assignments_script_patch(renamed.data(), renamed.size(), build, &why) == 0);
  }

  // The other script patches and the cheat sites are not disturbed by it.
  std::vector<uint8_t> stacked = patched;
  CHECK(store_shortcut_script_patch(stacked.data(), stacked.size(), build, &why) != STORE_SHORTCUT_FAILED);
  CHECK(ultrawide_script_patch(stacked.data(), stacked.size(), build, &why) == 1);
  const ScriptBuild* script = script_hook_build(build);
  const unsigned cheats = script_build_cheats(script);
  CHECK(cheats != 0);
  CHECK(script_sites_verify(patched.data(), patched.size(), script, cheats, &why) == cheats);
  CHECK(script_sites_verify(original.data(), original.size(), script, cheats, &why) == cheats);
  const ExitGameScriptSite* exit_site = exit_game_script_site(build);
  stacked = patched;
  stacked.resize(patched.size() + exit_game_script_extra(exit_site) + online_status_script_extra());
  const size_t exit_size = exit_game_script_patch(stacked.data(), stacked.size(), exit_site, &why);
  CHECK(exit_size != 0);
  CHECK(online_status_script_patch(stacked.data(), exit_size, stacked.size(), &why) != 0);

  // Everything at once (all script patches, the cheat traps included) still fits the block, with and without the unlock.
  const uint64_t capacity = uint64_t(exit_site->units) * 64u - EXIT_GAME_BLOCK_HEADER;
  std::vector<uint8_t> with = original, without = original;
  CHECK(PatchAll(build, with, true) && PatchAll(build, without, false));
  CHECK(DeflatedSize(with) <= capacity && DeflatedSize(without) <= capacity);
  std::printf("%s: %zu of %llu bytes with the unlock, %zu without\n", build, DeflatedSize(with),
              static_cast<unsigned long long>(capacity), DeflatedSize(without));
}

// INV-N8F247: the squad host's Leave branch sends Network_Manager's own update_room_filters, as its join path does.
struct RoomLeaveExpected {
  const char* build;
  uint32_t leave_jump, loop, join_send, helper;
};
constexpr RoomLeaveExpected kRoomLeave[] = {
    {"CUSA00062-1.00", 0x156d84u, 0x156c7au, 0x159096u, 0x155b18u},
    {"CUSA00062-1.06", 0x193c30u, 0x193b26u, 0x196010u, 0x192919u},
    {"CUSA04430-1.00", 0x160fe5u, 0x160edbu, 0x16330au, 0x15fd4bu},
};

void Put32(std::vector<uint8_t>& out, uint8_t op, uint32_t value) {
  out.push_back(op);
  for (int i = 0; i < 4; ++i) out.push_back(uint8_t(value >> (8 * i)));
}

void TestRoomLeave(const RoomLeaveExpected& want) {
  std::vector<uint8_t> original;
  if (!LoadBlock(want.build, original)) return;
  RoomLeaveSites s;
  CHECK(room_leave_script_sites(original.data(), original.size(), &s) == nullptr);
  CHECK(s.base == Get32(original.data() + 0x14) && s.leave_jump == want.leave_jump && s.loop == want.loop &&
        s.join_send == want.join_send && s.helper == want.helper);
  const uint8_t* code = original.data() + s.base;
  // The join path: self, the message name, a new table, then the helper with a return address.
  CHECK(code[s.join_send] == 0x42 && code[s.join_send + 1] == 0x08 && code[s.join_send + 4] == 0x13 &&
        code[s.join_send + 5] == 0x09 && code[s.join_send + 10] == 0x1b && Get32(code + s.join_send + 11) == s.helper);
  CHECK(uint16_t(code[s.join_send + 2] | code[s.join_send + 3] << 8) == s.update_room_filters);
  CHECK(code[s.leave_jump] == 0x1b && Get32(code + s.leave_jump + 1) == s.loop);

  const char* why = "";
  std::vector<uint8_t> patched = original;
  patched.resize(original.size() + room_leave_script_extra());
  const size_t size = room_leave_script_patch(patched.data(), original.size(), patched.size(), &why);
  CHECK(size > original.size());
  if (size <= original.size()) return;
  const uint32_t start = uint32_t(original.size()) - s.base;
  CHECK(patched[s.base + s.leave_jump] == 0x1b && Get32(patched.data() + s.base + s.leave_jump + 1) == start);
  size_t outside = 0;
  for (size_t i = 0; i < original.size(); ++i)
    if (original[i] != patched[i] && (i <= s.base + s.leave_jump || i > s.base + s.leave_jump + 4)) ++outside;
  CHECK(outside == 0);

  std::vector<uint8_t> want_code = {0x00, 0x05};
  Put32(want_code, 0x16, 0x111036b9u);
  Put32(want_code, 0x1d, start + 34 - 5);
  want_code.insert(want_code.end(), {0x42, 0x08, uint8_t(s.update_room_filters), uint8_t(s.update_room_filters >> 8), 0x13});
  Put32(want_code, 0x09, start + 27);
  Put32(want_code, 0x1b, s.helper);
  want_code.insert(want_code.end(), {0x0f, 0x01});
  Put32(want_code, 0x1b, s.loop);
  CHECK(size - original.size() == want_code.size() && size - original.size() <= room_leave_script_extra());
  CHECK(std::equal(want_code.begin(), want_code.end(), patched.begin() + long(original.size())));

  std::vector<uint8_t> again = patched;
  again.resize(size + room_leave_script_extra());
  const std::vector<uint8_t> kept = again;
  CHECK(room_leave_script_patch(again.data(), size, again.size(), &why) == 0 && again == kept);

  std::vector<uint8_t> small = original;
  small.resize(original.size() + room_leave_script_extra() - 1);
  CHECK(room_leave_script_patch(small.data(), original.size(), small.size(), &why) == 0 &&
        std::equal(original.begin(), original.end(), small.begin()));

  const uint32_t leave_at = s.base + s.leave_jump - 11;
  for (const uint32_t spot : {leave_at + 1, leave_at + 5, leave_at + 10, s.base + s.join_send - 9, s.base + s.join_send + 2,
                              s.base + s.join_send + 4, s.base + s.helper + 4, s.base + s.helper + 40, s.base + s.loop + 4}) {
    std::vector<uint8_t> tampered = original;
    tampered[spot] ^= 0x01;
    tampered.resize(original.size() + room_leave_script_extra());
    const std::vector<uint8_t> before = tampered;
    CHECK(room_leave_script_patch(tampered.data(), original.size(), tampered.size(), &why) == 0 && tampered == before);
  }

  const ScriptBuild* script = script_hook_build(want.build);
  const unsigned invasion = script_build_invasion(script);
  CHECK(invasion != 0 && script_sites_verify(patched.data(), size, script, invasion, &why) == invasion);
  std::printf("%s: room leave patch appends %zu bytes at code offset 0x%x\n", want.build, size - original.size(), start);
}

// FIX-B8E472: a reset of a logged-in connection clears the Battles map's online missions with the login path's own send.
struct StaleMissionsExpected {
  const char* build;
  uint32_t store, login_send, helper;
};
constexpr StaleMissionsExpected kStaleMissions[] = {
    {"CUSA00062-1.00", 0x7296u, 0x5289u, 0x2b39u},
    {"CUSA00062-1.06", 0x8572u, 0x628eu, 0x2b81u},
    {"CUSA04430-1.00", 0x72adu, 0x5290u, 0x2b40u},
};

void TestStaleMissions(const StaleMissionsExpected& want) {
  std::vector<uint8_t> original;
  if (!LoadBlock(want.build, original)) return;
  StaleMissionsSites s;
  CHECK(stale_missions_script_sites(original.data(), original.size(), &s) == nullptr);
  CHECK(s.base == Get32(original.data() + 0x14) && s.store == want.store && s.login_send == want.login_send &&
        s.helper == want.helper);
  const uint8_t* code = original.data() + s.base;
  CHECK(code[s.store - 1] == 0x03 && code[s.store] == 0x19 && Get32(code + s.store + 1) == 0xbfded186u);

  const char* why = "";
  std::vector<uint8_t> patched = original;
  patched.resize(original.size() + stale_missions_script_extra());
  const size_t size = stale_missions_script_patch(patched.data(), original.size(), patched.size(), &why);
  CHECK(size > original.size());
  if (size <= original.size()) return;
  const uint32_t start = uint32_t(original.size()) - s.base;
  CHECK(patched[s.base + s.store] == 0x1b && Get32(patched.data() + s.base + s.store + 1) == start);
  size_t outside = 0;
  for (size_t i = 0; i < original.size(); ++i)
    if (original[i] != patched[i] && (i < s.base + s.store || i > s.base + s.store + 4)) ++outside;
  CHECK(outside == 0);

  std::vector<uint8_t> want_code = {0x00, 0x05};
  Put32(want_code, 0x18, 0xbfded186u);
  Put32(want_code, 0x1d, start + 31);
  want_code.insert(want_code.end(), {0x08, uint8_t(s.data), uint8_t(s.data >> 8)});
  want_code.insert(want_code.end(), {0x08, uint8_t(s.remove_all), uint8_t(s.remove_all >> 8), 0x13});
  Put32(want_code, 0x09, start + 29);
  Put32(want_code, 0x1b, s.helper);
  want_code.insert(want_code.end(), {0x0f, 0x01});
  Put32(want_code, 0x19, 0xbfded186u);
  Put32(want_code, 0x1b, s.store + 5);
  CHECK(size - original.size() == want_code.size() && size - original.size() <= stale_missions_script_extra());
  CHECK(std::equal(want_code.begin(), want_code.end(), patched.begin() + long(original.size())));

  std::vector<uint8_t> again = patched;
  again.resize(size + stale_missions_script_extra());
  const std::vector<uint8_t> kept = again;
  CHECK(stale_missions_script_patch(again.data(), size, again.size(), &why) == 0 && again == kept);

  std::vector<uint8_t> small = original;
  small.resize(original.size() + stale_missions_script_extra() - 1);
  CHECK(stale_missions_script_patch(small.data(), original.size(), small.size(), &why) == 0 &&
        std::equal(original.begin(), original.end(), small.begin()));

  for (const uint32_t spot : {s.base + s.store - 1, s.base + s.store + 1, s.base + s.store + 7, s.base + s.login_send + 1,
                              s.base + s.login_send + 4, s.base + s.login_send + 6, s.base + s.helper}) {
    std::vector<uint8_t> tampered = original;
    tampered[spot] ^= 0x01;
    tampered.resize(original.size() + stale_missions_script_extra());
    const std::vector<uint8_t> before = tampered;
    CHECK(stale_missions_script_patch(tampered.data(), original.size(), tampered.size(), &why) == 0 && tampered == before);
  }
  std::printf("%s: stale missions patch appends %zu bytes at code offset 0x%x\n", want.build, size - original.size(), start);
}

}  // namespace

int main() {
  int run = 0;
  TestTable();
  for (const char* build : {"CUSA00062-1.00", "CUSA00062-1.06", "CUSA04430-1.00"}) TestBuild(build, run);
  for (const RoomLeaveExpected& want : kRoomLeave) TestRoomLeave(want);
  for (const StaleMissionsExpected& want : kStaleMissions) TestStaleMissions(want);
  const char* why = "";
  uint8_t scrap[64] = {};
  RoomLeaveSites none;
  CHECK(room_leave_script_sites(scrap, sizeof(scrap), &none) != nullptr &&
        !room_leave_script_patch(scrap, sizeof(scrap), sizeof(scrap), &why));
  std::printf("unx assignments script tests: %d checks, %d builds run, %d failures\n", g_checks, run, g_failures);
  return g_failures ? 1 : 0;
}
