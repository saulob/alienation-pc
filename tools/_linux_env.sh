# Sourced by the Linux scripts: the UbuntuBuild entry check, pinned downloads and the origin of the AppImage runtime.

# UbuntuBuild is shared: without ub-run there is no lock, worker limit or private TMPDIR between the projects.
require_ub_run() {
    [[ ${WSL_DISTRO_NAME:-} != UbuntuBuild || -n ${UB_RUN_ID:-} ]] && return 0
    echo 'ERROR: UbuntuBuild has no /opt/ubuntu-build/bin/ub-run, and nothing runs there without it. Check the distribution with ub-doctor (ubuntu-build/docs/MIGRATION.md).' >&2
    return 1
}

has_sha256() { # file sha256
    [[ -f $1 && $(sha256sum <"$1" | cut -d' ' -f1) == "$2" ]]
}

# TARGET is only ever absent, its previous file or the complete verified copy, also when this is interrupted.
copy_pinned() { # source target sha256 [mode]
    local part
    part=$(mktemp -- "$2.part.XXXXXX") || return 1
    if cp -- "$1" "$part" && has_sha256 "$part" "$3" && chmod "${4:-644}" -- "$part" && mv -fT -- "$part" "$2"; then return 0; fi
    rm -f -- "$part"
    return 1
}

# FILE comes from itself, the shared download cache or the network. Only bytes with SHA256 are kept or shared; a valid
# shared entry is never written again, a damaged one is replaced.
fetch_pinned() { # url file sha256
    local part shared=${UB_DL_CACHE:+$UB_DL_CACHE/$3}
    if ! has_sha256 "$2" "$3" && ! { [[ -n $shared ]] && has_sha256 "$shared" "$3" && copy_pinned "$shared" "$2" "$3"; }; then
        part=$(mktemp -- "$2.part.XXXXXX") || return 1
        if command -v curl >/dev/null; then
            curl -fsSL --retry 3 --connect-timeout 30 --max-time 900 -o "$part" "$1"
        else
            wget -q -O "$part" "$1"
        fi || { rm -f -- "$part"; echo "ERROR: $1 could not be downloaded" >&2; return 1; }
        has_sha256 "$part" "$3" || { rm -f -- "$part"; echo "ERROR: $1 does not match its pinned SHA-256 $3" >&2; return 1; }
        chmod 644 -- "$part" && mv -fT -- "$part" "$2" || { rm -f -- "$part"; return 1; }
    fi
    if [[ -n $shared ]] && ! has_sha256 "$shared" "$3"; then
        { mkdir -p -- "$UB_DL_CACHE" && copy_pinned "$2" "$shared" "$3"; } 2>/dev/null ||
            echo "NOTE: $2 was not stored in $UB_DL_CACHE" >&2
    fi
}

# PATCH_DIR and the pins of its baseline.env are set by the caller.
runtime_manifest_pins() {
    local patch
    echo "upstream: $RUNTIME_REPO tag $RUNTIME_TAG commit $RUNTIME_COMMIT"
    for patch in "$PATCH_DIR"/*.patch; do echo "patch: $(basename -- "$patch") sha256 $(sha256sum <"$patch" | cut -d' ' -f1)"; done
    echo "alpine: $ALPINE_VERSION minirootfs sha256 $ALPINE_SHA256"
    echo "runtime: sha256 $RUNTIME_SHA256"
}

# The reviewed RUNTIME_SHA256 alone makes a runtime authentic. Its manifest only records where it came from: it may be
# missing, but a runtime whose manifest names another source, patch, Alpine root or file is not used.
runtime_manifest_ok() { # manifest
    [[ ! -e $1 ]] && return 0
    [[ $(tr -d '\r' <"$1" | sed -nE '/^(upstream|patch|alpine): /p; s/^runtime: (.* )?sha256 /runtime: sha256 /p') == "$(runtime_manifest_pins)" ]]
}
