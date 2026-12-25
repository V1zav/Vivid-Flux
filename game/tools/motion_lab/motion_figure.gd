extends RefCounted
## The body a motion is shown on. A motion of its own skeleton is taken as it is; one of another skeleton keeps the
## directions of the bones, the lengths are those of this body (the way of vela_mocap.py, for any two skeletons with humanoid names).

const TOWARDS := {"UpperArm": "LowerArm", "LowerArm": "Hand", "Hand": "MiddleProximal", "UpperLeg": "LowerLeg", "LowerLeg": "Foot", "Foot": "Toes"}
const BoneNames := preload("res://tools/motion_lab/bone_names.gd")
const FINGERS: Array[String] = ["Thumb", "Index", "Middle", "Ring", "Little"]

var skeleton: Skeleton3D
var count := 0
var names: Array[String] = []
var _parents := PackedInt32Array()
var _rest_turns: Array[Quaternion] = []
var _rest_places := PackedVector3Array()
var _stands: Array[Transform3D] = []
var _twin := PackedInt32Array()       # the same bone on the other side
var _fist: Array = []                 # local turns of the fingers for recordings, that have none of ours
var _fits := {}                       # clip: how it is carried over


func _init(p_skeleton: Skeleton3D) -> void:
	skeleton = p_skeleton
	count = skeleton.get_bone_count()
	for i in count:
		names.append(BoneNames.common(skeleton.get_bone_name(i)))
		_parents.append(skeleton.get_bone_parent(i))
		_rest_turns.append(skeleton.get_bone_rest(i).basis.get_rotation_quaternion())
		_rest_places.append(skeleton.get_bone_rest(i).origin)
		_stands.append(skeleton.get_bone_global_rest(i))
	for i in count:
		var o := names.find(names[i].replace("Left", "@").replace("Right", "Left").replace("@", "Right"))
		_twin.append(o if o >= 0 and not names[i].begins_with("Hair") else i)


## The hands of this clip are lent to recordings.
func lend_hands(clip: RefCounted) -> void:
	var turns: Array[Quaternion] = []; turns.resize(clip.bones.size())
	var places := PackedVector3Array(); places.resize(clip.bones.size())
	clip.read(0.0, turns, places)
	_fist.resize(count)
	for i in count:
		if FINGERS.any(func(f): return names[i].contains(f)) and clip.bone(names[i]) >= 0: _fist[i] = turns[clip.bone(names[i])]


func _fit(clip: RefCounted) -> Dictionary:
	if _fits.has(clip): return _fits[clip]
	var fit := {"from": PackedInt32Array(), "own": not clip.raw, "laid": [], "leg": 1.0}
	for i in count:
		var s: int = clip.bone(names[i])
		fit.from.append(s)
		if s >= 0 and not clip.raw and not (clip.rests[s] as Transform3D).is_equal_approx(skeleton.get_bone_rest(i)): fit.own = false
		if s < 0 and not clip.raw and not names[i].begins_with("Hair"): fit.own = false
	if not fit.own:
		for i in count: fit.laid.append(_laid(clip, i))
		var mine := _length("UpperLeg", "LowerLeg") + _length("LowerLeg", "Foot")
		var its := 0.0
		if clip.raw: its = clip.stands[clip.bone("LeftUpperLeg")].origin.length() + clip.stands[clip.bone("LeftLowerLeg")].origin.length()
		elif clip.bone("LeftFoot") >= 0: its = clip.stands[clip.bone("LeftUpperLeg")].origin.distance_to(clip.stands[clip.bone("LeftLowerLeg")].origin) + clip.stands[clip.bone("LeftLowerLeg")].origin.distance_to(clip.stands[clip.bone("LeftFoot")].origin)
		if its > 0.0 and mine > 0.0: fit.leg = mine / its
	_fits[clip] = fit
	return fit


func forget() -> void:
	_fits.clear()


func _length(a: String, b: String) -> float:
	var i := names.find("Left" + a); var k := names.find("Left" + b)
	return _stands[i].origin.distance_to(_stands[k].origin) if i >= 0 and k >= 0 else 0.0


