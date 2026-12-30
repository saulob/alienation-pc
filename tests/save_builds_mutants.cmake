# Switched copies for the counter-proofs of the save compatibility suite, written to the build folder.
#   cmake -DSOURCE_DIR=... -DOUTPUT_DIR=... -P save_builds_mutants.cmake
cmake_minimum_required(VERSION 3.20)
include(${CMAKE_CURRENT_LIST_DIR}/switches.cmake)

switched_source(src/unx/save_heroes.cpp)
switched(older-state-not-kept
    "            hero.old_state = *state;\n            continue;"
    "            if (!(::MutantOn(\"older-state-not-kept\"))) hero.old_state = *state;\n            continue;")
switched(older-build-gets-newer-slots
    "if (reader <= kOldSlotVersion) return hero.old_state ? &*hero.old_state : nullptr;"
    "if (reader <= kOldSlotVersion && ::MutantOn(\"older-build-gets-newer-slots\")) return hero.new_state ? &*hero.new_state : nullptr;\n    if (reader <= kOldSlotVersion) return hero.old_state ? &*hero.old_state : nullptr;")
switched(written-over-is-a-deletion
    "if (shown.index < int(now.size()) && now[size_t(shown.index)]) continue;"
    "if (shown.index < int(now.size()) && now[size_t(shown.index)] && !::MutantOn(\"written-over-is-a-deletion\")) continue;")
switched(deleted-comes-back
    "h.new_state.reset(), h.gone_in_new = h.old_state.has_value();"
    "h.new_state.reset(), h.gone_in_new = h.old_state.has_value() && !::MutantOn(\"deleted-comes-back\");")
switched(hardcore-death-undone
    "const bool hardcore = (h.old_state"
    "const bool hardcore = ::MutantOn(\"hardcore-death-undone\") ? false : (h.old_state")
switched(older-progress-hides-newer
    "hero.new_state->xp == hero.common_xp &&"
    "(hero.new_state->xp == hero.common_xp || ::MutantOn(\"older-progress-hides-newer\")) &&"
)
switched(spent-points-forgotten
    "hero.new_state->progress == hero.first_new_progress) {"
    "(hero.new_state->progress == hero.first_new_progress || ::MutantOn(\"spent-points-forgotten\"))) {")
switched(slots-shared-by-two
    "s->index < int(view.size()) && !view[size_t(s->index)]) view"
    "s->index < int(view.size()) && (!view[size_t(s->index)] || ::MutantOn(\"slots-shared-by-two\"))) view")
switched(played-slot-lost
    "int next = at([&](const State* s) { return s && s->id == played; });"
    "int next = ::MutantOn(\"played-slot-lost\") ? int(view.size()) : at([&](const State* s) { return s && s->id == played; });")
switched(checksum-not-made-again
    "    Put32(file, 4, CrcFrom(file, 8, file.size()));"
    "    if (!::MutantOn(\"checksum-not-made-again\")) Put32(file, 4, CrcFrom(file, 8, file.size()));")
switched(damaged-file-trusted
    "Get32(b, 8) != CrcFrom(b, 12, b.size())) return HeroesError::Unreadable;"
    "(Get32(b, 8) != CrcFrom(b, 12, b.size()) && !::MutantOn(\"damaged-file-trusted\"))) return HeroesError::Unreadable;")
switched(hidden-state-not-in-the-fingerprint
    "else known->fingerprint = older + newer;"
    "else if (!::MutantOn(\"hidden-state-not-in-the-fingerprint\")) known->fingerprint = older + newer;")
switched(hero-level-in-one-byte
    "    const size_t after = file.size();"
    "    for (size_t i = kHeader; ::MutantOn(\"hero-level-in-one-byte\") && i + 9 <= file.size(); ++i)\n        if (Get32(file, i) == 0xfa951185) file[i + 6] = file[i + 7] = 0;\n    const size_t after = file.size();")
switched(levels-not-given-back
    "            if (kept == heroes.won.end()) continue;"
    "            if (kept == heroes.won.end() || ::MutantOn(\"levels-not-given-back\")) continue;")
switched(levels-start-the-bridge
    "const bool one_build = !out.heroes_damaged"
    "const bool one_build = !(::MutantOn(\"levels-start-the-bridge\") && !heroes.won.empty()) && !out.heroes_damaged")
switched(levels-of-the-deleted-kept
    "return !heroes.by_id.contains(won.first)"
    "return !::MutantOn(\"levels-of-the-deleted-kept\") && !heroes.by_id.contains(won.first)")
switched(levels-in-a-new-world
    "|| progress->world != kept->second.world) {"
    "|| (progress->world != kept->second.world && !::MutantOn(\"levels-in-a-new-world\"))) {")
switched(levels-in-another-campaign
    "AddBytes(place, fields[field]);"
    "if (field == kId || !::MutantOn(\"levels-in-another-campaign\")) AddBytes(place, fields[field]);")
switched(levels-of-a-mission-not-won
    "(kept->second.completed && !m.completed)) continue;"
    "(kept->second.completed && !m.completed && !::MutantOn(\"levels-of-a-mission-not-won\"))) continue;")
switched(levels-of-a-later-state
    "if (state->xp < kept->second.xp ||"
    "if ((state->xp < kept->second.xp && !::MutantOn(\"levels-of-a-later-state\")) ||")
switched(levels-written-over-the-save
    "if (std::none_of(progress->missions.begin(), progress->missions.end(), says)) {"
    "if (std::none_of(progress->missions.begin(), progress->missions.end(), says) || (::MutantOn(\"levels-written-over-the-save\") && heroes.won.contains(state->id))) {")
