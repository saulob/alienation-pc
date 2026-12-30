# Copies of the build parity patch and of the game start's script patches with every change behind a switch (switches.cmake), written to the build folder.
#   cmake -DSOURCE_DIR=... -DOUTPUT_DIR=... -P build_parity_mutants.cmake
cmake_minimum_required(VERSION 3.20)
include(${CMAKE_CURRENT_LIST_DIR}/switches.cmake)

switched_source(launcher/build_parity_script.c)
switched(changed-edits
    "    const ParityEdit *edits = b->edits[group];"
    "    const ParityEdit *edits = ::MutatedEdits(b->edits[group], b->counts[group]);")
switched(code-not-checked
    "code[at] != hex_byte(hex)) return 0;"
    "code[at] != hex_byte(hex)) return ::MutantOn(\"code-not-checked\");")
switched(every-build-is-1-00
    "    return NULL;
}

const ParityEdit"
    "    return ::MutantOn(\"every-build-is-1-00\") ? &kBuilds[0] : NULL;
}

const ParityEdit")
switched(room-not-checked
    "if (capacity < size || capacity - size < added) return"
    "if ((capacity < size || capacity - size < added) && !::MutantOn(\"room-not-checked\")) return")
switched(group-checked-at-its-start-only
    "        if (!code_is(sdat + b->code_base, (uint32_t)(size - b->code_base), edits[i].at, edits[i].before)) return"
    "        if ((!i || !::MutantOn(\"group-checked-at-its-start-only\")) && !code_is(sdat + b->code_base, (uint32_t)(size - b->code_base), edits[i].at, edits[i].before)) return")
switched(half-applied
    "return *why = edits[i].name, 0;"
    "return *why = edits[i].name, ::MutantOn(\"half-applied\") ? (apply(sdat, size, b->code_base, &edits[0]), size_t{0}) : size_t{0};")
switched(calls-without-their-number
    "        if (!instruction) continue;"
    "        if (!instruction || ::MutantOn(\"calls-without-their-number\")) continue;")
switched(calls-with-the-number-beside
    "return (uint8_t)(FIRST_NUMBERED + i);"
    "return (uint8_t)(FIRST_NUMBERED + i + (::MutantOn(\"calls-with-the-number-beside\") ? 1 : 0));")
set(SWITCHED "#include <cstddef>\n#include \"build_parity_script.h\"\nconst ParityEdit *MutatedEdits(const ParityEdit *edits, size_t count);\n${SWITCHED}")
write_switched(${OUTPUT_DIR}/build_parity_script.cpp)

switched_source(launcher/script_copies.c)
switched(hook-in-a-shared-routine
    "const ScriptCopy copy = kBuilds[b].copies[i];"
    "const ScriptCopy copy = ::MutantOn(\"hook-in-a-shared-routine\") && b == 0 && i == 0 ? ScriptCopy{0x16fb4bu, 0x3748bu, 79u} : kBuilds[b].copies[i];")
switched(shared-without-comparing
    "if (memcmp(code + copy.at, code + copy.same, copy.length)) continue;"
    "if (memcmp(code + copy.at, code + copy.same, copy.length) && !::MutantOn(\"shared-without-comparing\")) continue;")
switched(shared-jump-beside-the-routine
    "(uint8_t)(copy.same >> (8 * (k - 1)));"
    "(uint8_t)((copy.same + (::MutantOn(\"shared-jump-beside-the-routine\") ? 1 : 0)) >> (8 * (k - 1)));")
switched(shared-one-byte-too-long
    "memset(code + copy.at, 0, copy.length);"
    "memset(code + copy.at, 0, copy.length + (::MutantOn(\"shared-one-byte-too-long\") ? 1 : 0));")
switched(copies-of-any-build
    "return *why = \"not a supported build\", 0;"
    "{ if (!::MutantOn(\"copies-of-any-build\")) return *why = \"not a supported build\", 0; b = 0; }")
write_switched(${OUTPUT_DIR}/script_copies.cpp)

switched_source(launcher/league_names.c)
switched(names-with-the-old-size
    "data[8 + i] = (uint8_t)(size >> (8 * i));"
    "if (!::MutantOn(\"names-with-the-old-size\")) data[8 + i] = (uint8_t)(size >> (8 * i));")
