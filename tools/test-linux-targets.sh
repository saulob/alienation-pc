#!/usr/bin/env bash
# The Linux half of tools\test.ps1 -Issue: chosen test targets as native Linux programs in build/cmake/linux.
#
#   tools/test-linux-targets.sh build [--jobs N] [--fetch] TARGET...   build only these with tools/build.sh, then check them
#   tools/test-linux-targets.sh check TARGET...                        build nothing, only say which are current
#   tools/test-linux-targets.sh run SECONDS TARGET [ARGUMENT...]       run one, stopped after SECONDS
#   tools/test-linux-targets.sh lobby SECONDS TARGET [ARGUMENT...]     the same with a loopback development lobby of its own
#   tools/test-linux-targets.sh node SECONDS server/lobby/test/X.test.js   run one test file of the Worker with Node.js,
#                                                  or with server/lobby/test all of them, four at a time (its npm test)
#   tools/test-linux-targets.sh python SECONDS FILE [ARGUMENT...]   one Python suite
#   tools/test-linux-targets.sh shell SECONDS tests/ubuntubuild_tests.sh
#   tools/test-linux-targets.sh workerd SECONDS tests/worker_do_migration_tests.mjs   the Worker on workerd
#   tools/test-linux-targets.sh ready python|workerd   say whether what those need is prepared
#   tools/test-linux-targets.sh nodejs [--fetch]   prepare the Node.js of lobby and node: from the shared download cache, or
#                                                  with --fetch from the network too; then say if there is one
#
# build and check end with one line per target: @@aln-linux TARGET current|stale|missing|unplanned; nodejs with one for itself
# wsl.exe writes both streams to test.ps1's one file from offsets of their own, so either can overwrite the other.
exec 2>&1
set -euo pipefail
[[ -z ${UB_RUN_ID:-} && -x /opt/ubuntu-build/bin/ub-run ]] && exec /opt/ubuntu-build/bin/ub-run --project aln --config test -- bash "$0" "$@"
root=$(cd -- "$(dirname -- "$0")/.." && pwd)
. "$root/tools/_linux_env.sh"
require_ub_run
. "$root/tools/_test_temp.sh"
build_dir=$root/build/cmake/linux

