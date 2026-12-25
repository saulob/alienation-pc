#!/usr/bin/env bash
# Syntax-only compile of the launcher sources that both platforms share, with the build's warning flags, then the launcher
# renderer and startup suites compiled and run: no CMake, no window, no SDL, no Vulkan. It works on any Linux with g++ or
# clang++ (CXX names another compiler).
# Usage: tools/test-linux-launcher.sh [repository root]
set -u
[[ -z ${UB_RUN_ID:-} && -x /opt/ubuntu-build/bin/ub-run ]] && exec /opt/ubuntu-build/bin/ub-run --project aln --config test -- bash "$0" "$@"
root="${1:-$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)}"
cd "$root" || exit 2
source "$root/tools/_linux_env.sh"
require_ub_run || exit 1
source "$root/tools/_test_temp.sh"
cxx=${CXX:-$(command -v g++ || command -v clang++)}
[[ -n $cxx ]] || { echo 'ERROR: neither g++ nor clang++ was found' >&2; exit 1; }

flags=(-std=c++20 -fsyntax-only -Wall -Wextra -Ilauncher -Isrc -Igpu/shim -Ithird_party/trg-launcher/include)
failed=0
for unit in launcher/header_art.cpp launcher/page_icons.cpp launcher/incident_report.cpp launcher/log_scrubber.cpp launcher/report_history.cpp; do
    output="$("$cxx" "${flags[@]}" "$unit" 2>&1)" || failed=1
    [[ $output == *"warning:"* ]] && failed=1
    [[ -n $output ]] && printf '%s\n' "$output"
done
for header in trg/layout.h trg/page_navigation.h frame_pacer.h launcher_renderer.h graphics_cards.h startup_timing.h aln_vulkan_probe.h; do
    output="$(printf '#include <%s>\n' "$header" | "$cxx" "${flags[@]}" -x c++ - 2>&1)" || failed=1
    [[ $output == *"warning:"* ]] && failed=1
    [[ -n $output ]] && printf '%s\n' "$output"
done
echo "LINUX-LAUNCHER|syntax|$([ "$failed" = 0 ] && echo PASS || echo FAIL)"

# The renderer order, attempts and fallback, the Vulkan probe and the startup logic are pure: they run here for real.
work=$(new_test_temp_directory "$root" aln-linux-launcher) || exit 2
trap 'remove_owned_test_tree "$root" "$work" || exit 2' EXIT
export TMPDIR=$work TMP=$work TEMP=$work
run_suite() {
    local name=$1 ok=1
    shift
    "$cxx" -std=c++20 -Wall -Wextra -Werror -pthread -Ilauncher -Isrc -Igpu/shim -DALN_SOURCE_DIR="\"$root\"" "$@" -o "$work/$name" \
        > "$work/$name.build" 2>&1 || ok=0
    cat "$work/$name.build"
    if [ "$ok" = 1 ]; then "$work/$name" || ok=0; fi
    echo "LINUX-LAUNCHER|$name|$([ "$ok" = 1 ] && echo PASS || echo FAIL)"
    [ "$ok" = 1 ] || failed=1
}
run_suite renderer tests/launcher_renderer_tests.cpp
run_suite startup tests/launcher_startup_tests.cpp launcher/game_process.cpp
exit "$failed"