switched(levels-over-the-limit
    "if (c.file_size <= kGameFile && bytes + with"
    "if (!::MutantOn(\"levels-over-the-limit\") && c.file_size <= kGameFile && bytes + with")
switched(unknown-slot-written-over
    "return i >= 0 && i < int(now.size()) && !now[size_t(i)]"
    "return !::MutantOn(\"unknown-slot-written-over\") && i >= 0 && i < int(now.size()) && !now[size_t(i)]")
switched(unknown-slot-is-a-deletion
    "if (shown.index < int(slots.size()) && !now"
    "if (!::MutantOn(\"unknown-slot-is-a-deletion\") && shown.index < int(slots.size()) && !now")
switched(big-character-hides-the-rest
    "bytes + s->slot.size() > kGameFile) {"
    "(::MutantOn(\"big-character-hides-the-rest\") ? bytes += s->slot.size() : bytes + s->slot.size()) > kGameFile) {")
switched(opening-counts-as-a-change
    "    if (reader) {"
    "    if (reader && !::MutantOn(\"opening-counts-as-a-change\")) {")
switched(extra-data-accepted
    "return r.ok && r.pos == b.size() ? HeroesError::None"
    "return r.ok && (r.pos == b.size() || ::MutantOn(\"extra-data-accepted\")) ? HeroesError::None")
switched(levels-of-any-length
    "if (!IsValue(mission.levels)) r.ok = false;"
    "if (!IsValue(mission.levels) && !::MutantOn(\"levels-of-any-length\")) r.ok = false;")
switched(any-place-accepted
    "if (!s || index > UINT16_MAX) r.ok = false;"
    "if (!s || (index > UINT16_MAX && !::MutantOn(\"any-place-accepted\"))) r.ok = false;")
write_switched(${OUTPUT_DIR}/save_heroes.cpp)

switched_source(src/runtime_save_builds.cpp)
switched(unreadable-save-not-kept
    "        if (!KeepUnreadable(dir, \"savedata.dat\""
    "        if (!::MutantOn(\"unreadable-save-not-kept\") && !KeepUnreadable(dir, \"savedata.dat\"")
switched(damaged-characters-not-kept
    "        if (!KeepUnreadable(dir, aln::unx::kHeroesFile"
    "        if (!::MutantOn(\"damaged-characters-not-kept\") && !KeepUnreadable(dir, aln::unx::kHeroesFile")
switched(characters-lost-with-the-save
    "const Bytes later = aln::unx::forget_shown(heroes);"
    "const Bytes later = ::MutantOn(\"characters-lost-with-the-save\") ? heroes : aln::unx::forget_shown(heroes);")
switched(newer-port-written-over
    "    if (made.error == HeroesError::NewerPort) {"
    "    if (made.error == HeroesError::NewerPort && ::MutantOn(\"newer-port-written-over\")) return 0;\n    if (made.error == HeroesError::NewerPort) {")
switched(rest-form-skipped
    "    const bool opening = step != RUNTIME_SAVE_REST;"
    "    const bool opening = step != RUNTIME_SAVE_REST;\n    if (!opening && ::MutantOn(\"rest-form-skipped\")) return 0;")
switched(failed-write-ignored
    "    if (made.heroes_changed && !Write(beside, made.heroes)) return -1;"
    "    if (made.heroes_changed && !Write(beside, made.heroes)) return ::MutantOn(\"failed-write-ignored\") ? 0 : -1;")
write_switched(${OUTPUT_DIR}/runtime_save_builds.cpp)

switched_source(src/unx/whole_file.h)
switched(only-the-first-damage-kept
    "ReadWhole(part.empty() ? copy : copy / part) == damaged) return true;"
    "(ReadWhole(part.empty() ? copy : copy / part) == damaged || ::MutantOn(\"only-the-first-damage-kept\"))) return true;")
switched(same-damage-kept-twice
    "std::filesystem::exists(part.empty() ? copy : copy / part, ec) &&"
    "!::MutantOn(\"same-damage-kept-twice\") && std::filesystem::exists(part.empty() ? copy : copy / part, ec) &&")
switched(copies-without-end
    "i + kKeptCopies <= copies.size() + 1;"
    "i + kKeptCopies <= copies.size() + 1 && !::MutantOn(\"copies-without-end\");")
switched(first-copy-goes
    "std::filesystem::remove_all(copies[i].second, ec);"
    "std::filesystem::remove_all(copies[::MutantOn(\"first-copy-goes\") ? 0 : i].second, ec);")
switched(folder-of-the-player-goes
    "return !IsOwnCopy(copy.second, part, own); });"
    "return !IsOwnCopy(copy.second, part, own) && !::MutantOn(\"folder-of-the-player-goes\"); });")
switched(replaced-without-a-copy
    "        std::filesystem::remove_all(temp, ec);\n        return false;"
    "        std::filesystem::remove_all(temp, ec);\n        return ::MutantOn(\"replaced-without-a-copy\");")
switched(unreadable-is-absent
    "if (ec || !StepWorks(\"read\", file)) return std::nullopt;"
    "if ((ec || !StepWorks(\"read\", file)) && ::MutantOn(\"unreadable-is-absent\")) return std::vector<uint8_t>{};\n    if (ec || !StepWorks(\"read\", file)) return std::nullopt;")
write_switched(${OUTPUT_DIR}/unx/whole_file.h)
