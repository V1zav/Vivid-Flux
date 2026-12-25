extends RefCounted
## One motion of one skeleton, whatever file it came from: a clip of a model (.glb, .fbx) or a raw recording of Kimodo (.npz).
## It gives either the poses as they are in the file (for the skeleton they were made for), or how far every bone is turned
## from its rest in the space of the model: that is what fits any other skeleton with the same names (motion_figure.gd).

const JOINTS: Array[String] = ["Hips", "Spine1", "Spine2", "Chest", "Neck1", "Neck2", "Head", "HeadEnd", "Jaw", "LeftEye", "RightEye"] # .. arms and legs: see _joint_names
## Bone of a humanoid: joint of Kimodo.
const TRUNK := {"Hips": "Hips", "Spine": "Spine1", "Chest": "Spine2", "UpperChest": "Chest", "Neck": "Neck2", "Head": "Head"}
const LIMBS := {"Shoulder": "Shoulder", "UpperArm": "Arm", "LowerArm": "ForeArm", "Hand": "Hand", "UpperLeg": "Leg", "LowerLeg": "Shin", "Foot": "Foot", "Toes": "ToeBase"}
const RAW_FPS := 30.0
const BoneNames := preload("res://tools/motion_lab/bone_names.gd")

var title := ""
var file := ""
var length := 0.0
var loops := false
var raw := false                 # a recording: a draft, nothing is held to the ground
var marks := PackedFloat32Array() # s: sets off, touches, may be followed by another
var travel := Vector2.ZERO       # metres ahead, seconds: what the game walks under this clip
var pace := 0.0                  # m/s, of a gait
var slide := Vector2.ZERO        # metres to the right and ahead: a dodge

# of the skeleton it was made for
var bones: Array[String] = []
var parents := PackedInt32Array()
var rests: Array[Transform3D] = []   # local
var stands: Array[Transform3D] = []  # in the space of the model
var _index := {}

var _animation: Animation
var _turn_track := PackedInt32Array()
var _place_track := PackedInt32Array()
var _turns: Array = []               # raw: per bone the turns, frame by frame
var _hips := PackedVector3Array()    # raw: the middle between the hip joints


func bone(p_name: String) -> int:
	return _index.get(p_name, -1)


## All clips of a model file. `data` is the .json beside it, if there is one.
static func from_model(path: String, data: Dictionary) -> Array:
	var made: Array = []
	var scene := load_scene(path)
	if scene == null: return made
	var skeletons := scene.find_children("*", "Skeleton3D", true, false)
	var players := scene.find_children("*", "AnimationPlayer", true, false)
	if skeletons.is_empty() or players.is_empty():
		scene.free()
		return made
	var skeleton: Skeleton3D = skeletons[0]
	var player: AnimationPlayer = players[0]
	for one in player.get_animation_list():
		if one == "RESET": continue
		var clip: RefCounted = new()
		clip.title = one.trim_suffix("-loop")
		clip.file = path
		clip._animation = player.get_animation(one)
		clip.length = clip._animation.length
		clip.loops = one.ends_with("-loop") or clip._animation.loop_mode != Animation.LOOP_NONE
		clip._animation.loop_mode = Animation.LOOP_NONE # the time is ours
		clip._take_skeleton(skeleton)
		clip._find_tracks()
		var base: String = clip.title.trim_suffix("_step").trim_suffix("_run")
		if data.get("strike_s", {}).has(base): clip.marks = PackedFloat32Array(data["strike_s"][base])
		if data.get("travel", {}).has(base) and data["travel"][base] is Array: clip.travel = Vector2(data["travel"][base][0], data["travel"][base][1])
		if data.get("slides", {}).has(base): clip.slide = Vector2(data["slides"][base][0], data["slides"][base][1])
		clip.pace = data.get("speed_m_per_s", {}).get(one, data.get("speed_m_per_s", {}).get(clip.title + "-loop", 0.0))
		made.append(clip)
	scene.free()
	return made


