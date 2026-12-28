# Copies of the league score sources with every change behind a switch (switches.cmake), written to the build folder.
#   cmake -DSOURCE_DIR=... -DOUTPUT_DIR=... -P bugreports07_mutants.cmake
cmake_minimum_required(VERSION 3.20)
include(${CMAKE_CURRENT_LIST_DIR}/switches.cmake)

if(KIND STREQUAL "launcher")
    switched_source(launcher/rankings_page.cpp)
    switched(width-of-the-xp
        "SetupColumns({columns.rank, 0.0f, columns.score, columns.status});"
        "SetupColumns({columns.rank, 0.0f, ::MutatedColumn(columns.score, std::round(84.0f * s)), columns.status});")
    switched(launcher-always-side-by-side
        "&& name_w >= 90.0f * s"
        "&& (name_w >= 90.0f * s || ::MutantOn(\"launcher-always-side-by-side\"))")
    switched(launcher-names-not-cut
        "ImGui::PushFont(mine_row || medal != Medal::kNone ? ui.fonts().semibold : nullptr, 0.0f);
            const std::string shown = FitText(full, std::max(available, 24.0f * s));"
        "ImGui::PushFont(mine_row || medal != Medal::kNone ? ui.fonts().semibold : nullptr, 0.0f);
            const std::string shown = ::MutantOn(\"launcher-names-not-cut\") ? full : FitText(full, std::max(available, 24.0f * s));")
    switched(launcher-cards-not-fitted
        "value_w > room ? std::floor("
        "value_w > room && !::MutantOn(\"launcher-cards-not-fitted\") ? std::floor(")
    set(SWITCHED "float MutatedColumn(float width, float least);\n${SWITCHED}")
    write_switched(${OUTPUT_DIR}/rankings_page.cpp)
    return()
endif()

switched_source(src/unx/league_score.cpp)
switched(text-of-a-score
    "Json(std::to_string(score.xp))"
    "Json(::MutatedText(score.xp))")
switched(small-scores-as-text
    "score.xp > kScriptMost ? Json("
    "(score.xp > kScriptMost || ::MutantOn(\"small-scores-as-text\")) ? Json(")
switched(words-stay-in-the-row
    "if (name == kHigh || name == kLow) continue;"
    "if ((name == kHigh || name == kLow) && !::MutantOn(\"words-stay-in-the-row\")) continue;")
switched(a-zone-left-out
    "if (!group[zone].is_array()) continue;"
    "if (!group[zone].is_array() || (zone == kZones[2] && ::MutantOn(\"a-zone-left-out\"))) continue;")
switched(ended-rounds-left-out
    "if (league[\"concluded\"].is_array()) {"
    "if (league[\"concluded\"].is_array() && !::MutantOn(\"ended-rounds-left-out\")) {")
switched(words-of-another-score
    "if (shown != (sum < kScriptMost ? sum : kScriptMost)) return"
    "if (shown != (sum < kScriptMost ? sum : kScriptMost) && !::MutantOn(\"words-of-another-score\")) return")
switched(high-word-unlimited
    "!WholeIn(member[kHigh], kLeagueMost >> 32)"
    "!WholeIn(member[kHigh], ::MutantOn(\"high-word-unlimited\") ? INT64_MAX : kLeagueMost >> 32)")
switched(one-word-is-enough
    "!member.has(kHigh) && !member.has(kLow)"
    "(!member.has(kHigh) && !member.has(kLow)) || (!(member.has(kHigh) && member.has(kLow)) && ::MutantOn(\"one-word-is-enough\"))")
switched(low-word-signed
    "member[kHigh].as_int() << 32 | member[kLow].as_int();"
    "member[kHigh].as_int() * (int64_t{1} << 32) + (::MutantOn(\"low-word-signed\") ? int32_t(member[kLow].as_int()) : member[kLow].as_int());")
switched(cap-called-exact
    "const bool capped = shown == kScriptMost || shown == UINT32_MAX;"
    "const bool capped = (shown == kScriptMost || shown == UINT32_MAX) && !::MutantOn(\"cap-called-exact\");")
switched(mission-answer-left-out
    "req == \"submitMissionEndStats\";"
    "(req == \"submitMissionEndStats\" && !::MutantOn(\"mission-answer-left-out\"));")
set(SWITCHED "#include <cstdint>\n#include <string>\nstd::string MutatedText(int64_t xp);\n${SWITCHED}")
write_switched(${OUTPUT_DIR}/league_score.cpp)

switched_source(src/unx/unx_router.cpp)
switched(numbers-only
    "answers_with_league(req) ? league_for_scripts(body) : body"
    "answers_with_league(req) && !::MutantOn(\"numbers-only\") ? league_for_scripts(body) : body")
write_switched(${OUTPUT_DIR}/unx_router.cpp)

switched_source(launcher/league_row_script.c)
switched(counted-xp-not-fitted
    "    fit_counting_text(&w, b->count);"
    "    if (!::MutantOn(\"counted-xp-not-fitted\")) fit_counting_text(&w, b->count);")
switched(names-not-fitted
    "        fit_new_box(&w, b->new_name, 0);"
    "        if (!::MutantOn(\"names-not-fitted\")) fit_new_box(&w, b->new_name, 0);")
switched(new-rows-not-fitted
    "        fit_new_box(&w, b->new_score, 1);"
    "        if (!::MutantOn(\"new-rows-not-fitted\")) fit_new_box(&w, b->new_score, 1);")
switched(room-of-an-xp
    "const float width = LEAGUE_ROW_XP_WIDTH;"
    "const float width = ::MutatedRoom(LEAGUE_ROW_XP_WIDTH);")
switched(size-a-text-starts-at
    "    return w.size;"
    "    ::MutatedStart(sdat + b->code_base + b->fit + 23);\n    return w.size;")
switched(every-build-is-1-06
    "    return NULL;"
    "    return ::MutantOn(\"every-build-is-1-06\") ? &kBuilds[1] : NULL;")
switched(other-code-patched
    "hex_value(hex[1]))) return 0;"
    "hex_value(hex[1]))) return ::MutantOn(\"other-code-patched\");")
switched(room-not-checked
    "if (capacity < size || capacity - size < EXTRA) return"
    "if ((capacity < size || capacity - size < EXTRA) && !::MutantOn(\"room-not-checked\")) return")
set(SWITCHED "#include <cstdint>\nfloat MutatedRoom(float room);\nvoid MutatedStart(uint8_t* scale);\n${SWITCHED}")
write_switched(${OUTPUT_DIR}/league_row_script.cpp)
