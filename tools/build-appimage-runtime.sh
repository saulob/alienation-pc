#!/usr/bin/env bash
# Builds the AppImage runtime that tools/package-linux.sh puts at the front of the AppImage: the upstream
# AppImage/type2-runtime source at the commit pinned in patches/appimage-runtime/baseline.env, with this project's
# patches, built the way upstream's own chroot build does it (an Alpine mini root file system, a static musl binary).
# See docs/LINUX.md.
#
#   tools/build-appimage-runtime.sh OUT [WORK_DIR]   build when OUT is missing or the pins or patches changed, write OUT
#   tools/build-appimage-runtime.sh --check FILE     verify a runtime
#
# The chroot build stops reproducing the reviewed runtime when the Alpine packages move on, so an existing copy is used
# first: ALN_APPIMAGE_RUNTIME=FILE, then the UbuntuBuild runtime store ($UB_RUNTIME_STORE). A copy is accepted only with the
# pinned RUNTIME_SHA256; its manifest (FILE.manifest, or runtime.manifest in the store) may be missing but not name other
# pins. OUT is replaced only by a runtime that passed every check.
#
# Building needs root (a chroot inside a private mount namespace; passwordless sudo is used when not root), git, tar,
# unshare, curl or wget, and network access for the source, the Alpine root file system and its packages, and the libfuse
# and squashfuse sources upstream's scripts download (those carry their own SHA-256 checks). WORK_DIR holds the fetched
# source and the build (default: out/appimage-runtime in this repository).
set -euo pipefail
[[ -z ${UB_RUN_ID:-} && -x /opt/ubuntu-build/bin/ub-run ]] && exec /opt/ubuntu-build/bin/ub-run --project aln --config release -- bash "$0" "$@"

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PATCH_DIR="$ROOT/patches/appimage-runtime"
# shellcheck source=_linux_env.sh
. "$ROOT/tools/_linux_env.sh"
require_ub_run

# shellcheck source=../patches/appimage-runtime/baseline.env
. "$PATCH_DIR/baseline.env"
VERSION_MARK="https://github.com/AppImage/type2-runtime/commit/${RUNTIME_COMMIT:0:7}+extract-fallback"

fail() { echo "ERROR: $*" >&2; exit 1; }

