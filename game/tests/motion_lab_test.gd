extends SceneTree
## The workshop of motions, checked by known answers. Godot_console.exe --headless --path game -s res://tests/motion_lab_test.gd
## Exit code = failures. Without the model (it is not in git) only the names are checked.

const Clip := preload("res://tools/motion_lab/motion_clip.gd")
const Figure := preload("res://tools/motion_lab/motion_figure.gd")
const Chain := preload("res://tools/motion_lab/motion_chain.gd")
const BoneNames := preload("res://tools/motion_lab/bone_names.gd")
const MODEL := "res://characters/vela/vela.glb"
const LIMBS := [["LeftUpperArm", "LeftLowerArm"], ["LeftLowerArm", "LeftHand"], ["RightUpperArm", "RightLowerArm"], ["RightLowerArm", "RightHand"],
	["LeftUpperLeg", "LeftLowerLeg"], ["LeftLowerLeg", "LeftFoot"], ["RightUpperLeg", "RightLowerLeg"], ["RightLowerLeg", "RightFoot"]]

var failed := 0


func _initialize() -> void:
	for pair: Array in [["mixamorig:LeftUpLeg", "LeftUpperLeg"], ["mixamorig_RightHandIndex2", "RightIndexIntermediate"], ["mixamorig:LeftHand", "LeftHand"], ["mixamorig:Spine2", "UpperChest"],
			["J_Bip_L_UpperLeg", "LeftUpperLeg"], ["J_Bip_R_Little1", "RightLittleProximal"], ["J_Bip_C_Hips", "Hips"], ["LeftFoot", "LeftFoot"], ["HairBack1", "HairBack1"]]:
		_check("name " + pair[0], BoneNames.common(pair[0]) == pair[1], BoneNames.common(pair[0]))
	if FileAccess.file_exists(MODEL): _with_model()
	print("[TEST] motion lab: ", failed, " failed")
	quit(failed)


