#!/usr/bin/env bash
# UbuntuBuild integration of the Linux scripts: the ub-run entry, pinned downloads, the AppImage runtime contract, the
# release mirror and the protection of the shared environment. The real scripts run in a copy of the tree with synthetic
# files and fake external commands: nothing is built, downloaded or installed, and no distribution is started.
#
#   bash tests/ubuntubuild_tests.sh
set -uo pipefail
root=$(cd -- "$(dirname -- "$0")/.." && pwd -P)
. "$root/tools/_test_temp.sh"
unset "${!UB_@}" WSL_DISTRO_NAME ALN_APPIMAGE_RUNTIME ALN_WSL_BUILD_DIR XDG_CACHE_HOME
export LC_ALL=C.UTF-8

work=$(new_test_temp_directory "$root" aln-ubuntubuild) || { echo 'FAIL: no isolated test directory' >&2; exit 1; }
drop_made_links() { # work: only the links this test makes, which the cleanup would refuse
    local link
    for link in "$1/release AppDir/.DirIcon" "$1/release AppDir/usr/share/licenses/AlienationPC/link"; do
        [[ ! -L $link ]] || rm -f -- "$link"
    done
}
trap 'drop_made_links "$work"; remove_owned_test_tree "$root" "$work" || { echo "FAIL: $work was not removed" >&2; exit 1; }' EXIT
checks=0 failures=0
scenario='' said='' status=''
problems_found() {
    local found
    found=$(sed -n 's/.*release check failed (\([0-9]*\) problem(s)).*/\1/p' <<<"$said")
    echo "${found:-0}"
}
explain() { # the command of the failed check
    printf '    checked: %.600s\n' "$*"
    head -n 5 -- "$work/check.log" | sed 's/^/    /'
    [[ -n $scenario ]] || return 0
    printf '    scenario: %s | exit code %s | %s problem(s)\n' "$scenario" "$status" "$(problems_found)"
    sed -n '1,40s/^/    | /p' <<<"$said"
}
check() { # description command...
    local what=$1
    shift
    checks=$((checks + 1))
    "$@" >"$work/check.log" 2>&1 || { failures=$((failures + 1)); echo "FAIL: $what"; explain "$@"; }
}
check_not() { # description command...
    local what=$1
    shift
    checks=$((checks + 1))
    if "$@" >"$work/check.log" 2>&1; then failures=$((failures + 1)); echo "FAIL: $what"; explain not "$@"; fi
}
sha_of() { sha256sum <"$1" | cut -d' ' -f1; }
no_parts() { [[ -z $(find "$1" -name '*.part*' -o -name '*.new*') ]]; }

linux_scripts=(tools/build.sh tools/package-linux.sh tools/package-release-linux.sh tools/build-appimage-runtime.sh
               tools/import-appimage-runtime.sh tools/test-linux-launcher.sh tools/test-linux-targets.sh
               packaging/linux/test-deps.sh)
declare -A configs=([tools/build.sh]=test [tools/test-linux-launcher.sh]=test [tools/test-linux-targets.sh]=test
                    [packaging/linux/test-deps.sh]=test)

