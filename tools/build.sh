#!/usr/bin/env bash
# Builds alienation on Linux x86_64 incrementally (Clang, CMake + Ninja): the Linux counterpart of tools/build.ps1.
# RelWithDebInfo is the development and test configuration; the official packagers build Release.
#
#   tools/build.sh            build build/cmake/linux/bin/alienation (RelWithDebInfo)
#   tools/build.sh --config Release   build build/cmake/linux-release/bin/alienation
#   tools/build.sh --clean    delete the selected build directory first
#   tools/build.sh --test     also build and run the portable focused tests (the Linux counterpart of tools/test.ps1)
#   tools/build.sh --target T build only the target T, again for more, and not the loader (tools/test-linux-targets.sh)
#   tools/build.sh --no-fetch stop when a dependency of gpu/deps.txt is missing or outdated instead of fetching it
#   tools/build.sh --jobs N   at most N build workers (ninja -j N); default: ninja's own choice
#   tools/build.sh --run [args...]   start the loader that was just built (arguments after --run go to it)
#
# Missing tools or libraries are listed; UbuntuBuild has them, packaging/linux/ci-deps.sh installs them on another Ubuntu
# 20.04 (the release baseline).
# Every run writes one new log (never overwritten, kept when the build fails): build/logs/build/build_NNN.log, or with
# --run the session log build/logs/alienation_NNN.log, which holds the [build] section and then the game's [run] lines.
set -euo pipefail
[[ -z ${UB_RUN_ID:-} && -x /opt/ubuntu-build/bin/ub-run ]] && exec /opt/ubuntu-build/bin/ub-run --project aln --config test -- bash "$0" "$@"
root=$(cd -- "$(dirname -- "$0")/.." && pwd)
. "$root/tools/_linux_env.sh"
require_ub_run
config=RelWithDebInfo
clean=0 test=0 run=0 fetch=1 jobs=() only=()
loader_args=()
while (($#)); do
    case $1 in
        --config) config=${2:?--config needs RelWithDebInfo or Release}; shift ;;
        --clean) clean=1 ;;
        --test) test=1 ;;
        --target) only+=("${2:?--target needs a name}"); shift ;;
        --no-fetch) fetch=0 ;;
        --jobs) [[ ${2:-} =~ ^[1-9][0-9]*$ ]] || { echo '--jobs needs a positive number' >&2; exit 2; }; jobs=(-j "$2"); shift ;;
        --run) run=1; shift; loader_args=("$@"); break ;;
        -h|--help) sed -n '2,17p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "Unknown option: $1" >&2; exit 2 ;;
    esac
    shift
done
step() { printf '\n==> %s\n' "$*"; }
die() { echo "ERROR: $*" >&2; exit 1; }
if ((${#only[@]} && (test || run))); then echo '--target builds only what it names: not with --test or --run' >&2; exit 2; fi

case $config in
    RelWithDebInfo) build_dir=$root/build/cmake/linux ;;
    Release) build_dir=$root/build/cmake/linux-release ;;
    *) die "Unknown configuration: $config" ;;
esac

[[ $(uname -s) == Linux && $(uname -m) == x86_64 ]] || die 'This script builds for Linux x86_64 only (Windows: tools\build.ps1).'
source "$root/tools/_test_temp.sh"

