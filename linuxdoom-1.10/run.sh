#!/bin/sh
#
# Run linuxxdoom for testing.
#
# The X11 code needs an 8-bit PseudoColor display, which modern X servers
# (XWayland included) don't offer. So this starts Xephyr, a nested X server,
# with an 8-bit screen, and runs the game inside it.
#
# Settings (WAD, skill, start map, scale, keys) are in doomconfig.h.
#
# Usage:
#   ./run.sh                 start at CFG_START_MAP (E1M1)
#   ./run.sh -warp 3         start at E1M3
#
# Environment:
#   DOOM_DISPLAY  display number for Xephyr (default: :2)
#
# Needs: sudo dnf install xorg-x11-server-Xephyr

set -e

here=$(cd "$(dirname "$0")" && pwd)
doom="$here/linux/linuxxdoom"
doom_display="${DOOM_DISPLAY:-:2}"

if [ ! -x "$doom" ]; then
    echo "run.sh: $doom not found; run make first" >&2
    exit 1
fi

if ! command -v Xephyr >/dev/null 2>&1; then
    echo "run.sh: Xephyr not found; run: sudo dnf install xorg-x11-server-Xephyr" >&2
    exit 1
fi

# Window size follows CFG_SCREEN_SCALE (the game is 320x200).
scale=$(sed -n 's/^#define[[:space:]]*CFG_SCREEN_SCALE[[:space:]]*\([0-9]\).*/\1/p' \
    "$here/doomconfig.h")
scale=${scale:-1}
width=$((320 * scale))
height=$((200 * scale))

# Started over SSH: show the window on the local desktop's X server.
if [ -z "$DISPLAY" ]; then
    export DISPLAY=:0
    if [ -z "$XAUTHORITY" ]; then
        for f in /run/user/"$(id -u)"/.mutter-Xwaylandauth.*; do
            [ -e "$f" ] && export XAUTHORITY="$f" && break
        done
    fi
fi

socket="/tmp/.X11-unix/X${doom_display#:}"
started_xephyr=""

if [ ! -S "$socket" ]; then
    Xephyr "$doom_display" -screen "${width}x${height}x8" -title "linuxxdoom" \
        -no-host-grab >/dev/null 2>&1 &
    xephyr_pid=$!
    started_xephyr=1
    trap 'kill "$xephyr_pid" 2>/dev/null' EXIT INT TERM

    i=0
    while [ ! -S "$socket" ]; do
        i=$((i + 1))
        if [ $i -gt 50 ] || ! kill -0 "$xephyr_pid" 2>/dev/null; then
            echo "run.sh: Xephyr did not start on $doom_display" >&2
            exit 1
        fi
        sleep 0.1
    done
fi

echo "run.sh: DISPLAY=$doom_display${started_xephyr:+ (Xephyr)} $doom $*"

# The WAD path in doomconfig.h is relative to this folder.
# Not exec: the trap above stops Xephyr when the game exits.
cd "$here"
DISPLAY="$doom_display" "$doom" "$@"
