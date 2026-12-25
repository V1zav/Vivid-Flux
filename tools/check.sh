#!/usr/bin/env bash
# check.sh — one command before handing work over. Short summary on stdout, full output in
# game/logs/check/<step>.txt (git-ignored).
#
#   bash vividflux/tools/check.sh            # build + gdscript parse + resources + unit tests
#   bash vividflux/tools/check.sh --smoke    # + terrain smoke: carve/verify/cleanup, quitfar x4, farcarve, elements
#   bash vividflux/tools/check.sh --nobuild  # skip scons (DLL already current)
#
# Exit code 0 = all green. Stops at the first failing step.
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
REPO="$(dirname "$HERE")"
GAME="$REPO/game"
GODOT="${GODOT:-$REPO/../Godot_v4.6.1-stable_mono_win64/Godot_v4.6.1-stable_mono_win64_console.exe}"
OUT="$GAME/logs/check"
mkdir -p "$OUT"
SMOKE=0; BUILD=1
for a in "$@"; do
  case "$a" in --smoke) SMOKE=1;; --nobuild) BUILD=0;; esac
done

fail() { echo "FAIL $1 (see $OUT/$2.txt)"; tail -n 15 "$OUT/$2.txt"; exit 1; }
godot() { timeout "${T:-120}" "$GODOT" --headless --path "$GAME" "$@"; }

# 1. build (debug: VIVID_VERBOSE, PDB, VividSelfTest). Note: the editor holds the DLL.
if [ $BUILD = 1 ]; then
  (cd "$REPO/cpp" && scons platform=windows target=template_debug -j8) > "$OUT/build.txt" 2>&1 || fail build build
  grep -qE "error C|error LNK|fatal error" "$OUT/build.txt" && fail build build
  echo "ok   build ($(grep -c 'warning C' "$OUT/build.txt") warnings)"
fi

# 2. GDScript parse (every .gd, parse only)
: > "$OUT/gdscript.txt"; n=0; bad=0
while IFS= read -r f; do
  r="res://${f#$GAME/}"; n=$((n+1))
  if ! godot --check-only -s "$r" >> "$OUT/gdscript.txt" 2>&1; then bad=$((bad+1)); echo "  ^ $r" >> "$OUT/gdscript.txt"; fi
done < <(find "$GAME" -name "*.gd" -not -path "*/.godot/*" -not -path "*/addons/*")
grep -qE "SCRIPT ERROR|Parse Error|^ERROR:" "$OUT/gdscript.txt" && bad=$((bad+1))
[ $bad = 0 ] || fail gdscript gdscript
echo "ok   gdscript ($n files)"

# 3. every scene/resource loads and instantiates (UIDs, ext_resources, scripts)
godot -s res://tests/resource_check.gd > "$OUT/resources.txt" 2>&1 || fail resources resources
# A missing ext_resource does not fail the load — Godot only prints ERROR. Treat any as failure.
grep -q "^ERROR:" "$OUT/resources.txt" && fail "resources (ERROR lines)" resources
echo "ok   $(grep -o 'RESCHECK done.*' "$OUT/resources.txt")"

# 4. unit tests (C++ VividSelfTest; results also in logs/vividflux.log [TEST])
godot -s res://tests/unit_tests.gd > "$OUT/unit.txt" 2>&1 || { grep "\[TEST\] FAIL" "$GAME/logs/vividflux.log" >> "$OUT/unit.txt"; fail unit unit; }
echo "ok   $(grep -o 'TEST\] done.*' "$GAME/logs/vividflux.log")"

# 4b. the workshop of motions: transitions, other skeletons, recordings (tools/motion_lab)
godot -s res://tests/motion_lab_test.gd > "$OUT/motion_lab.txt" 2>&1 || fail "motion lab" motion_lab
grep -qE "SCRIPT ERROR|^ERROR:" "$OUT/motion_lab.txt" && fail "motion lab (ERROR lines)" motion_lab
echo "ok   $(grep -o 'motion lab: [0-9]* failed' "$OUT/motion_lab.txt")"

