#!/data/data/com.termux/files/usr/bin/sh

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
BRIDGE_DIR=$(CDPATH= cd -- "$SCRIPT_DIR/.." && pwd)

RISH=${RISH:-"$BRIDGE_DIR/rish/rish"}
RISH_LIB_DIR=${RISH_LIB_DIR:-"$BRIDGE_DIR/rish/lib/arm64-v8a"}
RISH_APPLICATION_ID=${RISH_APPLICATION_ID:-com.termux}

BUILD_DIR=${BUILD_DIR:-"$BRIDGE_DIR/build"}
BIN=${BIN:-"$BUILD_DIR/dsu_bridge"}

DEVICE_TMP=${DEVICE_TMP:-/data/local/tmp}
REMOTE_BIN=${REMOTE_BIN:-"$DEVICE_TMP/dsu_bridge"}
REMOTE_LOG=${REMOTE_LOG:-"$DEVICE_TMP/dsu-bridge.log"}
REMOTE_PID=${REMOTE_PID:-"$DEVICE_TMP/dsu-bridge.pid"}

die() {
    printf 'error: %s\n' "$*" >&2
    exit 1
}

check_rish() {
    [ -f "$RISH" ] || die "rish not found at $RISH (set RISH=/path/to/rish)"
    [ -d "$RISH_LIB_DIR" ] || die "rish libraries not found at $RISH_LIB_DIR (set RISH_LIB_DIR=...)"
}

rish_run() {
    check_rish
    RISH_APPLICATION_ID="$RISH_APPLICATION_ID" \
        LD_LIBRARY_PATH="$RISH_LIB_DIR" \
        sh "$RISH" -c "$1"
}

shell_quote() {
    printf "'%s'" "$(printf '%s' "$1" | sed "s/'/'\\\\''/g")"
}

quote_args() {
    for arg in "$@"; do
        printf ' '
        shell_quote "$arg"
    done
}