func _with_model() -> void:
	var t0 := Time.get_ticks_msec()
	var scene: Node = Clip.load_scene(MODEL)
	var data: Dictionary = JSON.parse_string(FileAccess.get_file_as_string("res://characters/vela/vela.json"))
	var clips := {}
	for one: RefCounted in Clip.from_model(MODEL, data): clips[one.title] = one
	print("[TEST] motion lab: read ", clips.size(), " clips in ", Time.get_ticks_msec() - t0, " ms")
	var skeleton: Skeleton3D = scene.find_children("*", "Skeleton3D", true, false)[0]
	var vela: RefCounted = Figure.new(skeleton)

	# The way over to another skeleton, on her own one, must give back the clip.
	var worst := 0.0
	for name: String in ["hook", "kick", "run", "elbow"]:
		var clip: RefCounted = clips[name]
		vela.forget()
		var own := _whole(vela, clip, clip.length * 0.4)
		vela._fits[clip].own = false
		vela._fits[clip].laid.clear()
		for i in vela.count: vela._fits[clip].laid.append(vela._laid(clip, i))
		var over := _whole(vela, clip, clip.length * 0.4)
		for i in vela.count:
			if not vela.names[i].begins_with("Hair"): worst = maxf(worst, own[i].origin.distance_to(over[i].origin))
	vela.forget()
	_check("carried over to herself", worst < 0.002, "%.5f m" % worst)

	# A stranger: Mixamo names, arms spread at rest, legs a third longer. The limbs must point the same way.
	var stranger: RefCounted = Figure.new(_stranger(skeleton))
	worst = 0.0
	for name: String in ["hook", "kick", "run", "elbow"]:
		var clip: RefCounted = clips[name]
		for part: float in [0.0, 0.3, 0.6]:
			var a := _whole(vela, clip, clip.length * part)
			var b := _whole(stranger, clip, clip.length * part)
			for limb: Array in LIMBS:
				var i: int = vela.names.find(limb[0]); var k: int = vela.names.find(limb[1])
				worst = maxf(worst, rad_to_deg((a[k].origin - a[i].origin).angle_to(b[k].origin - b[i].origin)))
	_check("limbs of a stranger", worst < 0.5, "%.3f degrees off" % worst)

	# Twice in the mirror is the same; once puts the left hand where the right one was.
	var turns := _row(vela.count); var places := PackedVector3Array(); places.resize(vela.count)
	var plain := _whole(vela, clips["hook"], 0.2)
	var glass := _whole(vela, clips["hook"], 0.2, true)
	var l: int = vela.names.find("LeftHand"); var r: int = vela.names.find("RightHand")
	_check("mirror", glass[l].origin.distance_to(plain[r].origin * Vector3(-1, 1, 1)) < 0.002, "%.5f m" % glass[l].origin.distance_to(plain[r].origin * Vector3(-1, 1, 1)))

	# No jump where two motions meet: neither of the place nor of the speed; and the pose depends on the time alone.
	var chain: RefCounted = Chain.new()
	chain.figure = vela
	for name: String in ["jab", "uppercut", "push_kick", "hook"]: chain.add(clips[name])
	chain.links[1].mirrored = true
	chain.links[2].speed = 0.5
	chain.build()
	var jump := 0.0; var jerk := 0.0
	for k in 5:
		var t: float = chain.links[k].begins if k < 4 else chain.length - 1e-5
		if k == 0: continue
		var before := _at(chain, t - 0.0002); var just := _at(chain, t - 0.0001)
		var after := _at(chain, fmod(t + 0.0001, chain.length)); var later := _at(chain, fmod(t + 0.0002, chain.length))
		for bone: int in [l, r, vela.names.find("LeftFoot"), vela.names.find("Head")]:
			jump = maxf(jump, just[bone].origin.distance_to(after[bone].origin))
			jerk = maxf(jerk, ((just[bone].origin - before[bone].origin) - (later[bone].origin - after[bone].origin)).length() / 0.0001)
	_check("no jump where two meet", jump < 0.004, "%.5f m" % jump)
	_check("the speed goes on", jerk < 0.8, "%.3f m/s" % jerk)
	_check("length", is_equal_approx(chain.length, clips["jab"].length + clips["uppercut"].length + clips["push_kick"].length * 2.0 + clips["hook"].length), str(chain.length))
	var once := _at(chain, 1.0)[l].origin
	_at(chain, 0.1)
	_check("wound back it is the same", once == _at(chain, 1.0)[l].origin, "")

	t0 = Time.get_ticks_usec()
	for i in 200: places = chain.pose(i * 0.01, turns, places)
	print("[TEST] motion lab: a pose takes ", (Time.get_ticks_usec() - t0) / 200, " us")

	# A raw recording stands upright, looks ahead and has its feet near the ground.
	var file := ProjectSettings.globalize_path("res://").path_join("../../art/characters/vela/mocap/idle.npz")
	if FileAccess.file_exists(file):
		var raw: RefCounted = Clip.from_recording(file)
		var stands := _whole(vela, raw, 0.5)
		var foot: float = stands[vela.names.find("LeftFoot")].origin.y
		var home: float = skeleton.get_bone_global_rest(vela.names.find("LeftFoot")).origin.y
		_check("recording: feet on the ground", absf(foot - home) < 0.05, "%.3f m" % (foot - home))
		_check("recording: upright", stands[vela.names.find("Head")].origin.y > 1.3, str(stands[vela.names.find("Head")].origin))
		var toes: Vector3 = stands[vela.names.find("LeftToes")].origin - stands[vela.names.find("LeftFoot")].origin
		_check("recording: looks ahead", toes.normalized().z < -0.6, str(toes))
	_saved_chains(vela, clips)
	scene.free()