# The pins and the patches decide what is built; the stamp next to the runtime records which it was built from.
fingerprint() {
  { cat "$PATCH_DIR/baseline.env" "$PATCH_DIR"/*.patch; echo "$VERSION_MARK"; } | sha256sum | cut -c1-12
}

check_runtime() {
  local file="$1"
  [ -f "$file" ] || fail "missing $file"
  [ "$(dd if="$file" bs=1 skip=8 count=3 2>/dev/null | od -An -tx1 | tr -d ' \n')" = 414902 ] ||
    fail "$file does not carry the AppImage type 2 magic"
  readelf -h "$file" | grep -q 'Class:.*ELF64' || fail "$file is not a 64-bit ELF file"
  readelf -h "$file" | grep -q 'Machine:.*X86-64' || fail "$file is not an x86-64 program"
  if readelf -d "$file" 2>/dev/null | grep -q NEEDED; then fail "$file is not statically linked"; fi
  "$file" --appimage-version 2>&1 | grep -qF "$VERSION_MARK" || fail "$file is not the runtime built from the pinned source"
}

is_current() {  # out
  has_sha256 "$1" "$RUNTIME_SHA256" && [ -f "$1.stamp" ] && [ "$(cat "$1.stamp")" = "$(fingerprint)" ] &&
    runtime_manifest_ok "$1.manifest" && (check_runtime "$1") >/dev/null 2>&1
}

install_runtime() {  # source manifest out
  local new="$3.new.$$"
  if ! runtime_manifest_ok "$2"; then
    echo "AppImage runtime: $2 names other pins than patches/appimage-runtime; $1 is not used" >&2
    return 1
  fi
  [ -e "$2" ] || echo "AppImage runtime: $1 has no manifest; accepted by its reviewed SHA-256" >&2
  mkdir -p "$(dirname "$3")"
  if ! copy_pinned "$1" "$new" "$RUNTIME_SHA256" 755 || ! (check_runtime "$new") || ! mv -fT "$new" "$3"; then
    rm -f "$new"
    return 1
  fi
  if [ -e "$2" ]; then cp "$2" "$3.manifest"; else rm -f "$3.manifest"; fi && fingerprint > "$3.stamp"
}

store_seed() {  # out
  local dir="${UB_RUNTIME_STORE:-}/$RUNTIME_SHA256"
  [ -n "${UB_RUNTIME_STORE:-}" ] && [ -e "$dir/runtime-x86_64" ] || return 1
  if ! has_sha256 "$dir/runtime-x86_64" "$RUNTIME_SHA256"; then
    echo "AppImage runtime: $dir/runtime-x86_64 is damaged; not used" >&2
    return 1
  fi
  install_runtime "$dir/runtime-x86_64" "$dir/runtime.manifest" "$1"
}

# Best effort: a valid entry of the shared store is left alone and a damaged one is repaired.
store_keep() {  # runtime
  local dir="${UB_RUNTIME_STORE:-}/$RUNTIME_SHA256"
  [ -n "${UB_RUNTIME_STORE:-}" ] && ! has_sha256 "$dir/runtime-x86_64" "$RUNTIME_SHA256" || return 0
  {
    mkdir -p "$dir" &&
      { [ ! -f "$1.manifest" ] || copy_pinned "$1.manifest" "$dir/runtime.manifest" "$(sha256sum < "$1.manifest" | cut -d' ' -f1)"; } &&
      copy_pinned "$1" "$dir/runtime-x86_64" "$RUNTIME_SHA256" 755
  } 2>/dev/null || echo "NOTE: $1 was not stored in $UB_RUNTIME_STORE" >&2
}

as_root() { if [ "$(id -u)" = 0 ]; then "$@"; else sudo -n "$@"; fi; }

fetch_source() {  # dir
  local src="$1"
  if [ "$(git -C "$src" rev-parse HEAD 2>/dev/null || true)" != "$RUNTIME_COMMIT" ]; then
    rm -rf "$src"
    git init -q "$src"
    git -C "$src" fetch -q --depth 1 "$RUNTIME_REPO" "$RUNTIME_COMMIT"
    git -C "$src" checkout -q --detach FETCH_HEAD
  fi
  [ "$(git -C "$src" rev-parse HEAD)" = "$RUNTIME_COMMIT" ] || fail "$src is not at $RUNTIME_COMMIT"
  git -C "$src" reset -q --hard "$RUNTIME_COMMIT"
  git -C "$src" clean -qfdx
  local patch
  for patch in "$PATCH_DIR"/*.patch; do
    git -C "$src" apply --check "$patch" || fail "$(basename "$patch") does not apply to $RUNTIME_COMMIT"
    git -C "$src" apply "$patch"
  done
  printf '%s' "$VERSION_MARK" > "$src/src/runtime/version"
}

build_runtime() {  # out work
  local out="$1" work="$2"
  local src="$work/source" root="$work/chroot"
  local tarball="$work/alpine-minirootfs-$ALPINE_VERSION-x86_64.tar.gz"
  for tool in git tar unshare readelf od; do command -v "$tool" >/dev/null || fail "$tool not found"; done
  command -v curl >/dev/null || command -v wget >/dev/null || fail "curl or wget not found"
  [ "$(id -u)" = 0 ] || sudo -n true 2>/dev/null || fail "run as root, or allow passwordless sudo (sudo -n true must succeed)"
  mkdir -p "$work"

  echo "== AppImage runtime source ($RUNTIME_TAG, ${RUNTIME_COMMIT:0:7}) with $(find "$PATCH_DIR" -name '*.patch' | wc -l) patch(es)"
  fetch_source "$src"

  echo "== Alpine $ALPINE_VERSION root file system"
  fetch_pinned "https://dl-cdn.alpinelinux.org/alpine/v${ALPINE_VERSION%.*}/releases/x86_64/alpine-minirootfs-$ALPINE_VERSION-x86_64.tar.gz" \
    "$tarball" "$ALPINE_SHA256"
  if grep -qs " $root/" /proc/mounts; then fail "$root still has mounts; unmount them first"; fi
  as_root rm -rf "$root"
  mkdir -p "$root"
  as_root tar -xzf "$tarball" -C "$root"
  as_root cp -R "$src/src" "$src/patches" "$src/scripts" "$root/"
  as_root cp -p /etc/resolv.conf "$root/etc/resolv.conf"

  echo "== Build"
  # The mounts live in a private mount namespace and are gone when it ends, so removing the tree below is safe.
  as_root unshare --mount -- bash -euc '
    mount --make-rprivate /
    mount --rbind /dev "$1/dev"
    mount -t proc proc "$1/proc"
    chroot "$1" /bin/sh -ex /scripts/chroot/build.sh
    chroot "$1" /bin/sh -c "apk info -v | grep -E \"^(musl|musl-dev|clang[0-9]*|llvm[0-9]*|lld|binutils|zstd|zstd-dev|zstd-static|zlib|zlib-dev|zlib-static|mimalloc[0-9]*|mimalloc[0-9]*-dev|mimalloc[0-9]*-static|gcc|libgcc|compiler-rt)-[0-9]\" | sort; clang --version | head -1; ld --version | head -1; grep -E \"wget|sha256sum -c\" /scripts/common/install-dependencies.sh" > "$1/out/toolchain.txt" 2>&1 || true
  ' _ "$root" > "$work/build.log" 2>&1 || { tail -40 "$work/build.log" >&2; fail "the runtime build failed (log: $work/build.log)"; }

  [ -f "$root/out/runtime-x86_64" ] || fail "the build produced no runtime"
  mkdir -p "$(dirname "$out")"
  as_root cp "$root/out/runtime-x86_64" "$out.new"
  as_root cp "$root/out/toolchain.txt" "$work/toolchain.txt" 2>/dev/null || : > "$work/toolchain.txt"
  if [ -n "${SUDO_UID:-}" ]; then as_root chown "$SUDO_UID:${SUDO_GID:-$SUDO_UID}" "$out.new"; fi
  if grep -qs " $root/" /proc/mounts; then fail "$root still has mounts; not removing it"; fi
  as_root rm -rf "$root"

  # The build id and the debug link name the random build folder; without them the same inputs give the same file.
  # objcopy clears the type 2 magic bytes, so they are written again.
  objcopy --remove-section=.note.gnu.build-id --remove-section=.gnu_debuglink "$out.new"
  printf 'AI\002' | dd of="$out.new" bs=1 seek=8 count=3 conv=notrunc 2>/dev/null
  chmod 755 "$out.new"
  mv -f "$out.new" "$out"
  write_manifest "$out" "$work"
}

write_manifest() {  # runtime work
  {
    echo "AppImage runtime build manifest"
    runtime_manifest_pins | grep -v '^runtime: '
    echo "runtime: $(basename "$1") sha256 $(sha256sum < "$1" | cut -d' ' -f1)"
    echo "installed in the build root (versions as resolved by apk at build time):"
    sed 's/^/  /' "$2/toolchain.txt"
  } > "$1.manifest"
  cat "$1.manifest"
}

case "${1:-}" in
  --check)
    [ $# -eq 2 ] || fail "usage: $0 --check FILE"
    check_runtime "$2"
    echo "AppImage runtime: ${VERSION_MARK##*/}, patched build verified"
    ;;
  "" | -*)
    fail "usage: $0 OUT [WORK_DIR] | --check FILE"
    ;;
  *)
    OUT="$(realpath -m "$1")"
    WORK="$(realpath -m "${2:-$ROOT/out/appimage-runtime}")"
    if is_current "$OUT"; then
      store_keep "$OUT"
      echo "AppImage runtime: current ($(fingerprint))"
    elif [ -n "${ALN_APPIMAGE_RUNTIME:-}" ]; then
      [ -f "$ALN_APPIMAGE_RUNTIME" ] || fail "ALN_APPIMAGE_RUNTIME names no file: $ALN_APPIMAGE_RUNTIME"
      GIVEN="$(sha256sum < "$ALN_APPIMAGE_RUNTIME" | cut -d' ' -f1)"
      [ "$GIVEN" = "$RUNTIME_SHA256" ] ||
        fail "ALN_APPIMAGE_RUNTIME has SHA-256 $GIVEN, not the reviewed $RUNTIME_SHA256 (patches/appimage-runtime/baseline.env)"
      install_runtime "$ALN_APPIMAGE_RUNTIME" "$ALN_APPIMAGE_RUNTIME.manifest" "$OUT" || fail "$ALN_APPIMAGE_RUNTIME was refused; $OUT was not changed"
      store_keep "$OUT"
      echo "AppImage runtime: the reviewed runtime from $ALN_APPIMAGE_RUNTIME, sha256 $GIVEN"
    elif store_seed "$OUT"; then
      echo "AppImage runtime: preserved copy ($(fingerprint)), sha256 $RUNTIME_SHA256"
    else
      BUILT="$WORK/built-runtime-x86_64"
      build_runtime "$BUILT" "$WORK"
      check_runtime "$BUILT"
      SHA256="$(sha256sum < "$BUILT" | cut -d' ' -f1)"
      [ "$SHA256" = "$RUNTIME_SHA256" ] ||
        fail "the runtime built here has SHA-256 $SHA256, not the reviewed $RUNTIME_SHA256 (patches/appimage-runtime/baseline.env); $OUT was not changed. If the Alpine packages changed, use the reviewed copy (ALN_APPIMAGE_RUNTIME, docs/LINUX.md), or review $BUILT and update RUNTIME_SHA256."
      install_runtime "$BUILT" "$BUILT.manifest" "$OUT" || fail "$BUILT was refused; $OUT was not changed"
      store_keep "$OUT"
      echo "AppImage runtime: built ($(fingerprint)), sha256 $SHA256"
    fi
    ;;
esac
