#include "exit_game_stream.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <zlib.h>

#include "build_parity_script.h"
#include "exit_game_script.h"
#include "league_row_script.h"
#include "online_status_script.h"
#include "room_leave_script.h"
#include "runtime.h"
#include "script_copies.h"
#include "script_hook.h"
#include "store_shortcut_script.h"
#include "ultrawide_script.h"
#include "unx_assignments_script.h"
#include "utf8.h"

namespace {

constexpr uint32_t kBytecodeType = 0x53544144u;  // "DATS"
constexpr uint32_t kUnit = 64;

struct Storage {
    std::vector<unsigned char> payload;
    uint32_t zsize = 0;
    uint32_t dsize = 0;
};

Storage g_storage;

void SetDetail(char *detail, size_t size, const std::string &text) {
    if (detail && size) std::snprintf(detail, size, "%s", text.c_str());
}

bool ReadAt(std::ifstream &file, uint64_t offset, void *data, size_t size) {
    file.clear();
    file.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
    file.read(static_cast<char *>(data), static_cast<std::streamsize>(size));
    return file && file.gcount() == static_cast<std::streamsize>(size);
}

// Level 9 with zlib's default memory level keeps the patched block about 1.3 KiB within the original's units; memory
// level 9 compresses this bytecode worse and does not fit.
bool Deflate(const std::vector<unsigned char> &data, std::vector<unsigned char> &out) {
    z_stream stream{};
    if (deflateInit2(&stream, 9, Z_DEFLATED, 15, 8, Z_DEFAULT_STRATEGY) != Z_OK) return false;
    out.resize(deflateBound(&stream, static_cast<uLong>(data.size())));
    stream.next_in = const_cast<Bytef *>(data.data());
    stream.avail_in = static_cast<uInt>(data.size());
    stream.next_out = out.data();
    stream.avail_out = static_cast<uInt>(out.size());
    const int result = deflate(&stream, Z_FINISH);
    out.resize(stream.total_out);
    deflateEnd(&stream);
    return result == Z_STREAM_END;
}

}  // namespace

