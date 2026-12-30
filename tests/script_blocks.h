// The script block of a prepared build, and the port's patches of a game start on it.
#pragma once

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include <zlib.h>

#include "build_parity_script.h"
#include "exit_game_script.h"
#include "game_build_run.h"
#include "league_row_script.h"
#include "online_status_script.h"
#include "room_leave_script.h"
#include "script_hook.h"
#include "store_shortcut_script.h"
#include "ultrawide_script.h"
#include "unx_assignments_script.h"

inline uint32_t Get32(const uint8_t* at) {
  return uint32_t(at[0]) | uint32_t(at[1]) << 8 | uint32_t(at[2]) << 16 | uint32_t(at[3]) << 24;
}

inline bool LoadBlock(const char* build, std::vector<uint8_t>& out) {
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
  const bool read = ok && crc32(0L, packed.data(), uInt(packed.size())) == site->crc &&
                    uncompress(out.data(), &size, packed.data(), uLong(packed.size())) == Z_OK && size == site->dsize;
  if (read) GameBuildRead(build);
  return read;
}

// Every script patch of a game start, in the order of aln_script_stream_install; false when one does not apply.
inline bool PatchAll(const char* build, std::vector<uint8_t>& block, bool with_unx) {
  const char* why = "";
  const ExitGameScriptSite* exit_site = exit_game_script_site(build);
  const ScriptBuild* script = script_hook_build(build);
  const size_t original = block.size();
  block.resize(original + exit_game_script_extra(exit_site) + online_status_script_extra() + room_leave_script_extra() +
               stale_missions_script_extra() + league_row_script_extra() + PARITY_GROUPS * build_parity_script_extra());
  const unsigned cheats = script_sites_verify(block.data(), original, script, script_build_cheats(script), &why);
  unsigned wanted = 0, online = 0;
  for (const unsigned group : {script_build_invasion(script), script_build_hosting(script), script_build_aim(script),
                               script_build_mission(script)}) {
    wanted |= group;
    online |= script_sites_verify(block.data(), original, script, group, &why);
  }
  bool ok = cheats != 0 && ultrawide_script_patch(block.data(), original, build, &why) == 1 &&
            store_shortcut_script_patch(block.data(), original, build, &why) != STORE_SHORTCUT_FAILED;
  if (with_unx) ok = ok && unx_assignments_script_patch(block.data(), original, build, &why) == 1;
  size_t size = ok ? exit_game_script_patch(block.data(), block.size(), exit_site, &why) : 0;
  size = size ? online_status_script_patch(block.data(), size, block.size(), &why) : 0;
  size = size ? room_leave_script_patch(block.data(), size, block.size(), &why) : 0;
  size = size ? stale_missions_script_patch(block.data(), size, block.size(), &why) : 0;
  size = size ? league_row_script_patch(block.data(), size, block.size(), build, &why) : 0;
  for (const ParityGroup group : {PARITY_LEAGUES, PARITY_OFFICIAL_FIXES, PARITY_DIFFICULTIES, PARITY_STATUS, PARITY_SQUADS})
    size = size ? build_parity_script_patch(block.data(), size, block.size(), build, group, &why) : 0;
  size = size && unx_assignments_event_patch(block.data(), original, build, &why) ? size : 0;
  // These groups are trapped, observers included, on the block the other patches rewrote.
  if (size) {
    std::vector<uint8_t> trapped = block;
    ok = ok && online == wanted && script_sites_apply(trapped.data(), size, script, online) == wanted;
    script_traps_reset();
  }
  ok = ok && size && script_sites_apply(block.data(), size, script, cheats) != 0;
  block.resize(size);
  return ok;
}
