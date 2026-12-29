# A copy of the installer of the game's texts with every change behind a switch (switches.cmake), written to the build folder.
#   cmake -DSOURCE_DIR=... -DOUTPUT_DIR=... -P text_languages_mutants.cmake
cmake_minimum_required(VERSION 3.20)
include(${CMAKE_CURRENT_LIST_DIR}/switches.cmake)

switched_source(launcher/text_fix_stream.cpp)
switched(packing-fails-on-request
    "        if (deflateInit2("
    "        if (::PackingFails() || deflateInit2(")
switched(one-language-stops-all
    "            Leave(left, why, i);
"
    "            Leave(left, why, i);
            if (::MutantOn(\"one-language-stops-all\")) return Fail(detail, detail_size, Describe(left));
            static const uint32_t half[2] = {1, 1};
            if (::MutantOn(\"failed-language-half-written\")) patches.push_back({blocks[i].block + 4, 8, half});
")
switched(left-out-in-silence
    "    for (const Left &entry : left) text +="
    "    if (::MutantOn(\"left-out-in-silence\")) return text;
    for (const Left &entry : left) text +=")
switched(some-called-complete
    "*complete = left.empty();"
    "*complete = left.empty() || ::MutantOn(\"some-called-complete\");")
switched(none-changed-is-fine
    "    if (!changed) return"
    "    if (!changed && !::MutantOn(\"none-changed-is-fine\")) return")
switched(one-byte-too-many
    "out.size() <= capacity)"
    "out.size() <= capacity + (::MutantOn(\"one-byte-too-many\") ? 1 : 0))")
switched(identity-not-compared
    "crc32(0L, compressed.data(), static_cast<uInt>(compressed.size())) != fix.crc)"
    "(crc32(0L, compressed.data(), static_cast<uInt>(compressed.size())) != fix.crc && !::MutantOn(\"identity-not-compared\")))")
switched(block-not-compared
    "    if (header[0] != id"
    "    if (header[5] != kLocalizationType && ::MutantOn(\"block-not-compared\")) header[5] = kLocalizationType;
    if (header[0] != id")
switched(other-texts-written
    "if (!Change(text, fix)) return"
    "if (!Change(text, fix) && !::MutantOn(\"other-texts-written\")) return")
switched(earlier-texts-dropped
    "    const size_t kept = served.size();"
    "    for (Storage &earlier : served)
        if (::MutantOn(\"earlier-texts-dropped\")) std::ranges::fill(earlier.payload, 0);
    const size_t kept = served.size();")
switched(refusal-not-noticed
    "patches.data(), patches.size()) != 0) {"
    "patches.data(), patches.size()) != 0 && !::MutantOn(\"refusal-not-noticed\")) {")
set(SWITCHED "bool PackingFails();\n${SWITCHED}")
write_switched(${OUTPUT_DIR}/text_fix_stream.cpp)