extern "C" void aln_script_stream_install(const char *app0, const char *build_key, int wanted, AlnScriptPatches *out) {
    *out = AlnScriptPatches{};
    const auto fail = [&](const std::string &why) {
        if (wanted & ALN_SCRIPT_EXIT_GAME) SetDetail(out->exit_game, sizeof(out->exit_game), why);
        if (wanted & ALN_SCRIPT_ONLINE_STATUS) SetDetail(out->online_status, sizeof(out->online_status), why);
        if (wanted & ALN_SCRIPT_CHEATS) SetDetail(out->cheats, sizeof(out->cheats), why);
        if (wanted & ALN_SCRIPT_ULTRAWIDE) SetDetail(out->ultrawide, sizeof(out->ultrawide), why);
        if (wanted & ALN_SCRIPT_STORE_SHORTCUT) SetDetail(out->store_shortcut, sizeof(out->store_shortcut), "kept: " + why);
        if (wanted & ALN_SCRIPT_UNX_ASSIGNMENTS) SetDetail(out->unx_assignments, sizeof(out->unx_assignments), why);
        if (wanted & ALN_SCRIPT_UNX_EVENT) SetDetail(out->unx_event, sizeof(out->unx_event), why);
        if (wanted & ALN_SCRIPT_ROOM_LEAVE) SetDetail(out->room_leave, sizeof(out->room_leave), why);
        if (wanted & ALN_SCRIPT_STALE_MISSIONS) SetDetail(out->stale_missions, sizeof(out->stale_missions), why);
        if (wanted & ALN_SCRIPT_LEAGUE_ROW) SetDetail(out->league_row, sizeof(out->league_row), why);
        if (wanted & ALN_SCRIPT_LEAGUES) SetDetail(out->leagues, sizeof(out->leagues), why);
        if (wanted & ALN_SCRIPT_OFFICIAL_FIXES) SetDetail(out->official_fixes, sizeof(out->official_fixes), why);
        if (wanted & ALN_SCRIPT_DIFFICULTIES) SetDetail(out->difficulties, sizeof(out->difficulties), why);
        if (wanted & ALN_SCRIPT_STATUS) SetDetail(out->status, sizeof(out->status), why);
        if (wanted & ALN_SCRIPT_SQUADS) SetDetail(out->squads, sizeof(out->squads), why);
        if (wanted & ALN_SCRIPT_INVASION) SetDetail(out->invasion, sizeof(out->invasion), why);
        if (wanted & ALN_SCRIPT_HOSTING) SetDetail(out->hosting, sizeof(out->hosting), why);
        script_traps_reset();
        out->cheat_mask = 0;
    };
    const auto started = std::chrono::steady_clock::now();
    const ExitGameScriptSite *site = exit_game_script_site(build_key);
    if (!site) return fail("not a supported build");
    if (!app0 || !*app0) return fail("no game folder");
    const std::filesystem::path archive = aln::PathFromUtf8(app0) / "stream.dat";
    std::error_code ec;
    const uint64_t stream_size = std::filesystem::file_size(archive, ec);
    if (ec) return fail("stream.dat cannot be read");
    const uint64_t block_end = site->block + static_cast<uint64_t>(site->units) * kUnit;
    if (block_end > stream_size) return fail("stream.dat is shorter than the build's");

    std::ifstream file(archive, std::ios::binary);
    uint32_t header[6];
    if (!file || !ReadAt(file, site->block, header, sizeof(header))) return fail("the bytecode block cannot be read");
    const uint32_t id = static_cast<uint32_t>(site->block / kUnit);
    if (header[0] != id || header[4] != id || header[5] != kBytecodeType || header[1] != site->zsize ||
        header[2] != site->dsize || header[3] != site->units)
        return fail("unexpected bytecode block");
    std::vector<unsigned char> compressed(site->zsize);
    if (!ReadAt(file, site->block + EXIT_GAME_BLOCK_HEADER, compressed.data(), compressed.size()))
        return fail("the bytecode cannot be read");
    if (crc32(0L, compressed.data(), static_cast<uInt>(compressed.size())) != site->crc)
        return fail("bytecode identity mismatch");

    std::vector<unsigned char> bytecode(site->dsize + exit_game_script_extra(site) + online_status_script_extra() +
                                        room_leave_script_extra() + stale_missions_script_extra() +
                                        league_row_script_extra() + PARITY_GROUPS * build_parity_script_extra());
    uLongf inflated = site->dsize;
    if (uncompress(bytecode.data(), &inflated, compressed.data(), static_cast<uLong>(compressed.size())) != Z_OK ||
        inflated != site->dsize)
        return fail("the bytecode does not inflate");
    size_t size = site->dsize;
    int applied = 0;
    const char *why = "";
    const ScriptBuild *script_build = script_hook_build(build_key);
    unsigned cheat_sites = 0;
    if (wanted & ALN_SCRIPT_CHEATS) {
        cheat_sites = script_sites_verify(bytecode.data(), site->dsize, script_build, script_build_cheats(script_build), &why);
        if (!cheat_sites) SetDetail(out->cheats, sizeof(out->cheats), why);
    }
    std::string unx_diag;
    if (wanted & ALN_SCRIPT_INVASION) {
        const unsigned invasion = script_build_invasion(script_build);
        const unsigned verified = invasion ? script_sites_verify(bytecode.data(), site->dsize, script_build, invasion, &why) : 0u;
        if (verified) cheat_sites |= verified;
        else SetDetail(out->invasion, sizeof(out->invasion), invasion ? why : "no invader join site in this build");
        const unsigned diag = script_build_unx_diag(script_build);
        const unsigned observed = diag ? script_sites_verify(bytecode.data(), site->dsize, script_build, diag, &why) : 0u;
        if (observed) cheat_sites |= observed;
        else if (diag) unx_diag = std::string("; UNX mission observers off: ") + why;
    }
    if (wanted & ALN_SCRIPT_HOSTING) {
        const unsigned hosting = script_build_hosting(script_build);
        const unsigned verified = hosting ? script_sites_verify(bytecode.data(), site->dsize, script_build, hosting, &why) : 0u;
        if (verified) cheat_sites |= verified;
        else SetDetail(out->hosting, sizeof(out->hosting), hosting ? why : "no hosting site in this build");
    }
    if (wanted & ALN_SCRIPT_AIM) {
        const unsigned aim = script_build_aim(script_build);
        if (aim) cheat_sites |= script_sites_verify(bytecode.data(), site->dsize, script_build, aim, &why);
    }
    if (wanted & ALN_SCRIPT_MISSION)
        cheat_sites |= script_sites_verify(bytecode.data(), site->dsize, script_build, script_build_mission(script_build), &why);
    if (wanted & ALN_SCRIPT_ULTRAWIDE) {
        if (ultrawide_script_patch(bytecode.data(), site->dsize, build_key, &why)) applied |= ALN_SCRIPT_ULTRAWIDE;
        else SetDetail(out->ultrawide, sizeof(out->ultrawide), why);
    }
    if (wanted & ALN_SCRIPT_STORE_SHORTCUT) {
        const int removed = store_shortcut_script_patch(bytecode.data(), site->dsize, build_key, &why);
        if (removed == STORE_SHORTCUT_REMOVED) applied |= ALN_SCRIPT_STORE_SHORTCUT;
        if (removed == STORE_SHORTCUT_ABSENT) SetDetail(out->store_shortcut, sizeof(out->store_shortcut), "none in this build");
        if (removed == STORE_SHORTCUT_FAILED) SetDetail(out->store_shortcut, sizeof(out->store_shortcut), std::string("kept: ") + why);
    }
    if (wanted & ALN_SCRIPT_UNX_ASSIGNMENTS) {
        if (unx_assignments_script_patch(bytecode.data(), site->dsize, build_key, &why)) applied |= ALN_SCRIPT_UNX_ASSIGNMENTS;
        else SetDetail(out->unx_assignments, sizeof(out->unx_assignments), why);
    }
    if (wanted & ALN_SCRIPT_EXIT_GAME) {
        const size_t patched = exit_game_script_patch(bytecode.data(), bytecode.size(), site, &why);
        if (patched) size = patched, applied |= ALN_SCRIPT_EXIT_GAME;
        else SetDetail(out->exit_game, sizeof(out->exit_game), why);
    }
    if (wanted & ALN_SCRIPT_ONLINE_STATUS) {
        const size_t patched = online_status_script_patch(bytecode.data(), size, bytecode.size(), &why);
        if (patched) size = patched, applied |= ALN_SCRIPT_ONLINE_STATUS;
        else SetDetail(out->online_status, sizeof(out->online_status), why);
    }
    if (wanted & ALN_SCRIPT_ROOM_LEAVE) {
        const size_t patched = room_leave_script_patch(bytecode.data(), size, bytecode.size(), &why);
        if (patched) size = patched, applied |= ALN_SCRIPT_ROOM_LEAVE;
        else SetDetail(out->room_leave, sizeof(out->room_leave), why);
    }
    if (wanted & ALN_SCRIPT_STALE_MISSIONS) {
        const size_t patched = stale_missions_script_patch(bytecode.data(), size, bytecode.size(), &why);
        if (patched) size = patched, applied |= ALN_SCRIPT_STALE_MISSIONS;
        else SetDetail(out->stale_missions, sizeof(out->stale_missions), why);
    }
    if (wanted & ALN_SCRIPT_LEAGUE_ROW) {
        const size_t patched = league_row_script_patch(bytecode.data(), size, bytecode.size(), build_key, &why);
        if (patched) size = patched, applied |= ALN_SCRIPT_LEAGUE_ROW;
        else SetDetail(out->league_row, sizeof(out->league_row), why);
    }
    const auto complete = [&](int flag, ParityGroup group, char (&detail)[160], const char *done) {
        if (!(wanted & flag)) return;
        size_t edits = 0;
        build_parity_script_edits(build_key, group, &edits);
        const size_t patched = build_parity_script_patch(bytecode.data(), size, bytecode.size(), build_key, group, &why);
        if (patched) size = patched, applied |= flag;
        SetDetail(detail, sizeof(detail), !patched ? why : edits ? done : "this build has them itself");
    };
    complete(ALN_SCRIPT_LEAGUES, PARITY_LEAGUES, out->leagues, "switched on in this build");
    complete(ALN_SCRIPT_OFFICIAL_FIXES, PARITY_OFFICIAL_FIXES, out->official_fixes, build_parity_wants(build_key, PARITY_DIFFICULTIES) ? "values and checks of the later updates" : "XP of heroes from the older builds");
    complete(ALN_SCRIPT_DIFFICULTIES, PARITY_DIFFICULTIES, out->difficulties, "six, unlocked as in 1.06");
    complete(ALN_SCRIPT_STATUS, PARITY_STATUS, out->status, "kills, shots and accuracy, as in the later updates");
    const size_t before_squads = size;
    complete(ALN_SCRIPT_SQUADS, PARITY_SQUADS, out->squads, "made on the BATTLES screen without a mission");
    if (wanted & ALN_SCRIPT_UNX_EVENT) {
        if (unx_assignments_event_patch(bytecode.data(), site->dsize, build_key, &why)) applied |= ALN_SCRIPT_UNX_EVENT;
        else SetDetail(out->unx_event, sizeof(out->unx_event), why);
    }
    if (cheat_sites) {
        const unsigned trapped = script_sites_apply(bytecode.data(), size, script_build, cheat_sites);
        out->cheat_mask = trapped & ~(SCRIPT_INVASION_BIT | SCRIPT_HOSTING_BIT | SCRIPT_UNX_DIAG_BIT | SCRIPT_AIM_BIT | SCRIPT_MISSION_BIT);
        if (trapped & SCRIPT_AIM_BIT) applied |= ALN_SCRIPT_AIM;
        if (trapped & SCRIPT_MISSION_BIT) applied |= ALN_SCRIPT_MISSION;
        if (out->cheat_mask) applied |= ALN_SCRIPT_CHEATS;
        else if (wanted & ALN_SCRIPT_CHEATS) SetDetail(out->cheats, sizeof(out->cheats), "a site changed after the other script patches");
        if (trapped & SCRIPT_INVASION_BIT) {
            applied |= ALN_SCRIPT_INVASION;
            unsigned late = 0;
            const unsigned sites = script_traps_of(SCRIPT_INVASION_BIT, &late);
            if ((cheat_sites & SCRIPT_UNX_DIAG_BIT) && !(trapped & SCRIPT_UNX_DIAG_BIT))
                unx_diag = "; UNX mission observers off: a site changed after the other script patches";
            SetDetail(out->invasion, sizeof(out->invasion),
                      "the game's invader join is trapped (" + std::to_string(sites) + " verified sites, " +
                          std::to_string(late) + " written after the loader)" + unx_diag);
        } else if (cheat_sites & SCRIPT_INVASION_BIT) {
            SetDetail(out->invasion, sizeof(out->invasion), "the site changed after the other script patches");
        }
        if (trapped & SCRIPT_HOSTING_BIT) {
            applied |= ALN_SCRIPT_HOSTING;
            const bool own_squads = size == before_squads || script_squad_sites_add(bytecode.data(), size, script_build, before_squads);
            SetDetail(out->hosting, sizeof(out->hosting), std::string("the mission screen's saved options are trapped") +
                                                              (own_squads ? "" : "; squads made on the BATTLES screen follow the game's own"));
        } else if (cheat_sites & SCRIPT_HOSTING_BIT) {
            SetDetail(out->hosting, sizeof(out->hosting), "the site changed after the other script patches");
        }
    }
    if (!applied) return;
    bytecode.resize(size);

    Storage storage;
    const uint64_t capacity = static_cast<uint64_t>(site->units) * kUnit - EXIT_GAME_BLOCK_HEADER;
    if (!Deflate(bytecode, storage.payload)) return fail("the patched bytecode does not deflate");
    if (storage.payload.size() > capacity) {
        if (!script_copies_share(bytecode.data(), size, build_key, &why)) return fail(why);
        if (!Deflate(bytecode, storage.payload)) return fail("the patched bytecode does not deflate");
    }
    if (storage.payload.size() > capacity) return fail("the patched bytecode does not fit its block");
    storage.zsize = static_cast<uint32_t>(storage.payload.size());
    storage.dsize = static_cast<uint32_t>(size);
    g_storage = std::move(storage);

    const RuntimeFilePatch patches[] = {
        {site->block + 4, 4, &g_storage.zsize},
        {site->block + 8, 4, &g_storage.dsize},
        {site->block + EXIT_GAME_BLOCK_HEADER, g_storage.zsize, g_storage.payload.data()},
    };
    if (runtime_file_overlay("/app0/stream.dat", stream_size, patches, sizeof(patches) / sizeof(*patches)) != 0)
        return fail("the file overlay was refused");
    out->applied = applied;
    const auto elapsed =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
    if (applied & ALN_SCRIPT_EXIT_GAME)
        SetDetail(out->exit_game, sizeof(out->exit_game),
                  "Options and Select Campaign rows added (" + std::to_string(g_storage.zsize) + " of " +
                      std::to_string(capacity) + " bytes, " + std::to_string(elapsed) + " ms)");
    if (applied & ALN_SCRIPT_ONLINE_STATUS)
        SetDetail(out->online_status, sizeof(out->online_status), "the network status box shows Alienation PC's online state");
    if (applied & ALN_SCRIPT_CHEATS)
        SetDetail(out->cheats, sizeof(out->cheats), "player script sites verified and trapped");
    if (applied & ALN_SCRIPT_STORE_SHORTCUT)
        SetDetail(out->store_shortcut, sizeof(out->store_shortcut), "removed");
    if (applied & ALN_SCRIPT_UNX_ASSIGNMENTS)
        SetDetail(out->unx_assignments, sizeof(out->unx_assignments), "the world level checks of the Assignments tab, its request, its entry and the bountiesUpdated event are lowered");
    if (applied & ALN_SCRIPT_UNX_EVENT)
        SetDetail(out->unx_event, sizeof(out->unx_event), "the bountiesUpdated event reaches the Data machine");
    if (applied & ALN_SCRIPT_ROOM_LEAVE)
        SetDetail(out->room_leave, sizeof(out->room_leave), "a squad host republishes its squad's description when a member leaves");
    if (applied & ALN_SCRIPT_STALE_MISSIONS)
        SetDetail(out->stale_missions, sizeof(out->stale_missions), "a lost server connection takes its listed missions with it");
    if (applied & ALN_SCRIPT_LEAGUE_ROW)
        SetDetail(out->league_row, sizeof(out->league_row), "the XP of a row keeps to its place, also while it counts up");
    if (applied & ALN_SCRIPT_ULTRAWIDE) SetDetail(out->ultrawide, sizeof(out->ultrawide), "videos and world maps keep the retail Background box; pause covers span the frame");
}