## Reads the file itself, not what the editor imported: a new export is here at once.
static func load_scene(path: String) -> Node:
	var reader: GLTFDocument = FBXDocument.new() if path.get_extension().to_lower() == "fbx" else GLTFDocument.new()
	var state: GLTFState = FBXState.new() if path.get_extension().to_lower() == "fbx" else GLTFState.new()
	if reader.append_from_file(path, state) != OK: return null
	return reader.generate_scene(state, 60.0, false, true)


func _take_skeleton(skeleton: Skeleton3D) -> void:
	for i in skeleton.get_bone_count():
		bones.append(BoneNames.common(skeleton.get_bone_name(i)))
		_index[bones[i]] = i
		parents.append(skeleton.get_bone_parent(i))
		rests.append(skeleton.get_bone_rest(i))
		stands.append(skeleton.get_bone_global_rest(i))


func _find_tracks() -> void:
	_turn_track.resize(bones.size()); _turn_track.fill(-1)
	_place_track.resize(bones.size()); _place_track.fill(-1)
	for t in _animation.get_track_count():
		var i := bone(BoneNames.common(_animation.track_get_path(t).get_concatenated_subnames()))
		if i < 0: continue
		match _animation.track_get_type(t):
			Animation.TYPE_ROTATION_3D: _turn_track[i] = t
			Animation.TYPE_POSITION_3D: _place_track[i] = t


## Local poses as in the file, bone by bone of its own skeleton.
func read(t: float, turns: Array[Quaternion], places: PackedVector3Array) -> void:
	t = clampf(t, 0.0, length)
	for i in bones.size():
		turns[i] = _animation.rotation_track_interpolate(_turn_track[i], t) if _turn_track[i] >= 0 else rests[i].basis.get_rotation_quaternion()
		places[i] = _animation.position_track_interpolate(_place_track[i], t) if _place_track[i] >= 0 else rests[i].origin


## Turns away from the rest in the space of the model, by bone of its own skeleton, and how far each is shifted in its joint
## (helpers of the shoulders, by millimetres); returns where its hips are.
func read_turned(t: float, turned: Array[Quaternion], shifts: PackedVector3Array) -> Vector3:
	if raw:
		var at := clampf(t * RAW_FPS, 0.0, _hips.size() - 1.0)
		var a := int(at)
		var b := mini(a + 1, _hips.size() - 1)
		for i in bones.size():
			turned[i] = (_turns[i][a] as Quaternion).slerp(_turns[i][b], at - a)
		return _hips[a].lerp(_hips[b], at - a)
	var n := bones.size()
	var turns: Array[Quaternion] = []; turns.resize(n)
	var places := PackedVector3Array(); places.resize(n)
	read(t, turns, places)
	var whole: Array[Transform3D] = []; whole.resize(n)
	for i in n:
		var own := Transform3D(Basis(turns[i]), places[i])
		whole[i] = whole[parents[i]] * own if parents[i] >= 0 else own
		turned[i] = whole[i].basis.get_rotation_quaternion() * stands[i].basis.get_rotation_quaternion().inverse()
		shifts[i] = (stands[parents[i]].basis if parents[i] >= 0 else Basis.IDENTITY) * (places[i] - rests[i].origin)
	return whole[maxi(bone("Hips"), 0)].origin


# ---- raw recordings

static func _joint_names() -> Array[String]:
	var names := JOINTS.duplicate()
	for side: String in ["Left", "Right"]:
		names.append_array([side + "Shoulder", side + "Arm", side + "ForeArm", side + "Hand"])
		for finger: Array in [["Thumb", 3], ["Index", 4], ["Middle", 4], ["Ring", 4], ["Pinky", 4]]:
			for k in finger[1]: names.append(side + "Hand" + finger[0] + str(k + 1))
			names.append(side + "Hand" + finger[0] + "End")
	for side: String in ["Left", "Right"]:
		for part: String in ["Leg", "Shin", "Foot", "ToeBase", "ToeEnd"]: names.append(side + part)
	return names


