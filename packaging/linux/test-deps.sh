#!/usr/bin/env bash
# What tools/build.sh --test needs beyond the build environment: Node.js 22 (the development lobby uses node:sqlite) and a
# Python 3.9 or later environment with cryptography, pillow and numpy. Needs network access.
#
#   packaging/linux/test-deps.sh [--node-only [--offline] | --wrangler] CHECKOUT
#
# --wrangler (UbuntuBuild only) adds the Wrangler of the workerd suite, in this project's cache.
# --node-only leaves the Python environment out; with --offline Node.js comes from the shared download cache or not at all.
# UbuntuBuild: both go into this project's own cache ($UB_PROJECT_CACHE/test-tools); no package or shared tool changes.
# Another Ubuntu 20.04, prepared by packaging/linux/ci-deps.sh, as root: installs python3.9, puts Node.js in /opt/node with
# a link in /usr/local/bin, and the Python environment in CHECKOUT/.venv.
set -euo pipefail
[[ -z ${UB_RUN_ID:-} && -x /opt/ubuntu-build/bin/ub-run ]] && exec /opt/ubuntu-build/bin/ub-run --project aln --config test -- bash "$0" "$@"
NODE_VERSION=22.23.5
NODE_SHA256=cdeb8670a0c81f51b4dc4ac61919f9b1ad917b304bf8221eb939570663d240f8

die() { echo "ERROR: $*" >&2; exit 1; }
step() { printf '\n==> %s\n' "$*"; }
. "$(dirname -- "$0")/../../tools/_linux_env.sh"
require_ub_run
node_only=0 wrangler=0 unpacked=''
if [[ ${1:-} == --node-only ]]; then node_only=1; shift
elif [[ ${1:-} == --wrangler ]]; then wrangler=1; shift; fi
if ((node_only)) && [[ ${1:-} == --offline ]]; then FETCH_OFFLINE=1; shift; fi
[[ $# == 1 && $1 != -* ]] || die 'usage: packaging/linux/test-deps.sh [--node-only [--offline] | --wrangler] CHECKOUT'
checkout=$(cd -- "$1" && pwd)
work=$(mktemp -d)
trap 'rm -rf -- "$work" ${unpacked:+"$unpacked"}' EXIT

prepare_node() { # dir
    if [[ $("$1/bin/node" --version 2>/dev/null) != "v$NODE_VERSION" ]]; then
        fetch_pinned "https://nodejs.org/dist/v$NODE_VERSION/node-v$NODE_VERSION-linux-x64.tar.xz" "$work/node.tar.xz" "$NODE_SHA256" ||
            die 'Node.js is not available'
        unpacked=$1.new
        rm -rf -- "$unpacked"
        mkdir -p -- "$unpacked"
        tar -xJf "$work/node.tar.xz" -C "$unpacked" --strip-components 1
        [[ $("$unpacked/bin/node" --version) == "v$NODE_VERSION" ]] || die "Node.js $NODE_VERSION does not start in this Linux"
        rm -rf -- "$1"
        mv -T -- "$unpacked" "$1"
    fi
    "$1/bin/node" --version
}
prepare_wrangler() { # test-tools folder
    local dir=$1/wrangler js=node_modules/wrangler/bin/wrangler.js
    if [[ $(WRANGLER_SEND_METRICS=false "$1/node/bin/node" "$dir/$js" --version 2>/dev/null) != *"$WRANGLER_VERSION"* ]]; then
        unpacked=$dir.new
        rm -rf -- "$unpacked"
        PATH=$1/node/bin:$PATH npm_config_cache=$work/npm npm install --prefix "$unpacked" --no-audit --no-fund "wrangler@$WRANGLER_VERSION" ||
            die 'Wrangler could not be installed'
        [[ -f $unpacked/$js ]] || die 'Wrangler was not installed'
        rm -rf -- "$dir"
        mv -T -- "$unpacked" "$dir"
    fi
    echo "Wrangler $WRANGLER_VERSION in $dir"
}
prepare_python() { # interpreter dir
    [[ -x $2/bin/python ]] || "$1" -m venv "$2"
    "$2/bin/python" -m pip install --quiet --disable-pip-version-check --upgrade pip
    "$2/bin/python" -m pip install --quiet --disable-pip-version-check cryptography pillow numpy
    "$2/bin/python" -I -B -c 'import sys, cryptography, PIL, numpy; print(sys.version.split()[0], cryptography.__version__, PIL.__version__, numpy.__version__)'
}

if [[ -n ${UB_RUN_ID:-} ]]; then
    tools=${UB_PROJECT_CACHE:?ub-run did not set UB_PROJECT_CACHE}/test-tools
    python=$(command -v python3.12) || die 'python3.12 is missing in UbuntuBuild: check it with ub-doctor; nothing is installed for one project.'
    step "Node.js $NODE_VERSION in $tools/node"
    prepare_node "$tools/node"
    ((!node_only)) || exit 0
    step "Python environment in $tools/venv"
    prepare_python "$python" "$tools/venv"
    if ((wrangler)); then step "Wrangler $WRANGLER_VERSION"; prepare_wrangler "$tools"; fi
    exit 0
fi

((!wrangler)) || die '--wrangler is prepared in UbuntuBuild only'
[[ $(id -u) == 0 ]] || die 'run as root'
. /etc/os-release
[[ $ID == ubuntu && $VERSION_ID == 20.04 ]] || die "this is $PRETTY_NAME, not Ubuntu 20.04"
export DEBIAN_FRONTEND=noninteractive

step "Node.js $NODE_VERSION"
prepare_node /opt/node
ln -sf /opt/node/bin/node /usr/local/bin/node
((!node_only)) || exit 0

step 'Python 3.9 (Ubuntu 20.04 archive) and the test packages'
apt-get update -qq
apt-get install -y -qq --no-install-recommends python3.9 python3.9-venv >/dev/null
prepare_python python3.9 "$checkout/.venv"