# --- syntax and line endings
for file in "$root"/tools/*.sh "$root"/packaging/linux/*.sh "$root"/tests/*.sh; do
    check "bash -n ${file#"$root"/}" bash -n "$file"
done
for file in "$root"/tools/*.sh "$root"/packaging/linux/* "$root"/tests/*.sh "$root"/patches/appimage-runtime/*; do
    check "${file#"$root"/} has LF line endings" test "$(tr -cd '\r' <"$file" | wc -c)" -eq 0
done

# --- a copy of the tree in a folder with spaces and non-ASCII letters; its entry lines name a fake ub-run
tree="$work/Alienação 日本 tree"
mkdir -p "$tree" "$work/bin" "$work/home"
cp -r "$root/tools" "$root/patches" "$root/packaging" "$tree/"
echo 'project(alienation_pc VERSION 9.9.9 LANGUAGES C CXX)' >"$tree/CMakeLists.txt"
export HOME=$work/home FAKE_UB_RUN=$work/bin/ub-run
for script in "${linux_scripts[@]}"; do
    entry="[[ -z \${UB_RUN_ID:-} && -x /opt/ubuntu-build/bin/ub-run ]] && exec /opt/ubuntu-build/bin/ub-run --project aln --config ${configs[$script]:-release} -- bash \"\$0\" \"\$@\""
    check "$script enters ub-run as aln/${configs[$script]:-release}" test "$(grep -A1 -E '^set -(u|euo pipefail)$' "$root/$script" | tail -1)" = "$entry"
    sed -i '/^\[\[ -z ${UB_RUN_ID/s|/opt/ubuntu-build/bin/ub-run|"$FAKE_UB_RUN"|g' "$tree/$script"
done

# --- entry: arguments, exit code, no second entry, and no run in UbuntuBuild without ub-run
cat >"$FAKE_UB_RUN" <<'EOF'
#!/usr/bin/env bash
printf '<%s>' "$@"
exit 7
EOF
chmod +x "$FAKE_UB_RUN"
for script in "${linux_scripts[@]}"; do
    out=$(cd "$work" && bash "$tree/$script" --clean 'a b' 'ção "日本"' '$HOME;x' 2>&1)
    code=$?
    check "$script passes its arguments to ub-run unchanged" test "$out" = \
        "<--project><aln><--config><${configs[$script]:-release}><--><bash><$tree/$script><--clean><a b><ção \"日本\"><\$HOME;x>"
    check "$script ends with the exit code of ub-run" test "$code" = 7
done
rm "$FAKE_UB_RUN"
for script in "${linux_scripts[@]}"; do
    [[ $script == tools/test-linux-launcher.sh ]] && args=() || args=(--help)
    out=$(WSL_DISTRO_NAME=UbuntuBuild bash "$tree/$script" "${args[@]}" 2>&1)
    code=$?
    check "$script stops in UbuntuBuild without ub-run" test "$code" = 1
    check "$script says what is missing there" grep -q 'has no /opt/ubuntu-build/bin/ub-run.*ub-doctor' <<<"$out"
done
printf '#!/usr/bin/env bash\necho entered\nexit 7\n' >"$FAKE_UB_RUN"
chmod +x "$FAKE_UB_RUN"
for script in tools/build.sh tools/package-linux.sh tools/package-release-linux.sh; do
    out=$(UB_RUN_ID=1 bash "$tree/$script" --help 2>&1)
    check_not "$script does not enter ub-run twice" grep -q entered <<<"$out"
    out=$(FAKE_UB_RUN=/nonexistent WSL_DISTRO_NAME=Other bash "$tree/$script" --help 2>&1)
    code=$?
    check "$script works in a distribution without ub-run" test "$code" = 0
    check "$script --help shows its options and no code" eval '[[ $out == *"$script"*--clean* && $out != *"set -euo"* ]]'
    FAKE_UB_RUN=/nonexistent bash "$tree/$script" --no-such-option >/dev/null 2>&1
    check "$script refuses an unknown option with 2" test $? = 2
done
rm "$FAKE_UB_RUN"

# --- fake external commands; every one that would change a system or use the network leaves a trace
export PATH=$work/bin:$PATH FAKE_LOG=$work/commands.log FAKE_REMOTE=$work/remote
: >"$FAKE_LOG"
for tool in apt apt-get dpkg-reconfigure update-alternatives add-apt-repository sudo gpg wget git ln unshare chroot mount; do
    printf '#!/usr/bin/env bash\necho "%s $*" >>"$FAKE_LOG"\nexit 1\n' "$tool" >"$work/bin/$tool"
done
cat >"$work/bin/curl" <<'EOF'
#!/usr/bin/env bash
echo "curl $*" >>"$FAKE_LOG"
while (($#)); do [[ $1 == -o ]] && out=$2; shift; done
[[ -z ${FAKE_CURL_DELAY:-} ]] || sleep "$FAKE_CURL_DELAY"
if [[ -n ${FAKE_CURL_CUT:-} ]]; then head -c 4 "$FAKE_REMOTE" >"$out"; exit 18; fi
cat "$FAKE_REMOTE" >"$out"
EOF
cat >"$work/bin/readelf" <<'EOF'
#!/usr/bin/env bash
[[ $1 != -h ]] || printf 'Class: ELF64\nMachine: Advanced Micro Devices X86-64\n'
EOF
chmod +x "$work"/bin/*
downloads() { grep -c '^curl ' "$FAKE_LOG" || true; }

# --- pinned downloads and the shared cache
fetch() { bash -euo pipefail -c '. "$1/tools/_linux_env.sh"; fetch_pinned https://example.invalid/file "$2" "$3"' _ "$tree" "$@"; }
printf 'pinned bytes' >"$FAKE_REMOTE"
pin=$(sha_of "$FAKE_REMOTE")
wrong=$(printf '0%.0s' {1..64})
dl="$work/shared cache"
local_dir="$work/local ção"
mkdir -p "$local_dir"
same() { cmp -s "$1" "$FAKE_REMOTE"; }

check 'without a shared cache a missing file is downloaded' fetch "$local_dir/plain" "$pin"
check 'and is the pinned one' same "$local_dir/plain"
export UB_DL_CACHE=$dl
check 'a file missing everywhere is downloaded' fetch "$local_dir/first" "$pin"
check 'and stored in the shared cache by its SHA-256' same "$dl/$pin"
before=$(downloads)
touch -d '2020-01-02 03:04:05' "$dl/$pin"
stamp=$(stat -c %Y "$dl/$pin")
check 'a valid shared file is used' fetch "$local_dir/second" "$pin"
check 'and copied whole' same "$local_dir/second"
check 'a valid local file is used' fetch "$local_dir/first" "$pin"
check 'both work offline' test "$(downloads)" = "$before"
check 'a valid shared file is never written again' test "$(stat -c %Y "$dl/$pin")" = "$stamp"
for damage in 'pinned byt' '' 'other bytes!'; do
    printf '%s' "$damage" >"$dl/$pin"
    rm -f "$local_dir/third"
    before=$(downloads)
    check "a shared file holding '$damage' is not used" fetch "$local_dir/third" "$pin"
    check "the download replaces it ('$damage')" test "$(downloads)" = $((before + 1))
    check "and repairs the shared cache ('$damage')" same "$dl/$pin"
    printf '%s' "$damage" >"$local_dir/third"
    check "a local file holding '$damage' is replaced" eval 'fetch "$local_dir/third" "$pin" && same "$local_dir/third"'
done
printf 'pinn' >"$dl/$wrong.part.abc123"
check_not 'a download with another SHA-256 is refused' fetch "$local_dir/wrong" "$wrong"
check_not 'and kept nowhere' test -e "$local_dir/wrong" -o -e "$dl/$wrong"
rm -f "$dl/$wrong.part.abc123"
rm "$dl/$pin"
check_not 'an interrupted download fails' env FAKE_CURL_CUT=1 bash -c '. "$1/tools/_linux_env.sh"; fetch_pinned u "$2" "$3"' _ "$tree" "$local_dir/cut" "$pin"
check_not 'and leaves no file' test -e "$local_dir/cut" -o -e "$dl/$pin"
check_not 'a copy cut by a full disk is refused' bash -c '. "$1/tools/_linux_env.sh"; cp() { head -c 4 "$2" >"$3"; }; copy_pinned "$2" "$3" "$4"' \
    _ "$tree" "$local_dir/first" "$local_dir/second" "$pin"
check 'and the previous file stays' same "$local_dir/second"
printf 'a file' >"$work/not-a-folder"
check 'a shared cache that cannot be written does not stop the build' env UB_DL_CACHE="$work/not-a-folder/dl" bash -c \
    '. "$1/tools/_linux_env.sh"; fetch_pinned u "$2" "$3"' _ "$tree" "$local_dir/readonly" "$pin"
pids=()
for i in 1 2 3 4; do FAKE_CURL_DELAY=0.3 fetch "$local_dir/parallel$i" "$pin" & pids+=($!); done
together=0
for pid in "${pids[@]}"; do wait "$pid" || together=1; done
check 'simultaneous downloads of one file all succeed' test "$together" = 0
check 'and leave one valid shared file' same "$dl/$pin"
check 'each with its own valid copy' eval 'for i in 1 2 3 4; do same "$local_dir/parallel$i" || exit 1; done'
check 'no partial file is left' eval 'no_parts "$dl" && no_parts "$local_dir"'
unset UB_DL_CACHE

# --- the AppImage runtime: the pin makes it authentic, the manifest says where it came from
PATCH_DIR=$tree/patches/appimage-runtime
. "$PATCH_DIR/baseline.env"
check 'the reviewed runtime pin is unchanged' test "$RUNTIME_SHA256" = 9e458da0e30e2dd06a206af0f345d98a872bf7c1ce69eba31d44e139488e4ab8
check 'and so are its source and Alpine root' test "$RUNTIME_TAG $RUNTIME_COMMIT $ALPINE_VERSION" = '20251108 dd6cebedcbddde9c82f89b011e8e1d40b6e43868 3.21.0'
# Starts with ":" and holds the type 2 magic at offset 8, so a shell runs it like the real runtime.
printf ':\n#     AI\002\necho "https://github.com/AppImage/type2-runtime/commit/%s+extract-fallback"\n' "${RUNTIME_COMMIT:0:7}" >"$work/reviewed"
{ cat "$work/reviewed"; echo '# built from newer packages'; } >"$work/rebuilt"
sed -i "s/^RUNTIME_SHA256=.*/RUNTIME_SHA256=$(sha_of "$work/reviewed")/" "$PATCH_DIR/baseline.env"
. "$PATCH_DIR/baseline.env"
. "$tree/tools/_linux_env.sh"
{ echo 'AppImage runtime build manifest'; runtime_manifest_pins | sed 's/^runtime: /runtime: runtime-other-x86_64 /'; echo '  musl-1.2.5'; } >"$work/manifest"
# The chroot build needs root and the network, so the copy "builds" $FAKE_BUILT.
sed -i 's|^case "${1:-}" in$|build_runtime() { echo built >>"$FAKE_LOG"; [ -n "${FAKE_BUILT:-}" ] \|\| fail "no build"; mkdir -p "$2"; cp "$FAKE_BUILT" "$1"; chmod 755 "$1"; echo tools >"$2/toolchain.txt"; write_manifest "$1" "$2"; }\n&|' \
    "$tree/tools/build-appimage-runtime.sh"
check 'the build step of the copy is replaced' grep -q '^build_runtime() { echo built' "$tree/tools/build-appimage-runtime.sh"

store="$work/runtime store"
entry=$store/$RUNTIME_SHA256
out="$work/out dir/runtime"
runtime_script() { UB_RUN_ID=test UB_RUNTIME_STORE=$store bash "$tree/tools/build-appimage-runtime.sh" "$out" "$work/runtime-work" 2>&1; }
reviewed() { cmp -s "$1" "$work/reviewed"; }
builds() { grep -c '^built$' "$FAKE_LOG" || true; }
fill_store() { rm -rf "$store"; mkdir -p "$entry"; cp "$1" "$entry/runtime-x86_64"; [[ -z ${2:-} ]] || cp "$2" "$entry/runtime.manifest"; }
fresh() { rm -rf "$work/out dir"; }

fill_store "$work/reviewed" "$work/manifest"
check 'a stored runtime with its manifest is used' runtime_script
check 'and is the reviewed file' reviewed "$out"
check 'with its manifest' cmp -s "$out.manifest" "$work/manifest"
check 'the next run finds it current' eval 'runtime_script | grep -q ": current"'
fresh
fill_store "$work/reviewed"
said=$(runtime_script)
check 'a stored runtime without a manifest is accepted by its SHA-256' reviewed "$out"
check 'with a notice' grep -q 'has no manifest; accepted by its reviewed SHA-256' <<<"$said"
check 'nothing was built so far' test "$(builds)" = 0
for change in 's/^upstream: .*/upstream: other/' 's/^patch: /patch: 0002-/' 's/^alpine: .*/alpine: 3.22.0/' '/^patch: /d' 's/^runtime: .*/runtime: x sha256 '"$wrong"'/' 'd'; do
    fresh
    sed "$change" "$work/manifest" >"$work/other-manifest"
    fill_store "$work/reviewed" "$work/other-manifest"
    said=$(runtime_script)
    check "a runtime whose manifest names something else is refused ($change)" test $? = 1
    check "with the manifest named ($change)" grep -q 'runtime.manifest names other pins' <<<"$said"
    check_not "and nothing is written ($change)" test -e "$out"
    check "the shared entry stays as it was ($change)" cmp -s "$entry/runtime.manifest" "$work/other-manifest"
done
for damage in "$work/rebuilt" /dev/null; do
    fresh
    fill_store "$damage" "$work/manifest"
    check_not "a damaged stored runtime is refused ($(basename "$damage"))" runtime_script
    check_not "and not copied ($(basename "$damage"))" test -e "$out"
done
fresh
rm -rf "$store"
mkdir -p "$entry" "$store/$(sha_of "$work/rebuilt")"
cp "$work/rebuilt" "$store/$(sha_of "$work/rebuilt")/runtime-x86_64"
head -c 9 "$work/reviewed" >"$entry/runtime-x86_64.part.abc123"
check_not 'an unapproved runtime of the store and an interrupted copy are not used' runtime_script
rm "$entry/runtime-x86_64.part.abc123"