# BEGIN build log
project_name() {
    local name
    name=$(sed -n 's/.*"game"[[:space:]]*:[[:space:]]*"\([^"]*\)".*/\1/p' "$root/.recomp.json" 2>/dev/null | head -n 1)
    [[ -n $name ]] || name=$(basename -- "$root")
    name=$(printf '%s' "$name" | tr '[:upper:]' '[:lower:]' | sed 's/[^a-z0-9][^a-z0-9]*/_/g; s/^_//; s/_$//')
    printf '%s' "${name:-project}"
}
# Reserves <project>_NNN.log with an exclusive create (noclobber), so concurrent builds never share a number.
reserve_build_log() {
    local name=$1 last file n attempt
    mkdir -p -- "$log_dir"
    for attempt in $(seq 1 1000); do
        last=0
        for file in "$log_dir/${name}_"*.log; do
            [[ -e $file ]] || continue
            n=${file##*_}
            n=${n%.log}
            if [[ $n =~ ^[0-9]+$ ]] && ((10#$n > last)); then last=$((10#$n)); fi
        done
        build_log=$(printf '%s/%s_%03d.log' "$log_dir" "$name" $((last + 1)))
        if (set -o noclobber; : > "$build_log") 2>/dev/null; then return 0; fi
    done
    return 1
}
build_log_open=0
test_dir=
close_build_log() {
    local code=$1
    ((build_log_open)) || return 0
    build_log_open=0
    if [[ -n ${lobby_pid:-} ]]; then kill "$lobby_pid" 2>/dev/null || true; fi
    if [[ -n $test_dir ]] && ! remove_owned_test_tree "$root" "$test_dir"; then
        echo "ERROR: unsafe test cleanup path: $test_dir" >&2
        code=1
    fi
    exec 1>&3 2>&4
    [[ -n ${tee_pid:-} ]] && wait "$tee_pid" 2>/dev/null || true
    {
        printf '\nWarnings: %s\n' "$(grep -ciE '(^|[^[:alpha:]])warning:' "$build_log" || true)"
        printf 'Errors: %s\n' "$(grep -ciE '(^|[^[:alpha:]])error:|^FAILED:' "$build_log" || true)"
        printf 'Result: %s\nExit code: %d\nFinished: %s\n' "$( ((code == 0)) && echo SUCCESS || echo FAILED)" "$code" "$(date '+%Y-%m-%d %H:%M:%S %z')"
    } >> "$build_log"
    echo "Build log: $build_log"
    return "$code"
}
project=$(project_name)
# With --run the game continues this log, so one invocation has one log.
if ((run)); then log_dir=$root/build/logs log_name=$project; else log_dir=$root/build/logs/build log_name=build; fi
reserve_build_log "$log_name" || die "Could not reserve a build log in $log_dir"
exec 3>&1 4>&2
exec > >(tee -a "$build_log") 2>&1
tee_pid=$!
build_log_open=1
trap 'close_build_log $? || exit $?' EXIT
((run)) && printf '[build]\n'
printf 'Project: %s\nStarted: %s\nConfiguration: %s\nMode: %s\n\n' "$project" "$(date '+%Y-%m-%d %H:%M:%S %z')" "$config" \
    "$( ((clean)) && echo 'complete (--clean)' || echo incremental)"
# END build log

cc=${CC:-clang} cxx=${CXX:-clang++}
missing=()
for tool in "$cc" "$cxx" cmake ninja pkg-config git; do
    command -v "$tool" >/dev/null || missing+=("$tool")
done
command -v glslang >/dev/null || command -v glslangValidator >/dev/null || missing+=(glslang)
if command -v pkg-config >/dev/null; then
    for module in sdl3 freetype2 libpng zlib openssl libxxhash vulkan; do
        pkg-config --exists "$module" || missing+=("pkg-config:$module")
    done
fi
if ((${#missing[@]})); then
    echo "Missing: ${missing[*]}" >&2
    echo 'UbuntuBuild is provisioned once for all projects (ub-doctor checks it); on another Ubuntu 20.04 machine packaging/linux/ci-deps.sh prepares the release build environment (docs/LINUX.md).' >&2
    exit 1
fi

step "Toolchain $($cc --version | head -1), $config"

step 'Video core dependencies (gpu/deps.txt)'
patches_of() {
    local LC_ALL=C dir=$1 file
    PATCHES=()
    for file in "$dir"/*.patch; do
        [[ -f $file ]] || continue
        PATCHES+=("$file")
    done
}
patches_fingerprint() {
    local file hash
    (($#)) || return 0
    for file in "$@"; do
        hash=$(sha256sum < "$file" | cut -d' ' -f1)
        printf '%s:%s\n' "$(basename "$file")" "${hash^^}"
    done | sha256sum | cut -d' ' -f1 | tr 'a-f' 'A-F'
}
while read -r path url commit; do
    [[ -z ${path:-} || $path == \#* ]] && continue
    dir=$root/gpu/$path
    patches_of "$root/gpu/patches/$(basename "$path")"
    fingerprint=$(patches_fingerprint "${PATCHES[@]}")
    expected=$commit
    [[ -n $fingerprint ]] && expected=$commit$'\n'$fingerprint
    [[ -f $dir/.aln_commit && $(<"$dir/.aln_commit") == "$expected" ]] && continue
    ((fetch)) || die "gpu/$path is missing or outdated and --no-fetch was given"
    echo "Fetching $path (${commit:0:7})"
    rm -rf "$dir"
    mkdir -p "$dir"
    git -C "$dir" init --quiet
    git -C "$dir" fetch --quiet --depth 1 "$url" "$commit"
    git -C "$dir" -c advice.detachedHead=false checkout --quiet FETCH_HEAD
    [[ -f $dir/.gitmodules ]] && git -C "$dir" submodule update --quiet --init --recursive --depth 1
    for patch in "${PATCHES[@]}"; do
        git -C "$dir" apply "$patch"
    done
    printf '%s' "$expected" > "$dir/.aln_commit"
done < "$root/gpu/deps.txt"

((clean)) && { step "Cleaning $build_dir"; rm -rf "$build_dir"; }
if ! grep -qs "CMAKE_BUILD_TYPE:STRING=$config" "$build_dir/CMakeCache.txt" || [[ ! -f $build_dir/build.ninja ]]; then
    step 'Configuring'
    fresh=()
    [[ -f $build_dir/CMakeCache.txt ]] && fresh=(--fresh)
    cmake -S "$root" -B "$build_dir" -G Ninja "${fresh[@]}" -DCMAKE_BUILD_TYPE=$config \
        -DCMAKE_C_COMPILER="$cc" -DCMAKE_CXX_COMPILER="$cxx"
fi
step 'Building'
targets=(alienation)
tests=(aln-image-format-tests aln-custom-value-guard-tests aln-resolution-patch-tests aln-frame-pacing-tests aln-gameplay-frame-rate-tests aln-runtime-tests aln-sigpipe-tests aln-fault-signal-tests aln-runtime-overlay-tests aln-savedata-tests aln-save-builds-tests aln-shared-profile-tests aln-stall-diag-tests aln-content-tests aln-addon-install-tests aln-np-tests aln-online-status-tests aln-online-view-tests aln-rankings-tests aln-unx-tests aln-abi-probe-tests aln-score-tests aln-local-pad-tests aln-controller-prompts-tests aln-true-ultrawide-tests aln-exit-game-tests aln-exit-game-menu-tests aln-store-shortcut-tests aln-unx-assignments-tests aln-build-parity-tests aln-build-parity-behaviour-tests aln-six-difficulties-tests aln-level-cap-tests aln-departed-player-tests aln-bugreports02-phasing-tests aln-text-fix-tests aln-text-languages-tests aln-menu-buttons-tests aln-options-shortcut-tests aln-cheats-tests aln-script-hook-tests aln-skip-intro-tests aln-stepper-diag-tests aln-module-history-tests aln-rtc-tests aln-ime-keyboard-tests aln-json2-tests aln-thread-cancel-tests aln-guest-wait-chain-tests aln-avplayer-thread-tests aln-tiling-tests aln-gds-lane-offset-tests aln-spawn-loop-bound-tests aln-gpu-crash-trace-tests aln-issue26-shader-tests aln-issue26-trace-tests aln-bugreports01-shader-tests aln-particle-loop-hardening-tests aln-bugreports01-trace-tests aln-issue25-particle-lifetime-tests aln-issue11-pickup-residue-tests aln-issue23-transient-lighting-tests aln-particle-effects-common-tests aln-bugreports02-effects-tests aln-issue13-memory-coherence-tests aln-issue13-readback-tests aln-issue13-performance-tests aln-issue5-frame-pacing-tests aln-bugreports03-performance-tests aln-bugreports06-stepper-tests aln-bugreports06-menu-tests aln-bugreports06-simulation-tests aln-bugreports06-original-tests aln-bugreports06-video-tests aln-gpu-fault-artifact-tests aln-gpu-recording-tests aln-pipeline-cache-tests aln-renderer-selection-tests aln-opengl-backend-tests aln-opengl-perf-tests aln-cursor-tests aln-aim-camera-tests aln-mouse-aim-tests aln-mouse-input-tests aln-mouse-session-tests aln-mouse-launcher-tests aln-cheat-integrity-tests aln-cheat-integrity-proof-tests aln-integrity-released-tests aln-integrity-recovery-tests aln-integrity-amnesty-tests aln-effect-counts-tests aln-pr30-particle-memory-tests aln-window-tests aln-sdl-compat-tests aln-present-tests aln-trophy-tests aln-incident-tests aln-paths-tests aln-game-install-tests aln-issue27-game-install-tests aln-recomplauncher-tests aln-build-diagnostics-tests aln-update-tests aln-update-network-tests aln-audio-backlog-tests aln-texel-readback-tests aln-buffer-arena-tests aln-gpu-write-through-tests aln-gpu-readback-tests aln-visual-diag-tests aln-perf-monitor-tests aln-gpu-write-through-settings-tests aln-command-snapshot-tests aln-device-lost-tests aln-launcher-renderer-tests aln-launcher-startup-tests aln-launcher-ui-tests aln-bugreports07-launcher-tests aln-render-lifetime-tests aln-shader-interface-tests aln-video-frame-tests aln-wave64-lowering-tests aln-wave64-ballot-tests aln-shader-translate-tests)
# Run with a loopback development lobby below. The Windows-only suites (memory, log, crash guard, update helper) are
# not defined here; tests/feature_parity_tests.py names their Linux counterparts.
lobby_tests=(aln-online-hle-tests aln-incident-upload-tests aln-bugreports04-xp-tests aln-bugreports07-league-xp-tests aln-league-parity-tests aln-integrity-amnesty-worker-tests)
((test)) && targets+=("${tests[@]}" "${lobby_tests[@]}")
if ((${#only[@]})); then
    ninja -C "$build_dir" -k 0 "${jobs[@]}" "${only[@]}"
    exit 0
fi
ninja -C "$build_dir" "${jobs[@]}" "${targets[@]}"
loader=$build_dir/bin/alienation
[[ -x $loader ]] || die "Missing $loader"

# The portable Python suites of tools/test.ps1; they need the project .venv (cryptography, pillow, numpy).
python_tests=(tests/game_profile_tests.py tests/feature_parity_tests.py tests/cheat_parity_tests.py tests/release_contract_tests.py tests/release_config_tests.py tests/recomplauncher_manifest_tests.py tests/patch_site_tests.py tests/unx_static_tests.py tests/ranking_resource_tests.py tests/country_map_static_tests.py tests/invasion_static_tests.py tests/hosting_static_tests.py tests/display_aspect_tests.py tests/controller_prompts_static_tests.py tests/prompt_language_tests.py tests/python_bytecode_tests.py tests/tree_snapshot_tests.py tests/custom_value_guard_static_tests.py)
prompt_test=tools/prompts/verify_prompts.py
if ((test)); then
    # Every suite runs even after one fails; a missing dependency fails its suites by name.
    lobby_pid=
    test_dir=$(new_test_temp_directory "$root" aln-test) || die 'Could not create an isolated test directory'
    export TMPDIR=$test_dir TMP=$test_dir TEMP=$test_dir
    if ! python3 -I -B "$root/tools/tree_snapshot.py" check "$root" >"$test_dir/residue.log" 2>&1; then
        cat "$test_dir/residue.log" >&2
        die 'Unexpected repository residue was found and was NOT deleted'
    fi
    if [[ -n ${ALN_TEST_PACKAGES:-} ]]; then
        ALN_TEST_PACKAGES=$(realpath -e -- "$ALN_TEST_PACKAGES") || die 'Missing test package directory'
        export ALN_TEST_PACKAGES
    fi
    if [[ -n ${ALN_TEST_DLC_PACKAGES:-} ]]; then
        ALN_TEST_DLC_PACKAGES=$(realpath -e -- "$ALN_TEST_DLC_PACKAGES") || die 'Missing test DLC package directory'
        export ALN_TEST_DLC_PACKAGES
    fi
    export SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy PYTHONDONTWRITEBYTECODE=1
    unset ALN_LOBBY ALN_ONLINE ALN_ONLINE_NAME ALN_UPNP ALN_UDP_PORT ALN_STUN ALN_TEST_LOBBY ALN_TEST_ADMIN_TOKEN
    passed=() failed=() skipped=()
    checks=0
    out=$test_dir/suite.log
    timed_suite_command() { timeout --kill-after=5s 900s "$@"; }
    suite() { # name command...
        local name=$1 code=0 count
        shift
        step "Running $name"
        "$@" >"$out" 2>&1 || code=$?
        cat "$out"
        if ((code != 0)); then printf 'Suite exit code: %d\n' "$code"; fi
        count=$(grep -oE '[0-9]+ checks' "$out" | tail -1 | grep -oE '^[0-9]+' || true)
        checks=$((checks + ${count:-0}))
        grep -E '^\s*skipped\b' "$out" | sed "s|^ *|$name: |" >>"$out.skipped" || true
        if ((code != 0)) || grep -qE '^\s*(FAIL|FAILED)\b' "$out"; then
            failed+=("$name")
        elif [[ "$*" == *"$build_dir/bin/"* ]] && ((${count:-0} == 0)); then # a test program that checked nothing
            if grep -qE '^\s*skipped\b' "$out"; then
                skipped+=("$name")
            else
                echo 'Exit code 0, but no check was reported'
                failed+=("$name")
            fi
        else
            passed+=("$name")
        fi
    }
    missing() { step "Running $1"; echo "MISSING: $2"; failed+=("$1"); }

    in_test_directory() (
        local directory
        directory=$(mktemp -d -- "$test_dir/suite.XXXXXXXX") || exit 1
        cd -- "$directory" || exit 1
        export TMPDIR=$directory TMP=$directory TEMP=$directory
        timed_suite_command "$@"
    )

    for t in "${tests[@]}"; do suite "$t" in_test_directory "$build_dir/bin/$t"; done
    suite 'DLC runtime (no DLC)' in_test_directory "$build_dir/bin/aln-content-tests" --empty
    suite 'DLC runtime (1 DLC)' in_test_directory "$build_dir/bin/aln-content-tests" --one
    suite 'DLC runtime (256 DLC)' in_test_directory "$build_dir/bin/aln-content-tests" --limit
    suite 'DLC runtime (queue full)' in_test_directory "$build_dir/bin/aln-content-tests" --queue-full
    for choice in 'back+dpad_up' 'l1+dpad_up' 'r1+dpad_up' off; do
        suite "Options shortcut ($choice)" in_test_directory "$build_dir/bin/aln-options-shortcut-tests" --navigation "$choice"
    done
    suite 'Script hooks (Stealth Mode)' in_test_directory "$build_dir/bin/aln-script-hook-tests" --stealth
    suite 'Script hooks (No Clip)' in_test_directory "$build_dir/bin/aln-script-hook-tests" --noclip
    suite 'Script hooks (local co-op)' in_test_directory "$build_dir/bin/aln-script-hook-tests" --coop
    suite 'Cheats (local co-op)' in_test_directory "$build_dir/bin/aln-cheats-tests" --coop

    step 'Every test target is run'
    available=$(ninja -C "$build_dir" -t targets all) || die 'Could not enumerate native test targets'
    unlisted=$(printf '%s\n' "$available" | grep -oE '^aln-[a-z0-9-]+-tests:' | tr -d : | sort -u |
               grep -vxF -f <(printf '%s\n' "${tests[@]}" "${lobby_tests[@]}") || true)
    if [[ -n $unlisted ]]; then echo "Not run by tools/build.sh --test: $unlisted"; failed+=(coverage); else passed+=(coverage); fi

    suite tests/ubuntubuild_tests.sh timed_suite_command bash "$root/tests/ubuntubuild_tests.sh"

    # A checkout on a Windows drive has no Linux .venv: packaging/linux/test-deps.sh keeps the test tools in the project's
    # UbuntuBuild cache, or the .venv in the WSL mirror of another distribution.
    test_tools=${UB_PROJECT_CACHE:-/nonexistent}/test-tools
    venv_python=${ALN_TEST_PYTHON:-$root/.venv/bin/python}
    if [[ -z ${ALN_TEST_PYTHON:-} && ! -x $venv_python ]]; then
        venv_python=$test_tools/venv/bin/python
        [[ -x $venv_python ]] || venv_python=${ALN_WSL_BUILD_DIR:-${UB_WORK:-${XDG_CACHE_HOME:-$HOME/.cache}/alienation-pc-build}}/.venv/bin/python
    fi
    if [[ ! -x $venv_python ]]; then
        for t in "${python_tests[@]}" "$prompt_test"; do missing "$t" 'the project .venv with cryptography, pillow and numpy (packaging/linux/test-deps.sh prepares it)'; done
    elif ! "$venv_python" -I -B -c 'import cryptography, PIL, numpy'; then
        for t in "${python_tests[@]}" "$prompt_test"; do missing "$t" 'cryptography, pillow or numpy in .venv'; done
    else
        for t in "${python_tests[@]}"; do suite "$t" timed_suite_command "$venv_python" -I -B "$root/$t"; done
        suite "$prompt_test" timed_suite_command "$venv_python" -I -B "$root/$prompt_test" --no-export
    fi

    if ! find_linux_node; then
        for t in 'lobby backend tests' "${lobby_tests[@]}"; do missing "$t" "$NODE_PROBLEM (packaging/linux/test-deps.sh prepares it)"; done
    else
        PATH=${NODE%/*}:$PATH
        suite 'lobby backend tests' timed_suite_command bash -c \
            'cd -- "$1" && exec node --no-warnings --test --test-concurrency=4 "test/*.test.js"' bash "$root/server/lobby"
        # The development lobby in memory on a free loopback port; it never reaches the production service.
        port=$(node -e 'const s = require("net").createServer().listen(0, "127.0.0.1", () => { console.log(s.address().port); s.close(); })')
        # A token of this run only, for the lobby's loopback /admin API (the developer's side of Bug Report tests).
        admin_token=$(node -e 'console.log(require("crypto").randomBytes(16).toString("hex"))')
        ALN_TEST_ADMIN_TOKEN="$admin_token" node --no-warnings "$root/server/lobby/local/server.js" --host 127.0.0.1 --port "$port" \
            --test-admin >/dev/null 2>&1 &
        lobby_pid=$!
        for _ in $(seq 1 40); do
            curl -fs --max-time 2 "http://127.0.0.1:$port/" >/dev/null 2>&1 && break
            sleep 0.25
        done
        if curl -fs --max-time 2 "http://127.0.0.1:$port/" >/dev/null; then
            for t in "${lobby_tests[@]}"; do
                suite "$t" in_test_directory env ALN_TEST_LOBBY="ws://127.0.0.1:$port/" ALN_TEST_ADMIN_TOKEN="$admin_token" "$build_dir/bin/$t"
            done
            suite 'aln-online-hle-tests (--world-level)' in_test_directory env ALN_TEST_LOBBY="ws://127.0.0.1:$port/" \
                ALN_TEST_ADMIN_TOKEN="$admin_token" "$build_dir/bin/aln-online-hle-tests" --world-level
        else
            for t in "${lobby_tests[@]}"; do missing "$t" 'the development lobby did not start'; done
        fi
        kill "$lobby_pid" 2>/dev/null || true
        lobby_pid=
        # The Worker on workerd needs the Wrangler already installed; nothing is installed for it.
        wrangler_js=$(command -v wrangler >/dev/null && readlink -f "$(command -v wrangler)" || true)
        if [[ $wrangler_js == *.js ]]; then
            suite 'Worker on workerd (Durable Object SQLite)' timed_suite_command node --no-warnings "$root/tests/worker_do_migration_tests.mjs" "$wrangler_js"
        else
            echo 'Worker on workerd (Durable Object SQLite): skipped, Wrangler is not installed (npm install -g wrangler)' >>"$out.skipped"
        fi
    fi

    if git -C "$root" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
        suite 'git diff --check' timed_suite_command bash -c \
            'git -C "$1" diff --check && git -C "$1" diff --cached --check' bash "$root"
    else
        echo "git diff --check: skipped, $root is not a git checkout (tools/test.ps1 checks the checkout)" >>"$out.skipped"
    fi

    if [[ -x $venv_python ]]; then
        suite 'platform parity summary' timed_suite_command "$venv_python" -I -B "$root/scripts/feature_parity.py" --summary
    fi

    step 'Summary'
    printf 'total suites: %d   passed: %d   failed: %d   checks counted: %d\n' \
        $((${#passed[@]} + ${#failed[@]})) "${#passed[@]}" "${#failed[@]}" "$checks"
    if ((${#skipped[@]})); then printf 'not run, every part was skipped: %s\n' "${skipped[*]}"; fi
    if [[ -s $out.skipped ]]; then echo 'parts the suites skipped (not failures):'; sed 's/^/  /' "$out.skipped" | sort -u; fi
    ((${#failed[@]} == 0)) || die "FAILED: ${failed[*]}"
    echo 'All portable suites passed.'
fi

image_current() {
    local view=$1 image=$2 source
    [[ -f $image/boot.bin && -f $image/content.bin && -f $image/image.json ]] || return 1
    [[ $view/.aln_view.json -nt $image/boot.bin ]] && return 1
    for source in launcher/boot_image.cpp launcher/game_profile.h launcher/game_profile.cpp src/aln_image_format.h; do
        [[ $root/$source -nt $image/boot.bin ]] && return 1
    done
    [[ $(head -c 8 "$image/boot.bin") == ALNBOOT1 && $(head -c 8 "$image/content.bin") == ALNCONT1 &&
       $(stat -c %s "$image/content.bin") == 28 ]]
}
installed=0
for view in "$root"/game/prepared/CUSA[0-9][0-9][0-9][0-9][0-9]-*; do
    [[ -f $view/.aln_view.json ]] || continue
    installed=1
    folder=${view##*/} image=$root/build/image/${view##*/}
    image_current "$view" "$image" && continue
    step "Updating the boot image of $folder"
    "$loader" --prepare-image "$view" "$image"
done
((installed)) ||
    echo 'The game is not installed yet: start the loader and use Install game... on the launcher'\''s Play page.'
printf '\nBuilt %s\n' "$loader"
((run)) || exit 0
close_build_log 0 || exit 1
trap - EXIT
build_section=$(cat -- "$build_log")
run_args=("${loader_args[@]}")
if [[ " ${loader_args[*]} " != *" --log "* && " ${loader_args[*]} " != *" --logs "* ]]; then
    run_args=(--log "$build_log" "${loader_args[@]}")
fi
cd -- "$(dirname -- "$loader")"
code=0
"$loader" "${run_args[@]}" || code=$?
# The runtime deletes its log after a clean exit when detailed logging is off; the build section stays.
[[ -e $build_log ]] || printf '%s\n' "$build_section" > "$build_log"
printf '[run] alienation exit code %d\n' "$code" >> "$build_log"
echo "Session log: $build_log"
exit "$code"
