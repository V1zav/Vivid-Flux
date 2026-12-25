extends RefCounted
## One set of names for the bones of any character: those of Godot's humanoid (SkeletonProfileHumanoid), which ours have already.
## Known besides them: Mixamo ("mixamorig:LeftUpLeg") and VRoid / VRM ("J_Bip_L_UpperLeg"). An unknown name stays as it is.

const MIXAMO := {"Spine": "Spine", "Spine1": "Chest", "Spine2": "UpperChest", "Arm": "UpperArm", "ForeArm": "LowerArm", "UpLeg": "UpperLeg", "Leg": "LowerLeg", "ToeBase": "Toes"}
const VROID := {"Spine": "Spine", "Chest": "Chest", "UpperChest": "UpperChest", "ToeBase": "Toes"}
const FINGERS := {"Thumb": "Thumb", "Index": "Index", "Middle": "Middle", "Ring": "Ring", "Pinky": "Little", "Little": "Little"}


static func common(name: String) -> String:
	if name.begins_with("mixamorig"):
		var part := name.trim_prefix("mixamorig").lstrip("0123456789:_")
		var side := _side_of(part)
		part = part.trim_prefix(side)
		return side + (_finger(part.trim_prefix("Hand")) if part != "Hand" and part.begins_with("Hand") else MIXAMO.get(part, part))
	if name.begins_with("J_Bip_"):
		var side: String = {"L": "Left", "R": "Right"}.get(name.get_slice("_", 2), "")
		var part := name.get_slice("_", 3)
		var finger := _finger(part)
		return side + (finger if finger != part else VROID.get(part, part))
	return name


static func _side_of(part: String) -> String:
	return "Left" if part.begins_with("Left") else "Right" if part.begins_with("Right") else ""


## "Index2" -> "IndexIntermediate"
static func _finger(part: String) -> String:
	var base := part.rstrip("0123456789")
	var k := part.trim_prefix(base).to_int()
	if not FINGERS.has(base) or k < 1 or k > 3: return part
	return FINGERS[base] + (["Metacarpal", "Proximal", "Distal"] if base == "Thumb" else ["Proximal", "Intermediate", "Distal"])[k - 1]
