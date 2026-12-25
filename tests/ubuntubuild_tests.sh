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
trap 'remove_owned_test_tree "$root" "$work" || { echo "FAIL: $work was not removed" >&2; exit 1; }' EXIT
checks=0 failures=0
check() { # description command...
    local what=$1
    shift
    checks=$((checks + 1))
    "$@" >/dev/null 2>&1 || { failures=$((failures + 1)); echo "FAIL: $what"; }
}
check_not() { # description command...
    local what=$1
    shift
    checks=$((checks + 1))
    if "$@" >/dev/null 2>&1; then failures=$((failures + 1)); echo "FAIL: $what"; fi
}
sha_of() { sha256sum <"$1" | cut -d' ' -f1; }
no_parts() { [[ -z $(find "$1" -name '*.part*' -o -name '*.new*') ]]; }

linux_scripts=(tools/build.sh tools/package-linux.sh tools/package-release-linux.sh tools/build-appimage-runtime.sh
               tools/import-appimage-runtime.sh tools/test-linux-launcher.sh packaging/linux/test-deps.sh)
declare -A configs=([tools/build.sh]=test [tools/test-linux-launcher.sh]=test [packaging/linux/test-deps.sh]=test)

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
    check_not "$script does not enter ub-run twice" eval 'UB_RUN_ID=1 bash "$tree/$script" --help | grep -q entered'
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
check 'a given runtime with another SHA-256 is refused' eval '[[ $? == 0 ]] && grep -q "not the reviewed $RUNTIME_SHA256" <<<"$said"'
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
check 'tools/build.sh --test looks for them there' eval 'grep -q "test_tools=\${UB_PROJECT_CACHE:-/nonexistent}/test-tools" "$root/tools/build.sh" && grep -q "\$test_tools/venv/bin/python" "$root/tools/build.sh"'
check_not 'no script upgrades or removes packages, or stops a distribution' grep -nE \
    'apt(-get)? +(-[^ ]+ +)*(upgrade|dist-upgrade|full-upgrade|remove|purge|autoremove)|wsl(\.exe)? +--(shutdown|terminate|unregister|import|install)' \
    "$root"/tools/*.sh "$root"/tools/*.ps1 "$root"/packaging/linux/*.sh
check_not 'only ci-deps.sh selects the default compiler' grep -n 'update-alternatives' "$root"/tools/*.sh "$root/packaging/linux/test-deps.sh"
check_not 'no script writes below the shared folders by name' grep -n '/var/lib/ubuntu-build' "$root"/tools/*.sh "$root"/tools/*.ps1 "$root"/packaging/linux/*.sh

echo "UbuntuBuild integration: $checks checks, $failures failures"
((failures == 0))