usage() { sed -n '2,17p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; }
fail() { echo "ERROR: $*" >&2; exit 1; }

check_targets() {
    (($#)) || { usage >&2; exit 2; }
    local target
    for target in "$@"; do
        [[ $target =~ ^aln-[a-z0-9-]+-tests$ ]] || fail "'$target' is not a test target"
    done
}

# The targets ninja would build again. A dry run stops at the globs CMake checks on every build, so the manifest is
# brought up to date first and the plan is read from a copy of it that no rule regenerates (as tools\test.ps1 does).
plan() {
    local copy=$work/build.plan.ninja
    [[ -f $build_dir/build.ninja ]] || { echo "$build_dir is not configured" >&2; return 1; }
    ninja -C "$build_dir" build.ninja >"$work/manifest.log" 2>&1 || { cat "$work/manifest.log" >&2; return 1; }
    cp -- "$build_dir/build.ninja" "$copy"
    ninja -C "$build_dir" -f "$copy" -n -k 0 "$@" >"$work/plan.log" 2>&1 || { cat "$work/plan.log" >&2; return 1; }
    ! grep -q 'Re-running CMake' "$work/plan.log" || return 1
    grep -E '^\[[0-9]+/[0-9]+\]' "$work/plan.log" | grep -oE 'aln-[a-z0-9-]+-tests' | sort -u || true
}

report() {
    local target state stale planned=1
    stale=$(plan "$@") || planned=0
    for target in "$@"; do
        if [[ ! -x $build_dir/bin/$target ]]; then state=missing
        elif ((!planned)); then state=unplanned
        elif grep -qxF -- "$target" <<<"$stale"; then state=stale
        else state=current; fi
        echo "@@aln-linux $target $state"
    done
}

use_node() {
    find_linux_node || fail "$NODE_PROBLEM (tools/test-linux-targets.sh nodejs --fetch prepares it)"
    PATH=${NODE%/*}:$PATH
}

prepare_nodejs() {
    local options=(--node-only --offline)
    [[ ${1:-} != --fetch ]] || { options=(--node-only); shift; }
    (($# == 0)) || { usage >&2; exit 2; }
    if ! find_linux_node && [[ -n ${UB_PROJECT_CACHE:-} ]]; then
        bash "$root/packaging/linux/test-deps.sh" "${options[@]}" "$root" || true
        find_linux_node || true
    fi
    if [[ -n $NODE ]]; then echo "Node.js $("$NODE" --version): $NODE"; echo '@@aln-linux nodejs current'; return; fi
    echo "ERROR: $NODE_PROBLEM"
    echo '@@aln-linux nodejs missing'
    return 1
}

start_lobby() {
    use_node
    start_test_lobby "$root" "$work/lobby.log" || { cat "$work/lobby.log"; fail 'the development lobby did not start'; }
}

run_target() {
    local limit=${1:-} target=${2:-}
    [[ $limit =~ ^[1-9][0-9]*$ ]] || { usage >&2; exit 2; }
    check_targets "$target"
    shift 2
    [[ -x $build_dir/bin/$target ]] || fail "no test binary $build_dir/bin/$target"
    run_isolated "$limit" "$work/run" "$build_dir/bin/$target" "$@"
}

run_node_file() {
    local limit=${1:-} file=${2:-}
    [[ $# == 2 && $limit =~ ^[1-9][0-9]*$ ]] || { usage >&2; exit 2; }
    if [[ $file == server/lobby/test ]]; then
        use_node
        run_isolated "$limit" "$root/server/lobby" node --no-warnings --test --test-concurrency=4 --test-reporter=spec 'test/*.test.js'
        return
    fi
    [[ $file =~ ^server/lobby/test/[a-z0-9_]+\.test\.js$ && -f $root/$file ]] || fail "'$file' is not a test file of the Worker"
    use_node
    run_isolated "$limit" "$root/server/lobby" node --no-warnings --test-reporter=spec "test/${file##*/}"
}

# A Python or shell test file of the repository, with the interpreter tools/build.sh --test gives it.
run_python_file() {
    local limit=${1:-} file=${2:-}
    [[ $limit =~ ^[1-9][0-9]*$ && $file =~ ^(tests|tools/prompts|scripts)/[a-z0-9_]+\.py$ && -f $root/$file ]] || fail "'$file' is not a Python suite"
    shift 2
    find_linux_python "$root" || fail "$PYTHON_PROBLEM (packaging/linux/test-deps.sh prepares it)"
    run_isolated "$limit" "$root" "$PYTHON" -I -B "$root/$file" "$@"
}

run_shell_file() {
    [[ $# == 2 && ${1:-} =~ ^[1-9][0-9]*$ && ${2:-} == tests/ubuntubuild_tests.sh ]] || { usage >&2; exit 2; }
    run_isolated "$1" "$root" bash "$root/$2"
}

run_workerd() {
    [[ $# == 2 && ${1:-} =~ ^[1-9][0-9]*$ && ${2:-} == tests/worker_do_migration_tests.mjs ]] || { usage >&2; exit 2; }
    use_node
    find_linux_wrangler || fail 'Wrangler is not prepared (packaging/linux/test-deps.sh --wrangler)'
    run_isolated "$1" "$root" node --no-warnings "$root/$2" "$WRANGLER_JS"
}

run_isolated() { # seconds folder command...
    local limit=$1 folder=$2 code=0
    shift 2
    mkdir -- "$work/home" "$work/run"
    # A window or sound of a Linux program would reach the Windows desktop through WSLg.
    unset DISPLAY WAYLAND_DISPLAY PULSE_SERVER ALN_LOBBY ALN_ONLINE ALN_ONLINE_NAME ALN_UPNP ALN_UDP_PORT ALN_STUN
    [[ -n $lobby_pid ]] || unset ALN_TEST_LOBBY ALN_TEST_ADMIN_TOKEN
    export SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy HOME=$work/home XDG_CONFIG_HOME=$work/home/.config \
        XDG_DATA_HOME=$work/home/.local/share XDG_CACHE_HOME=$work/home/.cache TMPDIR=$work/run TMP=$work/run TEMP=$work/run
    (cd -- "$folder" && exec timeout --kill-after=5s "$limit" "$@") || code=$?
    ((code != 124 && code != 137)) || echo "TIMEOUT: stopped after $limit s"
    return "$code"
}

mode=${1:-}
[[ $mode =~ ^(build|check|run|lobby|node|nodejs|python|shell|workerd|ready)$ ]] || { usage >&2; exit 2; }
shift
work=$(new_test_temp_directory "$root" aln-linux) || fail 'could not create an isolated test directory'
lobby_pid=
trap 'stop_test_lobby; remove_owned_test_tree "$root" "$work" || echo "ERROR: unsafe test cleanup path: $work" >&2' EXIT
trap 'exit 143' INT TERM HUP

case $mode in
    build)
        options=(--no-fetch) code=0 targets=()
        while [[ ${1:-} == --* ]]; do
            case $1 in
                --jobs) [[ ${2:-} =~ ^[1-9][0-9]*$ ]] || { usage >&2; exit 2; }; options+=(--jobs "$2"); shift ;;
                --fetch) options=("${options[@]:1}") ;;
                *) usage >&2; exit 2 ;;
            esac
            shift
        done
        check_targets "$@"
        for target in "$@"; do targets+=(--target "$target"); done
        bash "$root/tools/build.sh" "${options[@]}" "${targets[@]}" || code=$?
        report "$@"
        exit "$code"
        ;;
    check) check_targets "$@"; report "$@" ;;
    run) run_target "$@" ;;
    lobby) [[ ${1:-} =~ ^[1-9][0-9]*$ ]] || { usage >&2; exit 2; }; check_targets "${@:2:1}"; start_lobby; run_target "$@" ;;
    node) run_node_file "$@" ;;
    nodejs) prepare_nodejs "$@" ;;
    python) run_python_file "$@" ;;
    shell) run_shell_file "$@" ;;
    workerd) run_workerd "$@" ;;
    ready)
        case ${1:-} in
            python) if find_linux_python "$root"; then echo '@@aln-linux python current'; else echo "ERROR: $PYTHON_PROBLEM"; fi ;;
            workerd) if find_linux_wrangler; then echo '@@aln-linux workerd current'; else echo '@@aln-linux workerd missing'; fi ;;
            *) usage >&2; exit 2 ;;
        esac ;;
esac
