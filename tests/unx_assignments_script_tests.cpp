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
  block.resize(original + exit_game_script_extra(exit_site) + online_status_script_extra());
  const unsigned cheats = script_sites_verify(block.data(), original, script, script_build_cheats(script), &why);
  bool ok = cheats != 0 && ultrawide_script_patch(block.data(), original, build, &why) == 1 &&
            store_shortcut_script_patch(block.data(), original, build, &why) != STORE_SHORTCUT_FAILED;
  if (with_unx) ok = ok && unx_assignments_script_patch(block.data(), original, build, &why) == 1;
  size_t size = ok ? exit_game_script_patch(block.data(), block.size(), exit_site, &why) : 0;
  size = size ? online_status_script_patch(block.data(), size, block.size(), &why) : 0;
  size = size && unx_assignments_event_patch(block.data(), original, build, &why) ? size : 0;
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

}  // namespace

int main() {
  int run = 0;
  TestTable();
  for (const char* build : {"CUSA00062-1.00", "CUSA00062-1.06", "CUSA04430-1.00"}) TestBuild(build, run);
  std::printf("unx assignments script tests: %d checks, %d builds run, %d failures\n", g_checks, run, g_failures);
  return g_failures ? 1 : 0;
}