switched(names-of-another-build
    "if (strcmp(build, kBlocks[i].build)) continue;"
    "if (strcmp(build, kBlocks[i].build) && !::MutantOn(\"names-of-another-build\")) continue;")
switched(names-one-league-off
    "replace_text(data, size, capacity, kKeys[i], names->text[i]);"
    "replace_text(data, size, capacity, kKeys[::MutantOn(\"names-one-league-off\") ? (i + 1) % ALN_LEAGUE_NAMES : i], names->text[i]);")
switched(the-last-language-keeps-its-numbers
    "for (size_t i = 0; names->text[0] && i < ALN_LEAGUE_NAMES; ++i) {"
    "for (size_t i = names->block == 0x3aecf280u && ::MutantOn(\"the-last-language-keeps-its-numbers\") ? ALN_LEAGUE_NAMES : 0; names->text[0] && i < ALN_LEAGUE_NAMES; ++i) {")
switched(the-text-beside-a-name-is-changed
    "    size = drop_unused(data, size);"
    "    if (names->text[0] && ::MutantOn(\"the-text-beside-a-name-is-changed\")) data[find_text(data, size, kKeys[8]) + strlen(names->text[8]) + 1 + HEAD] ^= 1;
    size = drop_unused(data, size);")
switched(names-without-room
    "capacity < size || capacity - size < length)"
    "((capacity < size || capacity - size < length) && !::MutantOn(\"names-without-room\")))")
switched(sixth-name-without-room
    "capacity < size || capacity - size < HEAD + mark + marked + space + length) return 0;"
    "((capacity < size || capacity - size < HEAD + mark + marked + space + length) && !::MutantOn(\"names-without-room\") && !::MutantOn(\"sixth-name-without-room\"))) return 0;")
switched(sixth-level-without-a-name
    "if (size) size = add_text(data, size, capacity, kLegendKey, \"\", names->legend);"
    "if (size && !::MutantOn(\"sixth-level-without-a-name\")) size = add_text(data, size, capacity, ::MutantOn(\"legend-under-another-key\") ? (const uint8_t *)\"\\1\\2\\3\\4\" : kLegendKey, \"\", names->legend);")
switched(another-name-for-expert
    "kExpertKey, \"\", names->expert);"
    "kExpertKey, \"\", ::MutantOn(\"expert-named-as-a-league\") && names->text[0] ? names->text[6]
        : ::MutantOn(\"difficulty-name-left-empty\") ? \"\"
        : ::MutantOn(\"expert-and-master-swapped\") ? names->master
        : ::MutantOn(\"expert-of-another-language\") && names->block == 0x3c194b40u ? \"EKSPERT\"
        : ::MutantOn(\"expert-right-in-english-only\") && names->block != 0x3c09dfc0u ? names->legend
        : names->expert);")
switched(master-named-as-a-division
    "kMasterKey, \"\", names->master);"
    "kMasterKey, \"\", ::MutantOn(\"master-named-as-a-division\") && names->text[0] ? names->text[16] : names->master);")
switched(professional-left-as-normal
    "if (names->professional) {"
    "if (names->professional && !::MutantOn(\"professional-left-as-normal\")) {")
switched(regional-name-written-over
    "    if (names->professional"
    "    if (!names->text[0] && ::MutantOn(\"regional-name-written-over\")) size = replace_text(data, size, capacity, kKeys[15], names->expert);
    if (names->professional")
switched(name-without-its-end
    "return size + length;"
    "return size + length - (::MutantOn(\"name-without-its-end\") ? 1 : 0);")
switched(core-text-without-its-button
    "{0, 0, 0, (uint8_t)marked};"
    "{0, 0, 0, (uint8_t)(::MutantOn(\"core-text-without-its-button\") ? 0 : marked)};")
switched(squad-text-without-a-word
    "if (size && names->make_squad) size"
    "if (size && names->make_squad && !::MutantOn(\"squad-text-without-a-word\")) size")
write_switched(${OUTPUT_DIR}/league_names.cpp)

switched_source(launcher/ultrawide_layout.cpp)
switched(places-not-compared
    "if (Slice(text, field[i]) != box->from[i]) return false;"
    "if (Slice(text, field[i]) != box->from[i] && !::MutantOn(\"places-not-compared\")) return false;")
switched(one-page-needs-the-other
    "    if ((wanted & ALN_LAYOUT_STATUS) &&"
    "    if (::MutantOn(\"one-page-needs-the-other\") && !lost.empty()) return 0;\n    if ((wanted & ALN_LAYOUT_STATUS) &&")
switched(boxes-not-counted
    "if (boxes != std::size(kDifficultyBoxes)) return false;"
    "if (boxes != std::size(kDifficultyBoxes) && !::MutantOn(\"boxes-not-counted\")) return false;")
switched(counters-over-the-name
    "text.insert(end + 1, kStatusBoxes);"
    "std::string boxes = kStatusBoxes;
    if (::MutantOn(\"counters-over-the-name\")) boxes.replace(boxes.rfind(\"-0.48\"), 5, \"-0.58\");
    text.insert(end + 1, boxes);")
switched(icons-without-a-place
    "write(icon.name, {box->to[0], box->to[1], icon.top, icon.bottom}, box->height);"
    "write(icon.name, {box->to[0], box->to[1], ::MutantOn(\"icons-without-a-place\") ? box->to[2] : icon.top, icon.bottom}, box->height);")
write_switched(${OUTPUT_DIR}/ultrawide_layout.cpp)

switched_source(src/net/online_version.cpp)
switched(protocol-of-a-whole-game
    "(!simulation.corrections && !simulation.levels)) return kOnlineProtocolVersion;"
    "(!simulation.corrections && !simulation.levels)) return kOnlineProtocolVersion;\n    if (::MutantOn(\"protocol-of-a-whole-game\")) return kCompletedBuildProtocolVersion;")
switched(protocol-of-a-released-port
    "    if (!simulation.levels) return kCorrectionsOnlyProtocolVersion;"
    "    if (!simulation.levels) return ::MutantOn(\"protocol-of-a-released-port\") ? kOnlineProtocolVersion : kCorrectionsOnlyProtocolVersion;")
write_switched(${OUTPUT_DIR}/online_version.cpp)

switched_source(launcher/exit_game_stream.cpp)
switched(leagues-left-out-at-start
    "    complete(ALN_SCRIPT_LEAGUES,"
    "    if (!::MutantOn(\"leagues-left-out-at-start\")) complete(ALN_SCRIPT_LEAGUES,")
switched(fixes-left-out-at-start
    "    complete(ALN_SCRIPT_OFFICIAL_FIXES,"
    "    if (!::MutantOn(\"fixes-left-out-at-start\")) complete(ALN_SCRIPT_OFFICIAL_FIXES,")
switched(leagues-without-online-play
    "        if (!(wanted & flag)) return;"
    "        if (!(wanted & flag) && !::MutantOn(\"leagues-without-online-play\")) return;")
switched(status-left-out-at-start
    "    complete(ALN_SCRIPT_STATUS,"
    "    if (!::MutantOn(\"status-left-out-at-start\")) complete(ALN_SCRIPT_STATUS,")
switched(squads-left-out-at-start
    "    complete(ALN_SCRIPT_SQUADS,"
    "    if (!::MutantOn(\"squads-left-out-at-start\")) complete(ALN_SCRIPT_SQUADS,")
switched(squads-without-the-preferences
    "size == before_squads || script_squad_sites_add("
    "size == before_squads || ::MutantOn(\"squads-without-the-preferences\") || script_squad_sites_add(")
switched(difficulties-left-out-at-start
    "    complete(ALN_SCRIPT_DIFFICULTIES,"
    "    if (!::MutantOn(\"difficulties-left-out-at-start\")) complete(ALN_SCRIPT_DIFFICULTIES,")
switched(copies-not-shared
    "    if (storage.payload.size() > capacity) {
        if (!script_copies_share("
    "    if (storage.payload.size() > capacity && !::MutantOn(\"copies-not-shared\")) {
        if (!script_copies_share(")
switched(one-byte-over-the-block
    "    if (storage.payload.size() > capacity) return fail("
    "    if (storage.payload.size() > ::RoomOf(capacity, storage.payload.size()) + (::MutantOn(\"one-byte-over-the-block\") ? 1 : 0)) return fail(")
# Packing the same scripts twice gives the same bytes: the copy asks the test for them first.
change("${SWITCHED}" 1
    "    z_stream stream{};
    if (deflateInit2("
    "    if (::PackedBefore(data, out)) return true;
    z_stream stream{};
    if (deflateInit2(" packed-before SWITCHED)
change("${SWITCHED}" 1
    "    return result == Z_STREAM_END;"
    "    if (result == Z_STREAM_END) ::KeepPacked(data, out);
    return result == Z_STREAM_END;" keep-packed SWITCHED)
set(SWITCHED "#include <cstdint>\n#include <vector>\nuint64_t RoomOf(uint64_t capacity, uint64_t payload);
bool PackedBefore(const std::vector<unsigned char> &data, std::vector<unsigned char> &out);
void KeepPacked(const std::vector<unsigned char> &data, const std::vector<unsigned char> &out);\n${SWITCHED}")
write_switched(${OUTPUT_DIR}/exit_game_stream.cpp)

switched_source(src/departed_player.c)
switched(nobody-leaves
    "if (departed_player_clear(&list, player))"
    "if (departed_player_clear(&list, player) && !::MutantOn(\"nobody-leaves\"))")
switched(everybody-leaves
    "== player) continue;"
    "== player || ::MutantOn(\"everybody-leaves\")) continue;")
switched(owner-is-the-whole-id
    "(0u - id) >> 24"
    "(0u - id) >> (::MutantOn(\"owner-is-the-whole-id\") ? 0 : 24)")
switched(entries-stay-in-place
    "if (kept != at) memcpy("
    "if (kept != at && !::MutantOn(\"entries-stay-in-place\")) memcpy(")
switched(only-one-entry-goes
    "memcpy(&id, at, sizeof(id));"
    "memcpy(&id, at, sizeof(id));
        if (kept != at && ::MutantOn(\"only-one-entry-goes\")) id = 0;")
switched(whole-list-goes
    "offsetof(DepartedList, end)), &list.end,"
    "offsetof(DepartedList, end)), ::MutantOn(\"whole-list-goes\") ? &list.begin : &list.end,")
switched(other-code-is-hooked
    "memcmp(image + from, pieces[i].bytes, pieces[i].length)) return 0;"
    "memcmp(image + from, pieces[i].bytes, pieces[i].length)) return ::MutantOn(\"other-code-is-hooked\");")
write_switched(${OUTPUT_DIR}/departed_player.cpp)

switched_source(src/unx/unx_value.cpp)
switched(level-in-one-byte
    "        Put32(out, uint32_t(v.integer));"
    "        Put32(out, ::MutantOn(\"level-in-one-byte\") ? uint32_t(v.integer) & 0xff : uint32_t(v.integer));")
write_switched(${OUTPUT_DIR}/unx_value.cpp)

switched_source(launcher/balance_tables.cpp)
switched(which-tables
    "        if (build == table.build) tables.push_back(&table);"
    "        if (build == table.build && !(build == \"CUSA04430-1.00\" && ::MutantOn(\"numbers-left-in-KR\")) && !(build == \"CUSA00062-1.00\" && ::MutantOn(\"numbers-left-in-1.00\"))
            && !(table.content == Content::Hazards && ::MutantOn(\"hazards-left-out\"))) tables.push_back(&table);")
switched(first-number-of-the-older-build
    "values.push_back(own[level].value * rule.factor);"
    "values.push_back(own[level].value * (::MutantOn(\"first-number-of-the-older-build\") ? 1 : rule.factor));")
switched(growth-without-an-end
    "values.back() + start * run.by);"
    "::MutantOn(\"growth-without-an-end\") ? values.back() * 1.25 : values.back() + start * run.by);")
switched(number-of-every-owner
    "(rule.owner && name.first != rule.owner)) continue;"
    "(rule.owner && name.first != rule.owner && !::MutantOn(\"number-of-every-owner\"))) continue;")
switched(parts-of-a-point
    "Written(values.at(level), rule.whole)}"
    "Written(values.at(level), rule.whole && !::MutantOn(\"parts-of-a-point\"))}")
switched(size-of-the-released-file
    "out[kFileSizeAt + i] = static_cast<unsigned char>(out.size() >> (8 * i));"
    "if (!::MutantOn(\"size-of-the-released-file\")) out[kFileSizeAt + i] = static_cast<unsigned char>(out.size() >> (8 * i));")
switched(table-not-recognised
    "crc32(0L, compressed.data(), static_cast<uInt>(compressed.size())) != table.crc)"
    "((crc32(0L, compressed.data(), static_cast<uInt>(compressed.size())) ^ ::OtherTable(int(table.content))) != table.crc && !::MutantOn(\"table-not-recognised\")))")
switched(soldiers-of-the-older-build
    "        std::copy(later.begin(), later.end(), file.begin()"
    "        if (!::MutantOn(\"soldiers-of-the-older-build\")) std::copy(later.begin(), later.end(), file.begin()")
switched(room-of-a-table
    "static_cast<size_t>(table.units) * kUnit - kPayload, packed.payload)"
    "::RoomOf(int(table.content), static_cast<size_t>(table.units) * kUnit - kPayload), packed.payload)")
switched(packing-stops
    "    const int result = deflate(&stream, Z_FINISH);"
    "    const int result = ::PackingStops() ? Z_BUF_ERROR : deflate(&stream, Z_FINISH);")
switched(unpacking-stops
    "    if (uncompress(inflated.data(), &size,"
    "    if (::UnpackingStops() || uncompress(inflated.data(), &size,")
switched(one-byte-over-the-room
    "out.size() <= capacity;"
    "out.size() <= capacity + (::MutantOn(\"one-byte-over-the-room\") ? 1 : 0);")
switched(tables-before-the-refused-one
    "    g_packed.clear();\n    if (detail && size)"
    "    if (::MutantOn(\"tables-before-the-refused-one\")) g_packed.pop_back();\n    else g_packed.clear();\n    if (detail && size)")
switched(scripts-without-their-numbers
    "!corrected || aln_balance_install();"
    "!corrected || aln_balance_install() || ::MutantOn(\"scripts-without-their-numbers\");")
switched(battleship-without-a-reward
    "file[at + rooms.size() - 2] = '1';"
    "if (!::MutantOn(\"battleship-without-a-reward\")) file[at + rooms.size() - 2] = '1';")
switched(reward-in-another-ship
    "text.find(\"debug_name = 'Long Mainpath'\");"
    "text.find(::MutantOn(\"reward-in-another-ship\") ? \"debug_name = 'Basic'\" : \"debug_name = 'Long Mainpath'\");")
set(SWITCHED "#include <cstdint>\n#include <cstddef>\nuint32_t OtherTable(int content);\nsize_t RoomOf(int content, size_t room);\nbool PackingStops();\nbool UnpackingStops();\n${SWITCHED}")
write_switched(${OUTPUT_DIR}/balance_tables.cpp)

switched_source(src/loot_rarity.c)
switched(rarity-of-the-third-difficulty
    "    if (group < 0 || kind < 0 || difficulty < FIRST_ADDED) return NULL;"
    "    if (group < 0 || kind < 0 || difficulty < FIRST_ADDED || ::MutantOn(\"rarity-of-the-third-difficulty\")) return NULL;")
switched(rarity-of-the-fourth-for-all
    "[row < ADDED ? row : ADDED - 1];"
    "[::MutantOn(\"rarity-of-the-fourth-for-all\") ? 0 : row < ADDED ? row : ADDED - 1];")
switched(rarity-of-another-kind
    "[kind > 1 ? 1 : kind]"
    "[::MutantOn(\"rarity-of-another-kind\") ? kind == 0 : kind > 1 ? 1 : kind]")
switched(rarity-in-other-code
    "!memcmp(image + from, pieces[i].bytes, pieces[i].length)) continue;"
    "(::MutantOn(\"rarity-in-other-code\") || !memcmp(image + from, pieces[i].bytes, pieces[i].length))) continue;")
write_switched(${OUTPUT_DIR}/loot_rarity.cpp)