## The turn that lays a limb of this body at rest along the same limb of the other one at rest: arms hang here, are spread there.
func _laid(clip: RefCounted, i: int) -> Quaternion:
	var side := "Left" if names[i].begins_with("Left") else "Right" if names[i].begins_with("Right") else ""
	var part := names[i].trim_prefix(side)
	if part == "Toes": return _laid(clip, names.find(side + "Foot"))
	if side == "" or not TOWARDS.has(part): return Quaternion.IDENTITY
	var next := names.find(side + TOWARDS[part])
	var s: int = clip.bone(names[i])
	if next < 0 or s < 0: return Quaternion.IDENTITY
	var mine := _stands[next].origin - _stands[i].origin
	var its: Vector3
	if clip.raw: its = clip.stands[s].origin
	else:
		var n: int = clip.bone(side + TOWARDS[part])
		if n < 0: return Quaternion.IDENTITY
		its = clip.stands[n].origin - clip.stands[s].origin
	if part == "Foot": # soles stay flat: only where the toes point
		mine.y = 0.0; its.y = 0.0
	if mine.length() < 1e-4 or its.length() < 1e-4: return Quaternion.IDENTITY
	var before := _laid(clip, names.find(side + "LowerArm")) if part == "Hand" else Quaternion.IDENTITY # the hand goes with its arm
	mine = before * mine
	return Quaternion(mine.normalized(), its.normalized()) * before


## The pose of the clip at `t` on this body. `mirrored`: left for right, as in a glass.
func pose(clip: RefCounted, t: float, mirrored: bool, turns: Array[Quaternion], places: PackedVector3Array, home := 0.0) -> PackedVector3Array:
	var fit := _fit(clip)
	var from: PackedInt32Array = fit.from
	var n: int = clip.bones.size()
	if fit.own:
		var own: Array[Quaternion] = []; own.resize(n)
		var at := PackedVector3Array(); at.resize(n)
		clip.read(t, own, at)
		for i in count:
			turns[i] = own[from[i]] if from[i] >= 0 else _rest_turns[i]
			places[i] = at[from[i]] if from[i] >= 0 else _rest_places[i]
	else:
		var turned: Array[Quaternion] = []; turned.resize(n)
		var shifts := PackedVector3Array(); shifts.resize(n)
		var hips: Vector3 = clip.read_turned(t, turned, shifts)
		var whole: Array[Quaternion] = []; whole.resize(count)
		for i in count:
			var above := whole[_parents[i]] if _parents[i] >= 0 else Quaternion.IDENTITY
			if from[i] >= 0:
				whole[i] = turned[from[i]] * (fit.laid[i] as Quaternion) * _stands[i].basis.get_rotation_quaternion()
				turns[i] = (above.inverse() * whole[i]).normalized()
			else:
				turns[i] = _fist[i] if not _fist.is_empty() and _fist[i] != null else _rest_turns[i]
				whole[i] = above * turns[i]
			places[i] = _rest_places[i]
			if from[i] >= 0 and _parents[i] >= 0: places[i] += _stands[_parents[i]].basis.inverse() * shifts[from[i]] * fit.leg
		var h := names.find("Hips")
		if h >= 0:
			var stand: Vector3
			if clip.raw: # it knows the middle between the hip joints
				var first: Vector3 = clip._hips[clampi(int(home * clip.RAW_FPS), 0, clip._hips.size() - 1)]
				var middle := (_stands[names.find("LeftUpperLeg")].origin + _stands[names.find("RightUpperLeg")].origin) * 0.5
				stand = (hips - Vector3(first.x, 0.0, first.z)) * fit.leg + turned[from[h]] * (_stands[h].origin - middle)
			else:
				stand = _stands[h].origin + (hips - (clip.stands[clip.bone("Hips")] as Transform3D).origin) * fit.leg
			var p := _parents[h]
			places[h] = (_stands[p].affine_inverse() * stand) if p >= 0 else stand
	if mirrored:
		var was := turns.duplicate()
		var were := places.duplicate()
		for i in count:
			if names[i].begins_with("Hair"): continue
			var q: Quaternion = was[_twin[i]]; var p := were[_twin[i]]
			turns[i] = Quaternion(q.x, -q.y, -q.z, q.w)
			places[i] = Vector3(-p.x, p.y, p.z)
	return places


func show_pose(turns: Array[Quaternion], places: PackedVector3Array) -> void:
	for i in count:
		skeleton.set_bone_pose_rotation(i, turns[i])
		skeleton.set_bone_pose_position(i, places[i])
