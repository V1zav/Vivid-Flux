extends RefCounted
## What Vela's body does: the clips of vela.glb, mixed by an AnimationTree that is built here, so a new export leaves no scene to repair.
##
## Walk, jog, run, sprint and dash are equally long and begin with her right foot touching down. So neighbours can be mixed
## at any speed, and how fast the mixture plays follows from the length of its stride: a foot on the ground stays where it is.

const GAIT := &"gait"
const GAITS: Array[StringName] = [&"walk", &"jog", &"run", &"sprint", &"dash"]

var clip := &""                  # the one that plays; GAIT for any walk or run
var time := 0.0                  # since it began
var _tree: AnimationTree
var _switch := AnimationNodeTransition.new()
var _speeds := PackedFloat32Array()  # m/s, of the clips in GAITS
var _strides := PackedFloat32Array() # metres of two steps
var _cycle := 1.0                # seconds of a gait clip
var _rate := 1.0
var _length := {}


func _init(player: AnimationPlayer, data: Dictionary) -> void:
	var plan := AnimationNodeBlendTree.new()
	plan.add_node(&"switch", _switch)
	_switch.allow_transition_to_self = true
	var gaits := AnimationNodeBlendSpace1D.new()
	gaits.sync = true
	for gait in GAITS:
		_speeds.append(data["speed_m_per_s"][gait + "-loop"])
		_strides.append(data["stride_m"][gait + "-loop"])
	gaits.min_space = _speeds[0]
	gaits.max_space = _speeds[-1]
	for i in GAITS.size():
		gaits.add_blend_point(_clip_node(GAITS[i]), _speeds[i])
	_cycle = player.get_animation(GAITS[0]).length
	plan.add_node(&"speed", gaits)
	plan.add_node(&"rate", AnimationNodeTimeScale.new())
	plan.add_node(&"gait_at", AnimationNodeTimeSeek.new())
	plan.connect_node(&"gait_at", 0, &"speed")
	plan.connect_node(&"rate", 0, &"gait_at")
	_add_input(plan, GAIT, &"rate")
	for one in player.get_animation_list():
		if one == "RESET" or GAITS.has(StringName(one)):
			continue
		_length[StringName(one)] = player.get_animation(one).length
		plan.add_node(one, _clip_node(one))
		plan.add_node(one + "_at", AnimationNodeTimeSeek.new())
		plan.connect_node(one + "_at", 0, one)
		_add_input(plan, one, one + "_at")
	plan.connect_node(&"output", 0, &"switch")
	_tree = AnimationTree.new()
	_tree.tree_root = plan
	player.add_sibling(_tree)
	_tree.anim_player = _tree.get_path_to(player)
	_tree.active = true


## Walk or run at `pace` metres a second. `phase`: where in the stride she begins, if she did not walk before;
## 0 her right foot touches down, 0.2 it pushes off and the left knee comes forward.
func go(pace: float, blend: float, phase: float) -> void:
	if clip != GAIT:
		play(GAIT, blend)
		_tree.set(&"parameters/gait_at/seek_request", phase * _cycle)
	var i := 0
	while i < _speeds.size() - 2 and pace > _speeds[i + 1]:
		i += 1
	var between := clampf(inverse_lerp(_speeds[i], _speeds[i + 1], pace), 0.0, 1.0)
	_rate = _cycle * pace / lerpf(_strides[i], _strides[i + 1], between)
	_tree.set(&"parameters/speed/blend_position", pace)
	_tree.set(&"parameters/rate/scale", _rate)


## Any other clip, from its beginning. `blend`: seconds in which the one before it fades.
func play(p_clip: StringName, blend: float) -> void:
	if clip == p_clip:
		return
	clip = p_clip
	time = 0.0
	_switch.xfade_time = blend
	_tree.set(&"parameters/switch/transition_request", String(p_clip))


## Holds the clip at a moment of its own, in shares of its length (0 .. 1).
func hold(share: float) -> void:
	_tree.set("parameters/%s_at/seek_request" % clip, share * _length[clip])


func tick(delta: float) -> void:
	time += delta


func has_ended() -> bool:
	return clip != GAIT and time >= _length[clip]


## Where in the stride she is, 0 .. 1, and how long a stride takes.
func get_stride() -> float:
	return _tree.get(&"parameters/speed/0/current_position") / _cycle if clip == GAIT else -1.0


func get_stride_seconds() -> float:
	return _cycle / maxf(_rate, 0.01)


## For tests that turn the bones themselves. It begins its clip anew afterwards.
func freeze(still: bool) -> void:
	_tree.active = not still


func _clip_node(p_clip: String) -> AnimationNodeAnimation:
	var node := AnimationNodeAnimation.new()
	node.animation = p_clip
	return node


func _add_input(plan: AnimationNodeBlendTree, title: String, from: String) -> void:
	var i := _switch.get_input_count()
	_switch.input_count = i + 1
	_switch.set_input_name(i, title)
	_switch.set_input_reset(i, true)
	plan.connect_node(&"switch", i, from)
