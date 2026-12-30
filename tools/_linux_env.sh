# Sourced by the Linux scripts: the UbuntuBuild entry check, pinned downloads, the Node.js of the tests and the origin of the
# AppImage runtime.

# UbuntuBuild is shared: without ub-run there is no lock, worker limit or private TMPDIR between the projects.
require_ub_run() {
    [[ ${WSL_DISTRO_NAME:-} != UbuntuBuild || -n ${UB_RUN_ID:-} ]] && return 0
    echo 'ERROR: UbuntuBuild has no /opt/ubuntu-build/bin/ub-run, and nothing runs there without it. Check the distribution with ub-doctor (ubuntu-build/docs/MIGRATION.md).' >&2
    return 1
}

has_sha256() { # file sha256
    [[ -f $1 && $(sha256sum <"$1" | cut -d' ' -f1) == "$2" ]]
}

# Sets PYTHON to the interpreter of the Python test suites, or PYTHON_PROBLEM to what is wrong with it.
find_linux_python() { # checkout
    local test_tools=${UB_PROJECT_CACHE:-/nonexistent}/test-tools
    PYTHON=${ALN_TEST_PYTHON:-$1/.venv/bin/python} PYTHON_PROBLEM=''
    if [[ -z ${ALN_TEST_PYTHON:-} && ! -x $PYTHON ]]; then
        PYTHON=$test_tools/venv/bin/python
        [[ -x $PYTHON ]] || PYTHON=${ALN_WSL_BUILD_DIR:-${UB_WORK:-${XDG_CACHE_HOME:-$HOME/.cache}/alienation-pc-build}}/.venv/bin/python
    fi
    if [[ ! -x $PYTHON ]]; then
        PYTHON_PROBLEM='the Python environment with cryptography, pillow and numpy was not found'
    elif ! "$PYTHON" -I -B -c 'import cryptography, PIL, numpy' >/dev/null 2>&1; then
        PYTHON_PROBLEM="$PYTHON cannot import cryptography, PIL and numpy"
    fi
    [[ -z $PYTHON_PROBLEM ]]
}

WRANGLER_VERSION=4.160.1

# Sets WRANGLER_JS to the Wrangler of packaging/linux/test-deps.sh, else one of this Linux in PATH; nothing is installed.
find_linux_wrangler() {
    local found
    WRANGLER_JS=${UB_PROJECT_CACHE:-/nonexistent}/test-tools/wrangler/node_modules/wrangler/bin/wrangler.js
    [[ ! -f $WRANGLER_JS ]] || return 0
    found=$(command -v wrangler) && found=$(readlink -f "$found") || found=''
    WRANGLER_JS=''
    [[ $found == *.js ]] && WRANGLER_JS=$found
}

# A development lobby in memory on a free loopback port, with an /admin token of its own; never the production service.
start_test_lobby() { # checkout log
    local port token
    port=$(node -e 'const s = require("net").createServer().listen(0, "127.0.0.1", () => { console.log(s.address().port); s.close(); })') || return 1
    token=$(node -e 'console.log(require("crypto").randomBytes(16).toString("hex"))') || return 1
    ALN_TEST_ADMIN_TOKEN=$token node --no-warnings "$1/server/lobby/local/server.js" --host 127.0.0.1 --port "$port" --test-admin >"$2" 2>&1 &
    lobby_pid=$!
    for _ in $(seq 1 60); do
        if curl -fs --max-time 2 "http://127.0.0.1:$port/" >/dev/null 2>&1; then
            export ALN_TEST_LOBBY="ws://127.0.0.1:$port/" ALN_TEST_ADMIN_TOKEN=$token
            return 0
        fi
        kill -0 "$lobby_pid" 2>/dev/null || break
        sleep 0.25
    done
    stop_test_lobby
    return 1
}

stop_test_lobby() {
    [[ -z ${lobby_pid:-} ]] || { kill "$lobby_pid" 2>/dev/null || true; wait "$lobby_pid" 2>/dev/null || true; }
    lobby_pid=
    unset ALN_TEST_LOBBY ALN_TEST_ADMIN_TOKEN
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
# shared entry is never written again, a damaged one is replaced. FETCH_OFFLINE=1 leaves the network out.
fetch_pinned() { # url file sha256
    local part shared=${UB_DL_CACHE:+$UB_DL_CACHE/$3}
    if ! has_sha256 "$2" "$3" && ! { [[ -n $shared ]] && has_sha256 "$shared" "$3" && copy_pinned "$shared" "$2" "$3"; }; then
        [[ -z ${FETCH_OFFLINE:-} ]] || { echo "ERROR: $1 is not in the download cache, and the network was not to be used" >&2; return 1; }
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

NODE_MINIMUM=22.13

# Sets NODE to a Node.js program of this Linux, the one of packaging/linux/test-deps.sh in the project's UbuntuBuild cache
# first, or NODE_PROBLEM to what was found instead.
find_linux_node() {
    local file facts code state files=()
    NODE='' NODE_PROBLEM=''
    [[ ! -e ${UB_PROJECT_CACHE:-/nonexistent}/test-tools/node/bin/node ]] || files+=("$UB_PROJECT_CACHE/test-tools/node/bin/node")
    mapfile -t -O "${#files[@]}" files < <(type -aP node node.exe)
    for file in "${files[@]}"; do
        if [[ $(head -c 2 -- "$file" | tr -d '\0') == MZ ]]; then
            state='is a Windows program'
        else
            code=0
            facts=$(timeout 20 "$file" -p 'process.platform + " " + process.versions.node' </dev/null 2>&1) || code=$?
            facts=${facts//$'\r'/}
            if ((code == 124)); then state='did not answer within 20 s'
            elif ((code)); then state="does not start (exit code $code: $(head -n 1 <<<"${facts:0:200}"))"
            elif [[ ! ${facts##*$'\n'} =~ ^([a-z0-9]+)\ ([0-9]+)\.([0-9]+)\.[0-9]+ ]]; then state='does not tell its version'
            elif [[ ${BASH_REMATCH[1]} != linux ]]; then state="runs on ${BASH_REMATCH[1]}, not on Linux"
            elif ((BASH_REMATCH[2] * 1000 + BASH_REMATCH[3] < ${NODE_MINIMUM%.*} * 1000 + ${NODE_MINIMUM#*.})); then
                state="is version ${BASH_REMATCH[2]}.${BASH_REMATCH[3]}"
            else NODE=$file NODE_PROBLEM=''; return 0; fi
        fi
        NODE_PROBLEM+="${NODE_PROBLEM:+; }$file $state"
    done
    NODE_PROBLEM="Node.js $NODE_MINIMUM or later for Linux was not found: ${NODE_PROBLEM:-none in PATH${UB_PROJECT_CACHE:+ or in the UbuntuBuild cache of this project}}"
    return 1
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
