"""Takes what the game must know of Vela's strike clips out of vela.json into resources/moves/*.tres (LIMB-PATH):
the three moments, the way of the fist or the foot, the step of the body. Run it after every new export:
    python tools/moves_from_vela.py
The unit test combat.moves_agree_with_the_clips fails when it was forgotten."""
import json, pathlib, re

GAME = pathlib.Path(__file__).resolve().parent.parent / "game"
MOVES = {"01_jab": ("jab", 0.09, False), "05_hook": ("hook", 0.09, False), "11_roundhouse": ("kick", 0.16, True), "13_shove": ("shove", 0.16, True),
         "02_power_straight": ("cross", 0.09, False), "04_uppercut": ("uppercut", 0.09, False), "06_elbow": ("elbow", 0.09, False), "19_backfist": ("backfist", 0.09, False), "09_knee": ("knee", 0.12, True),
         "07_push_kick": ("push_kick", 0.16, True), "12_spinning_kick": ("spin_kick", 0.16, True), "20_back_kick": ("back_kick", 0.16, True)}  # clip, metres round the place that strikes (a fist; a foot from heel to toes; two palms), it needs the feet

vela = json.loads((GAME / "characters/vela/vela.json").read_text(encoding="utf-8"))
for name, (clip, radius, plants) in MOVES.items():
    file = GAME / f"resources/moves/{name}.tres"
    head, body = file.read_text(encoding="utf-8").split("[resource]\n")
    body = re.sub(r"^(clip|windup_time|strike_time|recovery_time|limb_path|limb_radius|plants|step_distance|step_time) = .*\n", "", body, flags=re.M)
    path = vela["strike_path"][clip]
    points = ", ".join("0, 0, 0, 0, 0, 0, " + ", ".join(f"{c:g}" for c in p) for p in path)
    sets_off, touches, back = vela["strike_s"][clip]
    new = f'clip = &"{clip}"\nwindup_time = {sets_off:g}\nstrike_time = {touches - sets_off:g}\nrecovery_time = {back - touches:g}\nlimb_path = SubResource("limb")\nlimb_radius = {radius:g}\n'
    if plants: new += "plants = true\n"
    if clip in vela["travel"]: new += "step_distance = {:g}\nstep_time = {:g}\n".format(*vela["travel"][clip])
    head = f'''[gd_resource type="VividMove" format=3]

[sub_resource type="Curve3D" id="limb"]
_data = {{
"points": PackedVector3Array({points}),
"tilts": PackedFloat32Array({", ".join("0" for _ in path)})
}}
point_count = {len(path)}

'''
    file.write_text(head + "[resource]\n" + body.rstrip("\n") + "\n" + new, encoding="utf-8", newline="\n")
    print(name, len(path), "points")