## The known combinations: every name in them is there, and where two motions meet no foot is flung faster than in a kick of its own
## (16.5 m/s). What the author saves ("Мои") is their own affair.
func _saved_chains(vela: RefCounted, clips: Dictionary) -> void:
	var by_key := {}
	for name: String in clips: by_key["vela/" + name] = clips[name]
	var count := 0
	var lost: Array[String] = []
	var worst := 0.0
	var where := ""
	var known := {}
	for file in DirAccess.get_files_at(Chain.SAVES):
		var name := file.get_basename()
		if file.get_extension() != "json" or Chain.saved(name).get("group", "Мои") == "Мои": continue
		var chain: RefCounted = Chain.new()
		chain.figure = vela
		lost.append_array(chain.take(name, by_key))
		chain.build()
		count += 1
		for i in range(1, chain.links.size()):
			var link: RefCounted = chain.links[i]
			var pair := "%s %.2f > %s %.2f" % [chain.links[i - 1].clip.title, chain.links[i - 1].to, link.clip.title, link.over]
			if known.has(pair): continue
			known[pair] = true
			var before: Array[Transform3D] = []
			for k in range(-1, 15):
				var now := _at(chain, link.begins + k / 60.0)
				if not before.is_empty():
					for foot: String in ["LeftFoot", "RightFoot"]:
						var speed: float = now[vela.names.find(foot)].origin.distance_to(before[vela.names.find(foot)].origin) * 60.0
						if speed > worst: worst = speed; where = pair
				before = now
	_check("known chains", count > 30 and lost.is_empty(), "%d, not found: %s" % [count, lost])
	_check("feet where they join", worst < 18.0, "%.1f m/s at most of %d joints, %s" % [worst, known.size(), where])


func _row(n: int) -> Array[Quaternion]:
	var row: Array[Quaternion] = []; row.resize(n)
	return row


func _join(figure: RefCounted, turns: Array[Quaternion], places: PackedVector3Array) -> Array[Transform3D]:
	var whole: Array[Transform3D] = []; whole.resize(figure.count)
	for i in figure.count:
		var own := Transform3D(Basis(turns[i]), places[i])
		whole[i] = whole[figure._parents[i]] * own if figure._parents[i] >= 0 else own
	return whole


func _whole(figure: RefCounted, clip: RefCounted, t: float, mirrored := false) -> Array[Transform3D]:
	var turns := _row(figure.count); var places := PackedVector3Array(); places.resize(figure.count)
	places = figure.pose(clip, t, mirrored, turns, places)
	return _join(figure, turns, places)


func _at(chain: RefCounted, t: float) -> Array[Transform3D]:
	var turns := _row(chain.figure.count); var places := PackedVector3Array(); places.resize(chain.figure.count)
	places = chain.pose(t, turns, places)
	return _join(chain.figure, turns, places)


func _stranger(of: Skeleton3D) -> Skeleton3D:
	var made := Skeleton3D.new()
	var back := {"UpperArm": "Arm", "LowerArm": "ForeArm", "UpperLeg": "UpLeg", "LowerLeg": "Leg", "Toes": "ToeBase", "Chest": "Spine1", "UpperChest": "Spine2"}
	for i in of.get_bone_count():
		var name := String(of.get_bone_name(i))
		var side := "Left" if name.begins_with("Left") else "Right" if name.begins_with("Right") else ""
		var part := name.trim_prefix(side)
		made.add_bone(("mixamorig_" + side + back[part]) if back.has(part) else ("mixamorig_" + name) if part in ["Hips", "Spine", "Neck", "Head", "Shoulder", "Hand", "Foot"] else name)
		made.set_bone_parent(i, of.get_bone_parent(i))
		var rest := of.get_bone_rest(i)
		if part == "UpperArm": # turned in the space of the model, by more than half a right angle
			var above := of.get_bone_global_rest(of.get_bone_parent(i)).basis
			rest.basis = above.inverse() * Basis(Vector3.BACK, -0.9 if side == "Left" else 0.9) * above * rest.basis
		if part in ["LowerLeg", "Foot"]: rest.origin *= 1.33
		made.set_bone_rest(i, rest)
	return made


func _check(what: String, good: bool, seen: String) -> void:
	if not good: failed += 1
	print("[TEST] motion lab: ", "ok   " if good else "FAIL ", what, "  ", seen)