given="$work/given runtime"
cp "$work/reviewed" "$given"
check 'ALN_APPIMAGE_RUNTIME gives the reviewed runtime' env ALN_APPIMAGE_RUNTIME="$given" UB_RUN_ID=test UB_RUNTIME_STORE="$store" \
    bash "$tree/tools/build-appimage-runtime.sh" "$out"
check 'which is installed' reviewed "$out"
check 'and kept in the store' reviewed "$entry/runtime-x86_64"
fill_store "$work/rebuilt"
check 'a current runtime repairs a damaged store entry' eval 'runtime_script && reviewed "$entry/runtime-x86_64"'
check_not 'the runtime of another project stays out of it' test -e "$store/$wrong"

rm "$out.stamp"
rm -rf "$store"
cp "$work/rebuilt" "$given"
said=$(ALN_APPIMAGE_RUNTIME="$given" runtime_script)
code=$?
check 'a given runtime with another SHA-256 is refused' eval '[[ $code == 1 ]] && grep -q "not the reviewed $RUNTIME_SHA256" <<<"$said"'
check 'the valid runtime stays' reviewed "$out"
cp "$work/reviewed" "$given"
cp "$work/other-manifest" "$given.manifest"
check_not 'a given runtime with the manifest of another is refused' env ALN_APPIMAGE_RUNTIME="$given" UB_RUN_ID=test bash "$tree/tools/build-appimage-runtime.sh" "$out"
check 'the valid runtime stays then too' reviewed "$out"
said=$(FAKE_BUILT="$work/rebuilt" runtime_script)
check 'a rebuilt runtime with another SHA-256 is refused' grep -q 'the runtime built here has SHA-256' <<<"$said"
check 'the valid runtime survives the rebuild' reviewed "$out"
check_not 'and the store gets nothing' test -e "$entry/runtime-x86_64"
fresh
check 'a rebuilt runtime with the reviewed SHA-256 is used' eval 'FAKE_BUILT="$work/reviewed" runtime_script && reviewed "$out"'
check 'its manifest names the pins' runtime_manifest_ok "$out.manifest"
check 'and both are stored' eval 'reviewed "$entry/runtime-x86_64" && runtime_manifest_ok "$entry/runtime.manifest"'
fresh
check 'a store that cannot be written does not stop the build' env FAKE_BUILT="$work/reviewed" UB_RUN_ID=test \
    UB_RUNTIME_STORE="$work/not-a-folder/store" bash "$tree/tools/build-appimage-runtime.sh" "$out" "$work/runtime-work"
check 'no partial runtime is left' eval 'no_parts "$store" && no_parts "$work/out dir"'

# --- the import for tools\package-release.ps1
import() { UB_RUN_ID=test UB_RUNTIME_STORE=$store UB_WORK=$work/ub-work bash "$tree/tools/import-appimage-runtime.sh" "$@" 2>&1; }
target="$work/import ção/cache/runtime-x86_64"
fill_store "$work/reviewed" "$work/manifest"
check 'the import copies the stored runtime into a new folder' import "$RUNTIME_SHA256" "$target"
check 'which holds the reviewed runtime and its manifest' eval 'reviewed "$target" && cmp -s "$target.manifest" "$work/manifest"'
import "$wrong" "$target" >/dev/null
check 'a SHA-256 that is not the pin of this project is refused' test $? = 2
fill_store "$work/rebuilt" "$work/manifest"
check_not 'a damaged store gives nothing' import "$RUNTIME_SHA256" "$target"
check 'and the valid copy stays' reviewed "$target"
mkdir -p "$work/ub-work/build/appimage"
cp "$work/reviewed" "$work/ub-work/build/appimage/runtime-aln-x86_64"
rm "$target"
cp "$work/other-manifest" "$target.manifest"
check 'the runtime of an earlier package is the next source' eval 'import "$RUNTIME_SHA256" "$target" && reviewed "$target"'
check_not 'without the manifest of the replaced one' test -e "$target.manifest"
fill_store "$work/reviewed" "$work/other-manifest"
rm -rf "$work/ub-work" "$work/import ção"
check_not 'a runtime with the manifest of another is not imported' import "$RUNTIME_SHA256" "$target"
check 'no partial import is left' no_parts "$work"

# --- the release mirror
cat >"$work/bin/uname" <<'EOF'
#!/usr/bin/env bash
[[ $1 == -m ]] && echo x86_64 || echo Linux
EOF
printf '#!/usr/bin/env bash\necho "glibc ${FAKE_GLIBC:-2.31}"\n' >"$work/bin/getconf"
real_rsync=$(command -v rsync || true)
export REAL_RSYNC=$real_rsync
cat >"$work/bin/rsync" <<'EOF'
#!/usr/bin/env bash
mirror=${*: -1}
source=${*: -2:1}
echo "rsync $mirror" >>"$FAKE_LOG"
[[ -z ${FAKE_RSYNC_OFF:-} ]] || exit 1
if [[ -n $REAL_RSYNC ]]; then "$REAL_RSYNC" "$@" || exit; else mkdir -p "$mirror" && cp -r "$source/tools" "$source/packaging" "$source/CMakeLists.txt" "$mirror"; fi
cat >"$mirror/tools/package-linux.sh" <<'PACKAGE'
echo "package $PWD $*" >>"$FAKE_LOG"
[[ -z ${FAKE_PACKAGE_EXIT:-} ]] || exit "$FAKE_PACKAGE_EXIT"
name=AlienationPC-v9.9.9-x86_64
mkdir -p "dist/$name-symbols"
echo image >"dist/$name.AppImage"
(cd dist && sha256sum "$name.AppImage" >"$name.AppImage.sha256")
PACKAGE
EOF
chmod +x "$work"/bin/*
release() { bash "$tree/tools/package-release-linux.sh" "$@" 2>&1; }
mirror_of_last_run() { sed -n 's/^rsync //p' "$FAKE_LOG" | tail -1; }
export FAKE_UB_RUN=/nonexistent

check 'an old distribution without ub-run still builds in its own cache' release
check 'at the earlier default folder' test "$(mirror_of_last_run)" = "$HOME/.cache/alienation-pc-build/"
check 'and the AppImage reaches dist' test -s "$tree/dist/AlienationPC-v9.9.9-x86_64.AppImage" -a -s "$tree/dist/AlienationPC-v9.9.9-x86_64.AppImage.sha256"
mkdir -p "$work/ub/aln/release/logs" "$tree/game/prepared" "$tree/user"
touch "$work/ub/aln/release/.ub-lastuse" "$tree/game/prepared/eboot.bin" "$tree/user/alienation.ini"
echo old >"$work/ub/aln/release/removed-from-the-checkout.txt"
check 'inside ub-run the mirror is UB_WORK' env UB_RUN_ID=1 UB_WORK="$work/ub/aln/release" bash "$tree/tools/package-release-linux.sh" --clean --skip-build
check 'the mirror is that folder' test "$(mirror_of_last_run)" = "$work/ub/aln/release/"
check 'the options reach tools/package-linux.sh' eval 'grep "^package " "$FAKE_LOG" | tail -1 | grep -q -- "--clean --skip-build$"'
if [[ -n $real_rsync ]]; then
    check 'the last use ub-gc reads is kept' test -e "$work/ub/aln/release/.ub-lastuse"
    check_not 'a file removed from the checkout goes' test -e "$work/ub/aln/release/removed-from-the-checkout.txt"
    check_not 'game and user data are not mirrored' test -e "$work/ub/aln/release/game" -o -e "$work/ub/aln/release/user"
else
    echo 'skipped: rsync is not installed here, so its deletions and exclusions are only read from the script'
    check 'the mirror keeps the last use ub-gc reads and leaves game and user data out' eval \
        'grep -A3 "^rsync .*--delete" "$tree/tools/package-release-linux.sh" | tr "\n" " " | grep -q -- "/game. .*/user. .*/.ub-lastuse"'
fi
mkdir -p "$work/hand made"
check 'ALN_WSL_BUILD_DIR comes first' env ALN_WSL_BUILD_DIR="$work/hand made" UB_RUN_ID=1 UB_WORK="$work/ub/aln/release" bash "$tree/tools/package-release-linux.sh"
check 'and names the mirror' test "$(mirror_of_last_run)" = "$work/hand made/"
check 'an earlier mirror is used again' env ALN_WSL_BUILD_DIR="$work/hand made" bash "$tree/tools/package-release-linux.sh"
FAKE_PACKAGE_EXIT=5 release >/dev/null
check 'a failed package keeps its exit code' test $? = 5

