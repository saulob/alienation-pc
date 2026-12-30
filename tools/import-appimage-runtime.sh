#!/usr/bin/env bash
# Copies the reviewed AppImage runtime to TARGET, with its manifest to TARGET.manifest, from the UbuntuBuild runtime store
# ($UB_RUNTIME_STORE) or a packaging cache of this distribution: this project's, or the sibling projects' that pin the same
# runtime. SHA256 must be the pin of patches/appimage-runtime/baseline.env. TARGET is replaced only by a verified copy.
# tools\package-release.ps1 runs this when cache\appimage-runtime\runtime-x86_64 is missing.
#
#   tools/import-appimage-runtime.sh SHA256 TARGET
set -euo pipefail
[[ -z ${UB_RUN_ID:-} && -x /opt/ubuntu-build/bin/ub-run ]] && exec /opt/ubuntu-build/bin/ub-run --project aln --config release -- bash "$0" "$@"
root=$(cd -- "$(dirname -- "$0")/.." && pwd)
. "$root/tools/_linux_env.sh"
require_ub_run
sha256=${1:?usage: tools/import-appimage-runtime.sh SHA256 TARGET}
target=${2:?usage: tools/import-appimage-runtime.sh SHA256 TARGET}
[[ $sha256 =~ ^[0-9a-f]{64}$ ]] || { echo "ERROR: not a SHA-256: $sha256" >&2; exit 2; }
PATCH_DIR=$root/patches/appimage-runtime
. "$PATCH_DIR/baseline.env"
[[ $sha256 == "$RUNTIME_SHA256" ]] || { echo "ERROR: $sha256 is not the reviewed runtime ($RUNTIME_SHA256)" >&2; exit 2; }
mkdir -p -- "$(dirname -- "$target")"
cache=${XDG_CACHE_HOME:-$HOME/.cache}
for candidate in "${UB_RUNTIME_STORE:+$UB_RUNTIME_STORE/$sha256/runtime-x86_64}" \
                 "${ALN_WSL_BUILD_DIR:-${UB_WORK:-$cache/alienation-pc-build}}/build/appimage/runtime-aln-x86_64" \
                 "$cache/13-sentinels-aegis-rim-pc-build/build/appimage/runtime-x86_64" \
                 "$cache/dragons-crown-pro-pc-build/build/appimage/runtime-dcp-x86_64" \
                 "$cache/odin-sphere-leifthrasir-pc-build/build/appimage/runtime-osl-x86_64"; do
    [[ -f $candidate && $(sha256sum -- "$candidate" | cut -d' ' -f1) == "$sha256" ]] || continue
    manifest=$candidate.manifest
    [[ $candidate != */runtime-x86_64 || ! -e ${candidate%/*}/runtime.manifest ]] || manifest=${candidate%/*}/runtime.manifest
    runtime_manifest_ok "$manifest" || { echo "AppImage runtime: $manifest names other pins; $candidate is not used" >&2; continue; }
    if ! cp -- "$candidate" "$target.part" || [[ $(sha256sum -- "$target.part" | cut -d' ' -f1) != "$sha256" ]]; then
        rm -f -- "$target.part"
        continue
    fi
    rm -f -- "$target.manifest"
    mv -f -- "$target.part" "$target"
    if [[ -e $manifest ]]; then cp -- "$manifest" "$target.manifest.part" && mv -f -- "$target.manifest.part" "$target.manifest"; fi
    echo "AppImage runtime: the reviewed runtime copied from $candidate"
    exit 0
done
echo 'AppImage runtime: neither the UbuntuBuild runtime store nor a WSL packaging cache holds the reviewed runtime' >&2
exit 1