# 5. terrain smoke (optional, ~2 min)
if [ $SMOKE = 1 ]; then
  S="-s res://tests/edit_persist_smoke.gd --"
  : > "$OUT/smoke.txt"
  for m in cleanup carve verify; do
    godot $S $m >> "$OUT/smoke.txt" 2>&1 || fail "smoke $m" smoke
    grep -q "\[E\]" "$GAME/logs/vividflux.log" && { grep "\[E\]" "$GAME/logs/vividflux.log" >> "$OUT/smoke.txt"; fail "smoke $m [E]" smoke; }
  done
  restored=$(grep -c "EDIT-PERSIST\] restored" "$GAME/logs/vividflux.log")
  [ "$restored" -ge 1 ] || fail "smoke verify: nothing restored" smoke
  for d in 0 1 2 3; do godot $S quitfar quiet $d >> "$OUT/smoke.txt" 2>&1 || fail "smoke quitfar $d (crash? logs/fault.txt)" smoke; done
  godot $S cleanup >> "$OUT/smoke.txt" 2>&1
  godot $S seedhop quiet >> "$OUT/smoke.txt" 2>&1 || fail "smoke seedhop (a cut lost or in the wrong world after a seed change)" smoke
  godot $S cleanup >> "$OUT/smoke.txt" 2>&1
  godot $S farcarve quiet hm >> "$OUT/smoke.txt" 2>&1 || fail "smoke farcarve (far heightmap chunk shows no crater)" smoke
  godot $S farcarve quiet hm reload >> "$OUT/smoke.txt" 2>&1 || fail "smoke farcarve reload (far crater not restored)" smoke
  godot $S cleanup >> "$OUT/smoke.txt" 2>&1
  godot $S elements quiet >> "$OUT/smoke.txt" 2>&1 || fail "smoke elements (element data / beam VFX)" smoke
  godot $S burn quiet >> "$OUT/smoke.txt" 2>&1 || fail "smoke burn (filter carves terrain)" smoke
  godot $S cleanup >> "$OUT/smoke.txt" 2>&1
  godot --fixed-fps 60 -s res://tests/spell_lab_smoke.gd >> "$OUT/smoke.txt" 2>&1 || fail "smoke spell lab (beam vs wall rules)" smoke
  godot --fixed-fps 60 -s res://tests/placing_smoke.gd -- settings=user://smoke_settings.cfg >> "$OUT/smoke.txt" 2>&1 || fail "smoke placing (wall ghost, crosshair)" smoke
  godot --fixed-fps 60 -s res://tests/world_smoke.gd -- settings=user://smoke_settings.cfg >> "$OUT/smoke.txt" 2>&1 || fail "smoke world (gravity, movement, weather, traces, settings)" smoke
  godot --fixed-fps 60 -s res://tests/debris_smoke.gd -- settings=user://smoke_settings.cfg >> "$OUT/smoke.txt" 2>&1 || fail "smoke debris (cut-off ground falls, materials)" smoke
  godot --fixed-fps 60 -s res://tests/pieces_smoke.gd -- settings=user://smoke_settings.cfg >> "$OUT/smoke.txt" 2>&1 || fail "smoke pieces (cut, shatter, merge, press in, slide)" smoke
  godot --fixed-fps 60 -s res://tests/bubble_smoke.gd -- settings=user://smoke_settings.cfg >> "$OUT/smoke.txt" 2>&1 || fail "smoke bubble (gravity picks up ground at rest, it falls and breaks)" smoke
  godot --fixed-fps 60 -s res://tests/far_smoke.gd -- settings=user://smoke_settings.cfg keep >> "$OUT/smoke.txt" 2>&1 || fail "smoke far (far land does not show a felled mountain)" smoke
  godot --fixed-fps 60 -s res://tests/far_smoke.gd -- settings=user://smoke_settings.cfg reload >> "$OUT/smoke.txt" 2>&1 || fail "smoke far reload" smoke
  godot --fixed-fps 60 -s res://tests/walk_smoke.gd -- settings=user://smoke_settings.cfg >> "$OUT/smoke.txt" 2>&1 || fail "smoke walk (cracks stay open and are stepped over, nobody is buried)" smoke
  godot --fixed-fps 60 -s res://tests/water_smoke.gd -- settings=user://smoke_settings.cfg >> "$OUT/smoke.txt" 2>&1 || fail "smoke water (floating, current, puddles)" smoke
  for m in "" only=keep only=reload; do
    godot --fixed-fps 60 -s res://tests/rewind_smoke.gd -- settings=user://smoke_settings.cfg $m >> "$OUT/smoke.txt" 2>&1 || fail "smoke rewind $m (blows taken back: land, pieces, water; after a reload)" smoke
  done
  grep -q "SCRIPT ERROR" "$OUT/smoke.txt" && fail "smoke: GDScript runtime error" smoke
  echo "ok   smoke (carve/verify restored=$restored, quitfar x4, seedhop, farcarve, elements, burn, spell lab, placing, world, debris, pieces, far, walk, water, rewind)"
  : > "$OUT/enemy.txt"
  for m in lab land; do
    godot --fixed-fps 60 -s res://tests/enemy_smoke.gd -- $m settings=user://smoke_settings.cfg >> "$OUT/enemy.txt" 2>&1 || fail "smoke enemies $m (contract, ways, budget / far ones on the land)" enemy
  done
  godot --fixed-fps 60 -s res://tests/strike_smoke.gd >> "$OUT/enemy.txt" 2>&1 || fail "smoke strikes (who is hit, how far the beast goes)" enemy
  godot --fixed-fps 60 -s res://tests/fight_smoke.gd >> "$OUT/enemy.txt" 2>&1 || fail "smoke fight (controls, guard, parry, cancels)" enemy
  grep -q "SCRIPT ERROR" "$OUT/enemy.txt" && fail "smoke enemies: GDScript runtime error" enemy
  echo "ok   enemies ($(grep -cE "(ENEMY|STRIKE|FIGHT) PASS" "$OUT/enemy.txt") checks, strikes and guard among them)"
fi
echo "ALL GREEN"