## Kimodo: 77 joints, turns counted from a T pose, y up, looks along +z. Ours look along -z: half a turn about y.
static func from_recording(path: String) -> RefCounted:
	var turns := _read_array(path, "global_rot_mats.npy")
	var places := _read_array(path, "posed_joints.npy")
	if turns.is_empty() or places.is_empty() or places.size() % (77 * 3) or turns.size() != places.size() * 3: return null
	var clip: RefCounted = new()
	clip.title = path.get_file().get_basename()
	clip.file = path
	clip.raw = true
	var frames := places.size() / (77 * 3)
	clip.length = (frames - 1) / RAW_FPS
	var names := _joint_names()
	var joint_of := TRUNK.duplicate()
	for side: String in ["Left", "Right"]:
		for part: String in LIMBS: joint_of[side + part] = side + LIMBS[part]
	var turn_of := func(j: int, f: int) -> Basis:
		var k := (f * 77 + j) * 9
		return Basis(Vector3(turns[k], turns[k + 3], turns[k + 6]), Vector3(turns[k + 1], turns[k + 4], turns[k + 7]), Vector3(turns[k + 2], turns[k + 5], turns[k + 8]))
	var place_of := func(j: int, f: int) -> Vector3:
		var k := (f * 77 + j) * 3
		return Vector3(places[k], places[k + 1], places[k + 2])
	# The T pose itself is not in the file: every bone is seen from the joint above it, that gives where the next one is.
	var stand := {"Hips": Vector3.ZERO}
	for pair: Array in [["LeftLeg", "LeftShin"], ["LeftShin", "LeftFoot"], ["LeftFoot", "LeftToeBase"], ["LeftArm", "LeftForeArm"], ["LeftForeArm", "LeftHand"], ["LeftHand", "LeftHandMiddle1"],
			["RightLeg", "RightShin"], ["RightShin", "RightFoot"], ["RightFoot", "RightToeBase"], ["RightArm", "RightForeArm"], ["RightForeArm", "RightHand"], ["RightHand", "RightHandMiddle1"]]:
		var a := names.find(pair[0]); var b := names.find(pair[1]); var way := Vector3.ZERO
		for f in range(0, frames, 5): way += (turn_of.call(a, f) as Basis).transposed() * (place_of.call(b, f) - place_of.call(a, f))
		way /= ceilf(frames / 5.0)
		stand[pair[0]] = Vector3(-way.x, way.y, -way.z)
	for name: String in joint_of:
		var j := names.find(joint_of[name])
		clip._index[name] = clip.bones.size()
		clip.bones.append(name)
		clip.parents.append(-1)
		var row: Array[Quaternion] = []
		for f in frames:
			var q: Quaternion = (turn_of.call(j, f) as Basis).orthonormalized().get_rotation_quaternion()
			q = Quaternion(-q.x, q.y, -q.z, q.w)
			row.append(q if row.is_empty() or q.dot(row[-1]) >= 0.0 else -q)
		clip._turns.append(row)
		clip.stands.append(Transform3D(Basis.IDENTITY, stand.get(joint_of[name], Vector3.ZERO))) # origin: the way to the next bone
	var l := names.find("LeftLeg"); var r := names.find("RightLeg")
	for f in frames:
		var m: Vector3 = (place_of.call(l, f) + place_of.call(r, f)) * 0.5
		clip._hips.append(Vector3(-m.x, m.y, -m.z))
	return clip


## One array of numbers out of an .npz: a zip of .npy, each a line of text and then plain floats.
static func _read_array(path: String, inside: String) -> PackedFloat32Array:
	var zip := ZIPReader.new()
	if zip.open(path) != OK: return PackedFloat32Array()
	var bytes := zip.read_file(inside) if zip.file_exists(inside) else PackedByteArray()
	zip.close()
	if bytes.size() < 12 or bytes.slice(1, 6).get_string_from_ascii() != "NUMPY": return PackedFloat32Array()
	var from := 10 + bytes.decode_u16(8) if bytes[6] == 1 else 12 + bytes.decode_u32(8)
	if not bytes.slice(10, from).get_string_from_ascii().contains("<f4"): return PackedFloat32Array()
	return bytes.slice(from).to_float32_array()