before=$(grep -c '^rsync ' "$FAKE_LOG")
mkdir -p "$work/other files" "$work/clone"
echo keep >"$work/other files/keep.txt"
cp "$tree/CMakeLists.txt" "$work/clone/"
echo 'gitdir: elsewhere' >"$work/clone/.git"
for folder in / "$HOME" "$work" "$tree" "$tree/build" "$work/other files" "$work/clone" "$work/clone/.git/mirror"; do
    said=$(FAKE_RSYNC_OFF=1 ALN_WSL_BUILD_DIR=$folder release)
    check "the mirror cannot be '${folder#"$work"}'" grep -qE '^ERROR: .* (cannot be the build folder|holds other files)' <<<"$said"
done
rm "$work/clone/.git"
said=$(FAKE_RSYNC_OFF=1 FAKE_GLIBC=2.39 ALN_WSL_BUILD_DIR="$work/never" release)
check 'a newer glibc than the 2.31 baseline is refused' grep -q 'has glibc 2.39; the AppImage is built on Ubuntu 20.04 (glibc 2.31)' <<<"$said"
check_not 'before anything is created' test -e "$work/never"
check 'a refused run mirrors nothing' test "$(grep -c '^rsync ' "$FAKE_LOG")" = "$before"
check 'and keeps the files there' test -s "$work/other files/keep.txt"
check 'the packager keeps the baseline' grep -qx 'max_glibc=2.31' "$root/tools/package-linux.sh"

