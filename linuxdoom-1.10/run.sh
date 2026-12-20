#!/bin/sh
#
# Run linuxxdoom for testing.
#
# The X11 code needs an 8-bit PseudoColor display, which modern X servers
# (XWayland included) don't offer. So this starts Xephyr, a nested X server,
# with an 8-bit screen, and runs the game inside it.
#
# Usage:
#   ./run.sh                 default test args (see DEFAULT_ARGS)
#   ./run.sh -warp 1 3       your own args replace the defaults
#   ./run.sh -2              no -warp: title screen and menu
#
# Environment:
#   DOOMWADDIR    folder with the IWAD (default: wads/ next to this script)
#   DOOM_DISPLAY  display number for Xephyr (default: :2)
#
# Needs: sudo dnf install xorg-x11-server-Xephyr

# -2: 640x400 window   -skill 3: Hurt Me Plenty   -warp 1 1: start in E1M1
DEFAULT_ARGS="-2 -skill 3 -warp 1 1"

set -e

here=$(cd "$(dirname "$0")" && pwd)
doom="$here/linux/linuxxdoom"

export DOOMWADDIR="${DOOMWADDIR:-$here/wads}"
doom_display="${DOOM_DISPLAY:-:2}"

if [ $# -eq 0 ]; then
    # shellcheck disable=SC2086
    set -- $DEFAULT_ARGS
fi

if [ ! -x "$doom" ]; then
    echo "run.sh: $doom not found; run make first" >&2
    exit 1
fi

if ! ls "$DOOMWADDIR"/*.wad >/dev/null 2>&1; then
    echo "run.sh: no .wad files in $DOOMWADDIR" >&2
    exit 1
fi

if ! command -v Xephyr >/dev/null 2>&1; then
    echo "run.sh: Xephyr not found; run: sudo dnf install xorg-x11-server-Xephyr" >&2
    exit 1
fi

# Window size follows the -1/-2/-3/-4 scale flag (the game is 320x200).
scale=1
for arg in "$@"; do
    case "$arg" in
        -1|-2|-3|-4) scale=${arg#-} ;;
    esac
done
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

echo "run.sh: DOOMWADDIR=$DOOMWADDIR DISPLAY=$doom_display${started_xephyr:+ (Xephyr)}"
echo "run.sh: $doom $*"

# Not exec: the trap above stops Xephyr when the game exits.
cd "$here"
DISPLAY="$doom_display" "$doom" "$@"
