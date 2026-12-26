#!/usr/bin/env bash
# The Linux half of tools\test.ps1 -Issue: chosen test targets as native Linux programs in build/cmake/linux.
#
#   tools/test-linux-targets.sh build [--jobs N] [--fetch] TARGET...   build only these with tools/build.sh, then check them
#   tools/test-linux-targets.sh check TARGET...                        build nothing, only say which are current
#   tools/test-linux-targets.sh run SECONDS TARGET [ARGUMENT...]       run one, stopped after SECONDS
#
# build and check end with one line per target: @@aln-linux TARGET current|stale|missing|unplanned
# wsl.exe writes both streams to test.ps1's one file from offsets of their own, so either can overwrite the other.
exec 2>&1
set -euo pipefail
[[ -z ${UB_RUN_ID:-} && -x /opt/ubuntu-build/bin/ub-run ]] && exec /opt/ubuntu-build/bin/ub-run --project aln --config test -- bash "$0" "$@"
root=$(cd -- "$(dirname -- "$0")/.." && pwd)
. "$root/tools/_linux_env.sh"
require_ub_run
. "$root/tools/_test_temp.sh"
build_dir=$root/build/cmake/linux

usage() { sed -n '2,8p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; }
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

run_target() {
    local limit=${1:-} target=${2:-} code=0
    [[ $limit =~ ^[1-9][0-9]*$ ]] || { usage >&2; exit 2; }
    check_targets "$target"
    shift 2
    [[ -x $build_dir/bin/$target ]] || fail "no test binary $build_dir/bin/$target"
    mkdir -- "$work/home" "$work/run"
    # A window or sound of a Linux program would reach the Windows desktop through WSLg.
    unset DISPLAY WAYLAND_DISPLAY PULSE_SERVER ALN_LOBBY ALN_ONLINE ALN_ONLINE_NAME ALN_UPNP ALN_UDP_PORT ALN_STUN
    export SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy HOME=$work/home XDG_CONFIG_HOME=$work/home/.config \
        XDG_DATA_HOME=$work/home/.local/share XDG_CACHE_HOME=$work/home/.cache TMPDIR=$work/run TMP=$work/run TEMP=$work/run
    (cd -- "$work/run" && exec timeout --kill-after=5s "$limit" "$build_dir/bin/$target" "$@") || code=$?
    ((code != 124 && code != 137)) || echo "TIMEOUT: stopped after $limit s"
    return "$code"
}

mode=${1:-}
[[ $mode == build || $mode == check || $mode == run ]] || { usage >&2; exit 2; }
shift
work=$(new_test_temp_directory "$root" aln-linux) || fail 'could not create an isolated test directory'
trap 'remove_owned_test_tree "$root" "$work" || echo "ERROR: unsafe test cleanup path: $work" >&2' EXIT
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
esac
