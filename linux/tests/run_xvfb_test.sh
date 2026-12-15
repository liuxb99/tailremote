#!/bin/sh
# Run an X11-dependent test binary under a private Xvfb display.
# Usage: run_xvfb_test.sh <binary> [args...]
# Exit 77 (ctest SKIP) when Xvfb is unavailable or fails to start.
set -u
BIN="${1:-}"
if [ -z "$BIN" ]; then echo "usage: $0 <binary>" >&2; exit 2; fi
shift
if ! command -v Xvfb >/dev/null 2>&1; then
  echo "SKIP Xvfb not found"
  exit 77
fi
DISP="${TR_TEST_DISPLAY:-:98}"
NUM=$(printf '%s' "$DISP" | tr -d ':')
SOCK="/tmp/.X11-unix/X${NUM}"
mkdir -p /tmp/.X11-unix 2>/dev/null || true
rm -f "/tmp/.X${NUM}-lock" 2>/dev/null || true
Xvfb "$DISP" -screen 0 1920x1080x24 >/dev/null 2>&1 &
PID=$!
cleanup() {
  kill "$PID" 2>/dev/null || true
  wait "$PID" 2>/dev/null || true
}
trap cleanup EXIT INT TERM
i=0
while [ ! -S "$SOCK" ] && [ $i -lt 50 ]; do
  sleep 0.1
  i=$((i + 1))
done
if [ ! -S "$SOCK" ]; then
  echo "SKIP Xvfb socket ${SOCK} did not appear"
  exit 77
fi
DISPLAY="$DISP" TAILREMOTE_BACKEND=x11 "$BIN" "$@"
RC=$?
exit $RC
