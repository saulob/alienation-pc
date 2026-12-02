#!/usr/bin/env bash
# Verifies that a Linux build directory is a completed Release build, before an official AppImage stages it.
#
#   tools/check-release-build.sh BUILD_DIR [ALIENATION]
set -euo pipefail
die() { echo "ERROR: $*" >&2; exit 1; }

dir=${1:?usage: check-release-build.sh BUILD_DIR [ALIENATION]}
dir=$(cd -- "$dir" && pwd) || die "build directory not found: $1"
loader=${2:-$dir/bin/alienation}
cache=$dir/CMakeCache.txt
manifest=$dir/build.ninja
[[ -f $cache ]] || die "no CMake cache in $dir (build Release first)"
[[ -f $manifest ]] || die "no build.ninja in $dir (build Release first)"

grep -qx 'CMAKE_BUILD_TYPE:STRING=Release' "$cache" ||
    die "CMAKE_BUILD_TYPE is not Release in $cache"
for name in CMAKE_C_FLAGS_RELEASE CMAKE_CXX_FLAGS_RELEASE; do
    line=$(grep -m1 "^$name:STRING=" "$cache" || true)
    [[ $line =~ (^|[[:space:]=])-O2([[:space:]]|$) && $line =~ (^|[[:space:]=])-g([[:space:]]|$) && $line == *"-DNDEBUG"* ]] ||
        die "$name has no -O2 -g -DNDEBUG"
    if [[ $line =~ (^|[[:space:]=])-O(0|1|3|s|z|fast)([[:space:]]|$) ]]; then die "$name sets another optimization level than -O2"; fi
done

targets=$(ninja -C "$dir" -t targets all) || die "cannot read the Ninja targets in $dir"
if grep -q '^build.ninja:' <<<"$targets"; then
    ninja -C "$dir" build.ninja >/dev/null || die "cannot update $manifest"
fi
commands=$(ninja -C "$dir" -t commands alienation) || die "cannot read the alienation commands in $dir"
grep -qE '(^| )-O2( |$)' <<<"$commands" || die "no compile command uses -O2"
if grep -qE '(^| )-O(0|1|3|s|z|fast)( |$)' <<<"$commands"; then die "a compile command uses another optimization level than -O2"; fi
grep -qE '(^| )-DNDEBUG( |$)' <<<"$commands" || die "no compile command defines NDEBUG"
grep -qE '(^| )-g( |$)' <<<"$commands" || die "no compile command has -g"
grep -q -- '-fdebug-prefix-map=' <<<"$commands" || die "no compile command fixes the debug paths (-fdebug-prefix-map)"

plan=$(mktemp "${TMPDIR:-/tmp}/aln-release-plan.XXXXXXXX") || die "cannot create a pending-work plan"
trap 'rm -f "$plan"' EXIT
cp -- "$manifest" "$plan"
if ninja -C "$dir" -f "$plan" -n alienation 2>/dev/null | grep -qE '^[[:space:]]*\[[0-9]+/[0-9]+\]'; then
    die "the Release build has pending work in $dir"
fi

[[ -x $loader ]] || die "missing $loader"
command -v readelf >/dev/null || die "readelf is required"
readelf -S "$loader" | grep -qE '\.debug_info' || die "$loader has no debug information (the symbols file would be empty)"
echo "Release build verified: CMAKE_BUILD_TYPE=Release, -O2 -g -DNDEBUG, no pending work"
