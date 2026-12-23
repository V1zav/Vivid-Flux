#!/usr/bin/env bash
# Runs a rendered test without taking the mouse or the keyboard from whoever works at the computer:
# the window opens in the background. A click on it takes the controls (tests/hands.gd).
#   bash tools/play.sh -s res://tests/debris_film.gd -- scene=peak
# game/override.cfg must give the project a name of its own (config/name="Vivid Flux Save"): user:// comes
# from it, and without it a test writes into the player's saves. The file is put back afterwards.
set -u
GAME="$(cd "$(dirname "$0")/../game" && pwd)"
GODOT="${GODOT:-$GAME/../../Godot_v4.6.1-stable_mono_win64/Godot_v4.6.1-stable_mono_win64_console.exe}"
OVER="$GAME/override.cfg"; KEEP="$GAME/logs/override.kept.cfg"
[ -e "$KEEP" ] && { echo "$KEEP exists: another play.sh runs, or one was killed (then move it back to $OVER)" >&2; exit 1; }
grep -qE '^config/name="Vivid Flux .+"' "$OVER" 2>/dev/null || { echo "refused: $OVER does not name a save folder of its own" >&2; exit 1; }
cp "$OVER" "$KEEP" || exit 1
trap 'mv -f "$KEEP" "$OVER"' EXIT
printf '\n[display]\n\nwindow/size/no_focus=true\n' >> "$OVER"
timeout "${T:-90}" "$GODOT" --path "$GAME" "$@"