# --- the test targets of one issue (tools/test.ps1 -Issue); the fake ninja plans FAKE_STALE, tools/build.sh is replaced
targets_build=$tree/build/cmake/linux
mkdir -p "$targets_build/bin" "$work/targets tmp"
cat >"$work/bin/ninja" <<'EOF'
#!/usr/bin/env bash
echo "ninja $*" >>"$FAKE_LOG"
[[ " $* " == *' -n '* ]] || exit 0
[[ -z ${FAKE_REGENERATE:-} ]] || echo '[0/1] Re-running CMake...'
for target in ${FAKE_STALE:-}; do echo "[1/1] Linking CXX executable bin/$target"; done
EOF
cat >"$targets_build/bin/aln-good-tests" <<'EOF'
#!/usr/bin/env bash
[[ ${1:-} != --slow ]] || { sleep 20; exit 0; }
own=$([[ $HOME/ == "$FAKE_TMP"/* && $PWD == "$TMPDIR" && $TMPDIR/ == "$FAKE_TMP"/* ]] && echo own)
echo "<$*><${DISPLAY-none}><$SDL_VIDEODRIVER><$own><$(ls -A)>"
echo '5 checks, 0 failures'
exit "${FAKE_TEST_EXIT:-0}"
EOF
cp "$targets_build/bin/aln-good-tests" "$targets_build/bin/aln-old-tests"
cp "$tree/tools/build.sh" "$work/build.sh"
cat >"$tree/tools/build.sh" <<'EOF'
#!/usr/bin/env bash
printf '<%s>' build "$@"
echo
exit "${FAKE_BUILD_EXIT:-0}"
EOF
chmod +x "$work/bin/ninja" "$targets_build/bin/aln-good-tests" "$targets_build/bin/aln-old-tests"
targets() { FAKE_UB_RUN=/nonexistent FAKE_TMP="$work/targets tmp" TMPDIR="$work/targets tmp" bash "$tree/tools/test-linux-targets.sh" "$@" 2>&1; }
states() { grep '^@@aln-linux ' <<<"$1" | cut -d' ' -f2- | tr '\n' ','; }

said=$(targets check aln-good-tests)
check 'without a configured build folder no binary is trusted' test "$(states "$said")" = 'aln-good-tests unplanned,'
echo '# stand-in' >"$targets_build/build.ninja"
: >"$FAKE_LOG"
said=$(FAKE_STALE='aln-old-tests aln-unasked-tests' targets check aln-good-tests aln-old-tests aln-none-tests)
code=$?
check 'check names the current, stale and missing targets' test "$code $(states "$said")" = '0 aln-good-tests current,aln-old-tests stale,aln-none-tests missing,'
check_not 'and builds nothing' eval 'grep "^ninja " "$FAKE_LOG" | grep -vE -- " -n | build\.ninja$"'
said=$(FAKE_REGENERATE=1 targets check aln-good-tests)
check 'a plan that would only run CMake again is no answer' test "$(states "$said")" = 'aln-good-tests unplanned,'
said=$(targets build aln-good-tests aln-old-tests)
check 'build passes only these targets to tools/build.sh, without the network' test "$? $(head -1 <<<"$said")" = \
    '0 <build><--no-fetch><--target><aln-good-tests><--target><aln-old-tests>'
said=$(FAKE_BUILD_EXIT=3 FAKE_STALE=aln-good-tests targets build --jobs 2 --fetch aln-good-tests)
check 'a failed build keeps its exit code and its states' test "$? $said" = \
    $'3 <build><--jobs><2><--target><aln-good-tests>\n@@aln-linux aln-good-tests stale'
said=$(DISPLAY=:0 targets run 30 aln-good-tests --part 'a b')
check 'run gives the program its arguments, a folder and home of its own and no display' test "$? $said" = \
    $'0 <--part a b><none><dummy><own><>\n5 checks, 0 failures'
FAKE_TEST_EXIT=4 targets run 30 aln-good-tests >/dev/null
check 'and returns its exit code' test $? = 4
said=$(targets run 1 aln-good-tests --slow)
check 'a program that does not end is stopped' test "$? $said" = '124 TIMEOUT: stopped after 1 s'
check 'nothing is left of these runs' test -z "$(ls -A "$work/targets tmp")"
targets run 30 aln-none-tests >/dev/null
check 'a missing program is an error' test $? = 1
targets check alienation >/dev/null
check 'only test targets are accepted' test $? = 1
for args in '' check build 'run aln-good-tests' 'build --clean aln-good-tests'; do
    targets $args >/dev/null
    check "'$args' is refused with the usage" test $? = 2
done
cp "$work/build.sh" "$tree/tools/build.sh"
rm "$work/bin/ninja"
FAKE_UB_RUN=/nonexistent bash "$tree/tools/build.sh" --target aln-good-tests --test >/dev/null 2>&1
check 'tools/build.sh does not mix --target with --test' test $? = 2

# --- the shared environment
guard=$(sed -n '/^if \[\[ ${WSL_DISTRO_NAME:-} == UbuntuBuild/,/^fi$/p' "$root/packaging/linux/ci-deps.sh")
first_change=$(grep -nE '^\[\[ \$\(id -u\)|apt-get|^work=' "$root/packaging/linux/ci-deps.sh" | head -1 | cut -d: -f1)
guarded() { WSL_DISTRO_NAME=$1 UB_FORCE_SETUP=${2:-} bash -c "$guard"$'\necho continued'; }
check 'ci-deps.sh has the UbuntuBuild guard before its first change' test "$(grep -n 'WSL_DISTRO_NAME' "$root/packaging/linux/ci-deps.sh" | head -1 | cut -d: -f1)" -lt "$first_change"
check 'ci-deps.sh changes nothing in UbuntuBuild' eval '[[ $(guarded UbuntuBuild) == *"provisioned once for all projects"* && $(guarded UbuntuBuild) != *continued* ]]'
check 'and still prepares another distribution' test "$(guarded Other)" = continued
check 'only UB_FORCE_SETUP=1 overrides it' eval '[[ $(guarded UbuntuBuild 1) == continued && $(guarded UbuntuBuild 0) != *continued* ]]'
check 'the release environment is Ubuntu 20.04' eval 'grep -q "VERSION_ID == 20.04" "$root/packaging/linux/ci-deps.sh" && grep -q "VERSION_ID == 20.04" "$root/packaging/linux/test-deps.sh"'

mkdir -p "$work/node/node-x/bin"
printf '#!/usr/bin/env bash\necho v22.23.5\n' >"$work/node/node-x/bin/node"
chmod +x "$work/node/node-x/bin/node"
tar -cJf "$FAKE_REMOTE" -C "$work/node" node-x
sed -i "s/^NODE_SHA256=.*/NODE_SHA256=$(sha_of "$FAKE_REMOTE")/" "$tree/packaging/linux/test-deps.sh"
cat >"$work/bin/python3.12" <<'EOF'
#!/usr/bin/env bash
echo "python3.12 $*" >>"$FAKE_LOG"
mkdir -p "$3/bin" && printf '#!/usr/bin/env bash\nexit 0\n' >"$3/bin/python" && chmod +x "$3/bin/python"
EOF
chmod +x "$work/bin/python3.12"
: >"$FAKE_LOG"
tools_dir="$work/project cache/test-tools"
check 'test-deps.sh prepares the test tools in UbuntuBuild' env WSL_DISTRO_NAME=UbuntuBuild UB_RUN_ID=1 UB_PROJECT_CACHE="$work/project cache" \
    UB_DL_CACHE="$dl" bash "$tree/packaging/linux/test-deps.sh" "$tree"
check 'in the cache of this project' test -x "$tools_dir/node/bin/node" -a -x "$tools_dir/venv/bin/python"
check_not 'with no package or shared tool changed' grep -qE '^(apt|apt-get|dpkg-reconfigure|update-alternatives|add-apt-repository|sudo|ln) ' "$FAKE_LOG"
check_not 'and nothing in the checkout' test -e "$tree/.venv"
printf '#!/usr/bin/env bash\necho "npm $*" >>"$FAKE_LOG"\nmkdir -p "$3/node_modules/wrangler/bin" && : >"$3/node_modules/wrangler/bin/wrangler.js"\n' >"$work/bin/npm"
chmod +x "$work/bin/npm"
check 'test-deps.sh --wrangler adds the Wrangler of the workerd suite' env WSL_DISTRO_NAME=UbuntuBuild UB_RUN_ID=1 UB_PROJECT_CACHE="$work/project cache" \
    UB_DL_CACHE="$dl" bash "$tree/packaging/linux/test-deps.sh" --wrangler "$tree"
check 'at its pinned version' grep -q '^npm install --prefix .* wrangler@4\.160\.1$' "$FAKE_LOG"
check 'where the tests look for it' test "$(UB_PROJECT_CACHE="$work/project cache" bash -c '. "$1" && find_linux_wrangler && echo "$WRANGLER_JS"' x "$tree/tools/_linux_env.sh")" = \
    "$tools_dir/wrangler/node_modules/wrangler/bin/wrangler.js"
# --- which Node.js the Linux tests take: only programs below $work are seen here, whatever this machine has
find_node() { # program folders...
    (
        set -euo pipefail
        for folder in "$@"; do PATH=$folder:$PATH; done
        UB_PROJECT_CACHE=${NODE_CACHE:-}
        . "$tree/tools/_linux_env.sh"
        type() { builtin type "$@" | grep -F -- "$work/"; }
        [[ -z ${FAKE_HANG:-} ]] || timeout() { return 124; }
        if find_linux_node; then echo "found $NODE"; else echo "$NODE_PROBLEM"; exit 1; fi
    ) 2>&1
}
fake_node() { # folder answer [command]
    mkdir -p -- "$1"
    printf '#!/usr/bin/env bash\n[[ $1 != --version ]] || { echo "v%s"; exit 0; }\n[[ $1 != -p ]] || { echo "%s"; exit 0; }\n%s\n' "${2#* }" "$2" "${3:-}" >"$1/node"
    chmod +x -- "$1/node"
}
good="$work/node ção 日本/good" old="$work/node ção 日本/old" bad="$work/node ção 日本/bad" own="$work/node ção 日本/project cache"
fake_node "$good" 'linux 22.13.0'
fake_node "$old" 'linux 22.12.9'
fake_node "$own/test-tools/node/bin" 'linux 22.23.5'
check 'a current Node.js of PATH is taken, in a folder with spaces and other letters' test "$(find_node "$good")" = "found $good/node"
check 'the one prepared for this project comes first' test "$(NODE_CACHE=$own find_node "$good")" = "found $own/test-tools/node/bin/node"
said=$(find_node)
check 'without any the reason says where it was looked for' test "$? $said" = '1 Node.js 22.13 or later for Linux was not found: none in PATH'
said=$(NODE_CACHE=$work/empty find_node)
check 'also in the cache of the project' test "$said" = 'Node.js 22.13 or later for Linux was not found: none in PATH or in the UbuntuBuild cache of this project'
said=$(find_node "$old")
check 'an old one is named with its version' test "$? $said" = "1 Node.js 22.13 or later for Linux was not found: $old/node is version 22.12"
check 'and passed over for a later folder of PATH' test "$(find_node "$good" "$old")" = "found $good/node"
for version in 'linux 23.0.0' 'linux 100.1.0'; do
    fake_node "$bad" "$version"
    check "$version is late enough" test "$(find_node "$bad")" = "found $bad/node"
done
for version in 'linux 9.99.0' 'linux 21.99.0'; do
    fake_node "$bad" "$version"
    check "$version is not" eval '[[ $(find_node "$bad") == *"$bad/node is version "* ]]'
done
fake_node "$bad" 'win32 24.1.0'
check 'a Node.js of Windows behind a Linux name is refused' eval '[[ $(find_node "$bad") == *"$bad/node runs on win32, not on Linux" ]]'
fake_node "$bad" 'unexpected'
check 'and one that does not tell its version' eval '[[ $(find_node "$bad") == *"$bad/node does not tell its version" ]]'
printf '#!/usr/bin/env bash\necho "error while loading shared libraries" >&2\nexit 127\n' >"$bad/node"
check 'one that does not start is named with its exit code and message' eval '[[ $(find_node "$bad") == *"$bad/node does not start (exit code 127: error while loading shared libraries)" ]]'
check 'one that does not answer is left after its time' eval '[[ $(FAKE_HANG=1 find_node "$bad") == *"$bad/node did not answer within 20 s" ]]'
rm "$bad/node"
printf 'MZ\0\0' >"$bad/node.exe"
chmod +x "$bad/node.exe"
said=$(find_node "$bad")
check 'node.exe of the Windows PATH is refused as what it is' eval '[[ $said == *"$bad/node"*" is a Windows program"* ]]'
check 'and does not hide one of Linux' test "$(find_node "$good" "$bad")" = "found $good/node"
printf '#!/usr/bin/env bash\nexit 1\n' >"$own/test-tools/node/bin/node"
check 'a broken one of the project does not hide a good one of PATH' test "$(NODE_CACHE=$own find_node "$good")" = "found $good/node"

# --- tools/test-linux-targets.sh prepares it and runs the test files of the Worker with it
mkdir -p "$tree/server/lobby/test"
echo '// stand-in' >"$tree/server/lobby/test/sample.test.js"
fake_node "$work/node/node-x/bin" 'linux 22.23.5' 'echo "<$*><${PWD##*/}><${ALN_TEST_LOBBY-none}>"; exit "${FAKE_NODE_EXIT:-0}"'
tar -cJf "$FAKE_REMOTE" -C "$work/node" node-x
sed -i "s/^NODE_SHA256=.*/NODE_SHA256=$(sha_of "$FAKE_REMOTE")/" "$tree/packaging/linux/test-deps.sh"
sed -i "s|< <(type -aP node node.exe)|< <(type -aP node node.exe \| grep -F -- \"$work/\")|" "$tree/tools/_linux_env.sh"
nodejs_cache="$work/nodejs project cache" nodejs_dl="$work/nodejs shared cache"
nodejs() { env -i PATH="$PATH" HOME="$HOME" LC_ALL=C.UTF-8 FAKE_LOG="$FAKE_LOG" FAKE_REMOTE="$FAKE_REMOTE" FAKE_CURL_CUT="${FAKE_CURL_CUT:-}" \
    FAKE_NODE_EXIT="${FAKE_NODE_EXIT:-0}" FAKE_UB_RUN=/nonexistent WSL_DISTRO_NAME=UbuntuBuild UB_RUN_ID=1 UB_PROJECT_CACHE="$nodejs_cache" \
    UB_DL_CACHE="$nodejs_dl" TMPDIR="$work/targets tmp" bash "$tree/tools/test-linux-targets.sh" "$@" 2>&1; }
: >"$FAKE_LOG"
said=$(nodejs node 30 server/lobby/test/sample.test.js)
check 'without Node.js a test file of the Worker fails and names what prepares it' eval \
    '[[ $said == "ERROR: Node.js 22.13 or later for Linux was not found: "*"nodejs --fetch prepares it)" ]]'
nodejs node 30 server/lobby/test/sample.test.js >/dev/null
check 'with an error of its own' test $? = 1
said=$(nodejs nodejs)
check 'the preparation stops when the shared cache has no Node.js' eval '[[ $said == *"is not in the download cache"* && $(tail -1 <<<"$said") == "@@aln-linux nodejs missing" ]]'
nodejs nodejs >/dev/null
check 'with an error' test $? = 1
check 'and without the network' test "$(downloads)" = 0
FAKE_CURL_CUT=1 nodejs nodejs --fetch >/dev/null
check 'a cut download prepares nothing' test "$? $(find "$nodejs_cache" "$nodejs_dl" -type f 2>/dev/null | wc -l)" = '1 0'
: >"$FAKE_LOG"
said=$(nodejs nodejs --fetch)
check '--fetch downloads it once' test "$? $(downloads) $(tail -2 <<<"$said" | tr '\n' ',')" = \
    "0 1 Node.js v22.23.5: $nodejs_cache/test-tools/node/bin/node,@@aln-linux nodejs current,"
check 'and leaves the Python environment alone' eval '! grep -q "^python3" "$FAKE_LOG" && [[ ! -e $nodejs_cache/test-tools/venv ]]'
said=$(nodejs node 30 server/lobby/test/sample.test.js)
check 'the test file then runs with it, in the folder of the Worker' test "$? $said" = '0 <--no-warnings --test-reporter=spec test/sample.test.js><lobby><none>'
FAKE_NODE_EXIT=5 nodejs node 30 server/lobby/test/sample.test.js >/dev/null
check 'and its exit code is kept' test $? = 5
nodejs nodejs >/dev/null
check 'a prepared Node.js is used again' test "$? $(downloads)" = '0 1'
rm -r "$nodejs_cache"
nodejs nodejs >/dev/null
check 'a lost one comes back from the shared cache without the network' test "$? $(downloads) $("$nodejs_cache/test-tools/node/bin/node" --version)" = '0 1 v22.23.5'
fake_node "$nodejs_cache/test-tools/node/bin" 'linux 22.14.0'
printf 'other bytes' >"$FAKE_REMOTE"
FAKE_UB_RUN=/nonexistent UB_RUN_ID=1 UB_PROJECT_CACHE="$nodejs_cache" UB_DL_CACHE="$work/none" bash "$tree/packaging/linux/test-deps.sh" --node-only "$tree" >/dev/null 2>&1
check 'a failed preparation keeps the one that is there' test "$? $("$nodejs_cache/test-tools/node/bin/node" --version)" = '1 v22.14.0'
check 'nothing unfinished is left' no_parts "$nodejs_cache"
check_not 'and no package, shared tool or link was changed' grep -qE '^(apt|apt-get|dpkg-reconfigure|update-alternatives|add-apt-repository|sudo|ln) ' "$FAKE_LOG"
for args in '--offline x' '--node-only' '--node-only --unknown x' 'x y'; do
    FAKE_UB_RUN=/nonexistent bash "$tree/packaging/linux/test-deps.sh" $args >/dev/null 2>&1
    check "test-deps.sh refuses '$args'" test $? = 1
done
check 'tools/build.sh --test looks for Node.js the same way' eval 'grep -q "^    find_linux_node || absent+=" "$root/tools/build.sh" && ! grep -q "command -v node" "$root"/tools/*.sh'

# --- which interpreter the Python suites take, and what is said when there is none
find_python() { # cache folder
    (
        set -euo pipefail
        UB_PROJECT_CACHE=$1 ALN_TEST_PYTHON='' ALN_WSL_BUILD_DIR="$work/no mirror"
        . "$tree/tools/_linux_env.sh"
        if find_linux_python "$work/no checkout"; then echo "found $PYTHON"; else echo "$PYTHON_PROBLEM"; exit 1; fi
    ) 2>&1
}
said=$(find_python "$work/no cache")
check 'without the Python environment the reason says so' test "$? $said" = '1 the Python environment with cryptography, pillow and numpy was not found'
check 'the one test-deps.sh prepared is taken' test "$(find_python "$work/project cache")" = "found $tools_dir/venv/bin/python"
broken="$work/broken cache"
mkdir -p "$broken/test-tools/venv/bin" && printf '#!/usr/bin/env bash\nexit 1\n' >"$broken/test-tools/venv/bin/python" && chmod +x "$broken/test-tools/venv/bin/python"
said=$(find_python "$broken")
check 'one without its packages is named' eval '[[ $said == "$broken/test-tools/venv/bin/python cannot import "* ]]'
# --- tools/build.sh --test says what is missing before it builds anything
: >"$FAKE_LOG"
said=$(cd "$tree" && env -u ALN_TEST_PYTHON FAKE_UB_RUN=/nonexistent WSL_DISTRO_NAME=UbuntuBuild UB_RUN_ID=1 UB_PROJECT_CACHE="$work/no cache" \
    ALN_WSL_BUILD_DIR="$work/no mirror" bash "$tree/tools/build.sh" --test 2>&1)
check 'a missing dependency ends the run' test $? != 0
check 'is named with what prepares it' eval '[[ $said == *"MISSING: the Python environment"*"packaging/linux/test-deps.sh"* ]]'
check_not 'and nothing was built' grep -q '^ninja ' "$FAKE_LOG"

# --- each lobby is new: nothing of one suite reaches the next, and a lobby that does not start is no lobby
printf '#!/usr/bin/env bash\ncase $* in *createServer*) echo 1 ;; *randomBytes*) echo abc ;; *) [[ -z ${FAKE_LOBBY_DIES:-} ]] || exit 1; exec sleep 30 ;; esac\n' >"$work/bin/lobby-node"
printf '#!/usr/bin/env bash\n[[ -z ${FAKE_LOBBY_DIES:-} ]]\n' >"$work/bin/lobby-curl"
chmod +x "$work/bin/lobby-node" "$work/bin/lobby-curl"
lobbies() {
    (
        set -euo pipefail
        . "$tree/tools/_linux_env.sh"
        node() { exec "$work/bin/lobby-node" "$@"; }
        curl() { "$work/bin/lobby-curl" "$@"; }
        lobby_pid=
        start_test_lobby "$tree" "$work/lobby.log"
        first=$lobby_pid
        stop_test_lobby
        ! kill -0 "$first" 2>/dev/null || { echo 'the first lobby is still running'; exit 1; }
        [[ -z ${ALN_TEST_LOBBY:-} && -z ${ALN_TEST_ADMIN_TOKEN:-} ]] || { echo 'its address is still set'; exit 1; }
        start_test_lobby "$tree" "$work/lobby.log"
        [[ $lobby_pid != "$first" && $ALN_TEST_LOBBY == ws://127.0.0.1:1/ ]] || { echo 'no new lobby'; exit 1; }
        stop_test_lobby
        ! FAKE_LOBBY_DIES=1 start_test_lobby "$tree" "$work/lobby.log" || { echo 'a dead lobby was taken'; exit 1; }
        [[ -z ${lobby_pid:-} ]] && echo alone
    ) 2>&1
}
check 'every suite gets a lobby of its own' test "$(lobbies)" = alone
check 'tools/build.sh gives one to each suite that needs a lobby' eval \
    'grep -q "do lobby_suite \"\$t\" \"\$build_dir/bin/\$t\"; done" "$root/tools/build.sh" && ! grep -q "server/lobby/local/server.js" "$root/tools/build.sh"'
check_not 'no script upgrades or removes packages, or stops a distribution' grep -nE \
    'apt(-get)? +(-[^ ]+ +)*(upgrade|dist-upgrade|full-upgrade|remove|purge|autoremove)|wsl(\.exe)? +--(shutdown|terminate|unregister|import|install)' \
    "$root"/tools/*.sh "$root"/tools/*.ps1 "$root"/packaging/linux/*.sh
check_not 'only ci-deps.sh selects the default compiler' grep -n 'update-alternatives' "$root"/tools/*.sh "$root/packaging/linux/test-deps.sh"
check_not 'no script writes below the shared folders by name' grep -n '/var/lib/ubuntu-build' "$root"/tools/*.sh "$root"/tools/*.ps1 "$root"/packaging/linux/*.sh

# --- what a release may name of the build machine: tools/package-linux.sh --verify on a made AppDir, built by root
appdir="$work/release AppDir"
texts=usr/share/licenses/AlienationPC
notes=$appdir/$texts
cp "$root/recomplauncher.json" "$tree/"
cat >"$work/bin/readelf" <<'EOF'
#!/usr/bin/env bash
case "$1 ${!#}" in
    -d*/usr/bin/alienation) echo ' 0x000000000000000f (RPATH) Library rpath: [$ORIGIN/../lib]'
        printf ' 0x0000000000000001 (NEEDED) Shared library: [%s]\n' libbundled.so.1 libstdc++.so.6 libc.so.6 ${FAKE_NEEDED:-} ;;
    -d*) echo " 0x000000000000000f (RPATH) Library rpath: [${FAKE_RPATH:-\$ORIGIN}]" ;;
    -h*) printf '  Start of section headers:          %s (bytes into file)\n  Size of section headers:           8 (bytes)\n  Number of section headers:         2\n' "${FAKE_SECTIONS:-0}" ;;
    -S*) echo '  [ 1] .digest_md5       PROGBITS        0000000000000000 000010 000010 00  WA  0   0  1' ;;
esac
EOF
printf '#!/usr/bin/env bash\necho "ldd $*" >>"$FAKE_LOG"\necho "not a dynamic executable"\n' >"$work/bin/ldd"
cat >"$work/bin/unsquashfs" <<'EOF'
#!/usr/bin/env bash
echo "unsquashfs $*" >>"$FAKE_LOG"
while (($#)); do [[ $1 == -dest ]] && dest=$2; shift; done
cp -r "$FAKE_IMAGE" "$dest"
EOF
chmod +x "$work/bin/readelf" "$work/bin/ldd" "$work/bin/unsquashfs"
# A Windows drive gives every file of the checkout the executable bit: the made AppDir takes no mode from it.
chmod 755 "$tree/recomplauncher.json"
umask 022
new_appdir() { # scenario
    local leaf
    scenario=${1-} said='' status=''
    rm -rf "$appdir"
    for leaf in AppRun {,usr/share/applications/}io.github.saulob.alienation_pc.desktop \
        usr/share/metainfo/io.github.saulob.alienation_pc.appdata.xml {,usr/share/icons/hicolor/256x256/apps/}alienation-pc.png \
        usr/bin/alienation usr/bin/assets/launcher/{header-art,sponsor-heart}.png usr/lib/libbundled.so.1 \
        usr/lib/compat/libstdc++.so.6 \
        usr/share/licenses/AlienationPC/{THIRD-PARTY-LICENSES.txt,NotoSansTC/LICENSE-NotoSansTC.txt} \
        usr/share/licenses/AlienationPC/{boost,robin-map,VulkanMemoryAllocator,vulkan-headers,compiler-rt}/LICENSE \
        usr/share/doc/AlienationPC/README.txt; do
        mkdir -p "$(dirname -- "$appdir/$leaf")" && echo placeholder >"$appdir/$leaf"
    done
    command -p install -m 644 "$tree/recomplauncher.json" "$appdir/recomplauncher.json"
    chmod 755 "$appdir/AppRun" "$appdir/usr/bin/alienation" "$appdir/usr/lib/libbundled.so.1" "$appdir/usr/lib/compat/libstdc++.so.6"
    command -p ln -s alienation-pc.png "$appdir/.DirIcon" 2>/dev/null
    printf '%s (made 1.0)\n  Licence text: x\n' libbundled.so.1 libstdc++.so.6 >"$notes/SYSTEM-PACKAGES.txt"
    echo '    <release version="9.9.9" date="2026-01-01"/>' >"$appdir/usr/share/metainfo/io.github.saulob.alienation_pc.appdata.xml"
}
verify() { HOME=$1 UB_RUN_ID=test bash "$tree/tools/package-linux.sh" --verify "$appdir" 2>&1; }
run_verify() { said=$(verify "$1"); status=$?; }
refused() { grep -qF -- "local path or stale name '$2' in $1" <<<"$said"; }
outcome() { # exit-code problems
    [[ $status == "$1" && $(problems_found) == "$2" ]] ||
        { echo "expected exit code $1 with $2 problem(s), got exit code $status with $(problems_found)"; return 1; }
}

report=$(scenario='a made one' status=1 said=$'  unexpected file: x\nERROR: release check failed (1 problem(s))'
    check 'never holds' outcome 0 0)
check 'a failed check names its scenario, both outcomes and what the verifier said' eval '[[ $report == "FAIL: never holds"* &&
    $report == *"expected exit code 0 with 0 problem(s), got exit code 1 with 1"*"scenario: a made one"*"unexpected file: x"* ]]'
new_appdir 'the made AppDir as it is'
run_verify /root
check 'the made AppDir passes as it is' outcome 0 0

# The folder names the launcher removes from logs, as they lie in its read-only data.
linked=$(tr -d '\r' <"$root/launcher/log_scrubber.cpp" | grep -E '^constexpr std::string_view k(Profile|LinkedPlayer)Roots\[\]' |
    grep -o '"[^"]*"' | tr -d '"')
check 'the launcher names /var/roothome/' grep -qx '/var/roothome/' <<<"$linked"
new_appdir 'the names the launcher removes, built by root'
printf '%s\0' $linked >"$appdir/usr/bin/alienation"
run_verify /root
check 'an executable holding them is clean when root built it' test "$status ${said##*$'\n'}" = '0 AppDir is clean'

new_appdir 'real paths of the build machine'
declare -A homes=([source]='/root/.cargo/registry/src/lib.rs' [ended]='/root\0next' [last]='built in /root' [quoted]='HOME="/root"'
    [sibling]='/root-old/notes' [dotted]='/root.cache/x' [beside]='/var/roothome/\0/root/x')
declare -A stale=([checkout]="$tree/gpu/file.cpp" [editor]=VisualStudio [debug]="DEBUG_"'SAULO' [old]=gow3 [title]='God of War'
    [research]=referencias-ps4)
for name in "${!homes[@]}"; do printf '%b' "${homes[$name]}" >"$notes/$name"; done
for name in "${!stale[@]}"; do printf '%s' "${stale[$name]}" >"$notes/$name"; done
printf '%s\0' $linked >"$notes/launcher"
printf '/srv/rootfs\0/rootless\0rootabaga' >"$notes/words"
run_verify /root
check 'real paths stop the release' test "$status" = 1
for name in "${!homes[@]}"; do check "the home of the build machine is refused: $name" refused "$texts/$name" /root; done
for name in "${!stale[@]}"; do
    needle=${stale[$name]}
    [[ $name != checkout ]] || needle=$tree
    check "still refused: $name" refused "$texts/$name" "$needle"
done
check 'and nothing else: longer names that only begin like the home folder pass' outcome 1 $((${#homes[@]} + ${#stale[@]}))

for leaf in usr/bin/alienation usr/lib/libbundled.so.1; do
    new_appdir "a source path in $leaf"
    printf '%s\0' $linked /root/.cargo/registry/src/zlib/inflate.c >"$appdir/$leaf"
    run_verify /root
    check "a source path of a built-in dependency is refused in $leaf, beside those names" refused "$leaf" /root
    check "$leaf: and nothing else" outcome 1 1
done

new_appdir 'a HOME ending in a slash'
printf '/root/.config' >"$notes/slash"
run_verify /root/
check 'a HOME ending in a slash is the same folder' refused "$texts/slash" /root
check 'and is the only problem' outcome 1 1
new_appdir 'a home folder with accents and pattern characters'
printf '/home/José a.b+c (1)/x' >"$notes/exact"
printf '/home/José aXb+c (1)/x' >"$notes/other"
run_verify '/home/José a.b+c (1)'
check 'a home folder with accents and pattern characters is found' refused "$texts/exact" '/home/José a.b+c (1)'
check 'and only as it is written' outcome 1 1

new_appdir 'a game file, symbols, a changed manifest and no AppRun'
echo x >"$appdir/usr/bin/eboot.bin"
echo x >"$appdir/usr/bin/alienation.debug"
echo x >>"$appdir/recomplauncher.json"
rm "$appdir/AppRun"
run_verify /root
for reason in 'forbidden name: usr/bin/eboot.bin' 'forbidden file type: usr/bin/alienation.debug' 'recomplauncher.json differs' 'missing: AppRun'; do
    check "the other protections stay: $reason" grep -qF -- "$reason" <<<"$said"
done
check 'the other protections stay: and nothing else' outcome 1 7

# The packager runs on Linux only, and under MSYS the many processes of these cases take minutes.
if [[ $OSTYPE == linux* ]]; then
# --- only the declared files, each in its place, without secrets and with a recorded origin
problem_is() { # description expected-problem [count]
    check "$1: $2" grep -qxF -- "  $2" <<<"$said"
    check "$1: and nothing else" outcome 1 "${3:-1}"
}
declare -A extra=(['a tool in the root']=helper ['a second program']=usr/bin/helper ['a script beside the program']=usr/bin/run.sh
    ['another image of the launcher']=usr/bin/assets/launcher/other.png ['a file in a new folder']=opt/tool
    ['another document']=usr/share/doc/AlienationPC/NOTES.txt ['a hidden file']=usr/lib/.cache
    ['a library without the name of one']=usr/lib/plugin ['another library in compat']=usr/lib/compat/libother.so.1)
record_origin() { printf '%s (made 1.0)\n' "$1" >>"$notes/SYSTEM-PACKAGES.txt"; }
for name in "${!extra[@]}"; do
    new_appdir "$name"
    mkdir -p "$(dirname -- "$appdir/${extra[$name]}")" && echo placeholder >"$appdir/${extra[$name]}"
    record_origin "${extra[$name]##*/}"
    run_verify /root
    check "$name is refused" grep -qxF -- "  unexpected file: ${extra[$name]}" <<<"$said"
    check "$name: and nothing else" outcome 1 1
done
new_appdir 'a library the system provides'
echo placeholder >"$appdir/usr/lib/libvulkan.so.1"
record_origin libvulkan.so.1
run_verify /root
check 'a library the system provides is refused' grep -qxF '  unexpected file: usr/lib/libvulkan.so.1' <<<"$said"
check 'a library the system provides: and nothing else' outcome 1 1

new_appdir 'a library nobody recorded'
echo placeholder >"$appdir/usr/lib/libnew.so.2"
run_verify /root
problem_is 'a library nobody recorded' 'no origin in SYSTEM-PACKAGES.txt: usr/lib/libnew.so.2'
scenario='no list of origins'
rm "$notes/SYSTEM-PACKAGES.txt" "$appdir/usr/lib/libnew.so.2"
run_verify /root
check 'without the list no library has an origin' outcome 1 2

new_appdir 'an undeclared dependency'
FAKE_NEEDED=libsurprise.so.3 run_verify /root
problem_is 'an undeclared dependency' 'usr/bin/alienation needs libsurprise.so.3, which is neither bundled nor a library of the system'
scenario='a library that searches the build machine'
FAKE_RPATH=/opt/build/lib run_verify /root
problem_is 'a library that searches the build machine' 'usr/lib/libbundled.so.1 looks for libraries outside its own folder'

for magic in '\177ELF' 'MZ\220\0'; do
    new_appdir 'a program among the licences'
    printf "$magic" >"$notes/LICENSE.txt"
    run_verify /root
    if [[ $magic == MZ* ]]; then what="Windows program: $texts/LICENSE.txt"; else what="unexpected program or library: $texts/LICENSE.txt"; fi
    check "a program among the licences: $what" grep -qxF -- "  $what" <<<"$said"
    check 'a program among the licences: and nothing else' outcome 1 1
done

declare -A secrets=([github]="ghp_$(printf 'a%.0s' {1..36})" [fine]="github_pat_$(printf 'b%.0s' {1..40})" [aws]="AKIA$(printf 'C%.0s' {1..16})"
    [key]='-----BEGIN RSA PRIVATE KEY-----' [admin]='ADMIN_TOKEN=x')
new_appdir 'secrets and text that resembles them'
for name in "${!secrets[@]}"; do printf 'x\0%s\0y' "${secrets[$name]}" >"$notes/$name"; done
printf 'ghp_short AKIAshort -----BEGIN PUBLIC KEY-----' >"$notes/words"
run_verify /root
for name in "${!secrets[@]}"; do check "a secret is refused: $name" grep -qxF -- "  secret or token in $texts/$name" <<<"$said"; done
check 'and text that only resembles one passes' outcome 1 "${#secrets[@]}"
check_not 'and no secret is printed' grep -qE 'ghp_a|github_pat_b|AKIAC' <<<"$said"

# Some file systems have no Unix modes or links: there the checks below say so instead of passing.
new_appdir 'unsafe permissions'
chmod 777 "$appdir/usr/bin/alienation"
chmod 755 "$appdir/usr/share/doc/AlienationPC/README.txt"
if [[ $(stat -c %a "$appdir/usr/bin/alienation" "$appdir/usr/share/doc/AlienationPC/README.txt" | tr '\n' ' ') == '777 755 ' ]]; then
    run_verify /root
    problem_is 'a program anyone can change' 'unsafe permissions (777): usr/bin/alienation' 2
    problem_is 'a text that can be started' 'unexpected executable permission (755): usr/share/doc/AlienationPC/README.txt' 2
    chmod 4755 "$appdir/usr/bin/alienation"
    chmod 644 "$appdir/usr/share/doc/AlienationPC/README.txt"
    run_verify /root
    problem_is 'a program that takes the rights of its owner' 'unsafe permissions (4755): usr/bin/alienation'
else
    echo 'skipped: permissions in the AppDir (this file system has no Unix modes)'
fi
new_appdir 'a link out of the AppDir'
command -p ln -s /etc/hostname "$notes/link" 2>/dev/null
if [[ -L $appdir/.DirIcon && -L $notes/link ]]; then
    run_verify /root
    problem_is 'a link out of the AppDir' "unexpected symbolic link: $texts/link"
else
    echo 'skipped: links in the AppDir (this file system makes none)'
fi

# --- a finished AppImage is read, never started: --verify-appimage on a made file
new_appdir 'a finished AppImage'
export FAKE_IMAGE=$appdir FAKE_SECTIONS=48
image="$work/release files/AlienationPC-v9.9.9-x86_64.AppImage"
mkdir -p "$(dirname -- "$image")"
make_image() { # digest runtime-end
    printf 'runtime-16-bytes%s%s' "$1" "$2" >"$image"
    printf 'the file system' >>"$image"
    (cd "$(dirname -- "$image")" && sha256sum "${image##*/}" | sed 's/ \*/  /' >"${image##*/}.sha256")
}
{ printf runtime-16-bytes; head -c 16 /dev/zero; printf '%032d' 7; } >"$work/pinned-runtime"
sed -i "s/^RUNTIME_SHA256=.*/RUNTIME_SHA256=$(sha_of "$work/pinned-runtime")/" "$PATCH_DIR/baseline.env"
verify_image() { HOME=/root UB_RUN_ID=test bash "$tree/tools/package-linux.sh" --verify-appimage "$image" 2>&1; }
run_verify_image() { said=$(verify_image); status=$?; }
make_image 0123456789abcdef "$(printf '%032d' 7)"
: >"$FAKE_LOG"
run_verify_image
check 'an AppImage with the pinned runtime and declared files passes' outcome 0 0
check 'and says what it checked' grep -qF "$(cat "$image.sha256")" <<<"$said"
check 'its files start where the runtime ends' grep -qE '^unsquashfs .*-offset 64 ' "$FAKE_LOG"
check_not 'and neither it nor its program is started' grep -qE '^ldd |--appimage' "$FAKE_LOG"
scenario='another runtime'
make_image 0123456789abcdef "$(printf '%032d' 8)"
run_verify_image
check 'another runtime is refused, with a correct .sha256' grep -qF 'the runtime embedded in the AppImage is not the pinned runtime' <<<"$said"
check 'another runtime: nothing else is reached' outcome 1 0
scenario='a changed file'
make_image 0123456789abcdef "$(printf '%032d' 7)"
echo x >>"$image"
run_verify_image
check 'a file changed after its .sha256 is refused' grep -qF 'missing or does not match the AppImage' <<<"$said"
check 'a changed file: nothing else is reached' outcome 1 0
scenario='an undeclared file in a finished AppImage'
make_image 0123456789abcdef "$(printf '%032d' 7)"
echo placeholder >"$appdir/usr/bin/helper"
run_verify_image
check 'a file nobody declared is refused in a finished AppImage' grep -qxF '  unexpected file: usr/bin/helper' <<<"$said"
check 'an undeclared file in a finished AppImage: and nothing else' outcome 1 1
rm "$appdir/usr/bin/helper"
scenario='another version'
sed -i 's/9\.9\.9/9.9.8/' "$appdir/usr/share/metainfo/io.github.saulob.alienation_pc.appdata.xml"
run_verify_image
check 'and so is one that holds another version' grep -qF 'does not hold version 9.9.9' <<<"$said"
check 'another version: the only problem' outcome 1 0

# --- the cleanup of a test folder stays inside it and says why it refuses
own="$work/cleanup/own" other="$work/cleanup/other"
mkdir -p "$own" "$other" && echo keep >"$other/keep"
check_not 'the folder of another run is refused' remove_owned_test_tree "$root" "$own" "$other"
command -p ln -s "$other" "$own/out"
said=$(remove_owned_test_tree "$root" "$own" 2>&1)
check 'a link out of the folder is refused with its rule and path' test "$? $said" = "1 cleanup refused, it holds a link, .git or .claude: $own/out"
check_not 'a folder reached through a link is refused' remove_owned_test_tree "$root" "$own/out"
rm -f -- "$own/out"
mkdir "$own/.claude"
check_not 'a folder holding .claude is refused' remove_owned_test_tree "$root" "$own"
rmdir -- "$own/.claude"
echo x >"$own/read-only" && chmod 400 "$own/read-only"
said=$(rm() { return 1; }; remove_owned_test_tree "$root" "$own" 2>&1)
check 'a failed removal is reported' test "$? $said" = "1 cleanup refused, the removal failed: $own"
check 'its own folder is removed, read-only file and all, without ALN_RUN_OWNER' eval 'unset ALN_RUN_OWNER; remove_owned_test_tree "$root" "$own" && [[ ! -e $own ]]'
check 'and nothing outside it was touched' test "$(cat "$other/keep")" = keep
drop_made_links "$work"
check 'the suite leaves no link its cleanup would refuse' test -z "$(find -P "$work" -type l -print)"
else
    echo 'skipped: declared files and finished AppImage (the AppImage packager runs on Linux only)'
fi

echo "UbuntuBuild integration: $checks checks, $failures failures"
((failures == 0))
