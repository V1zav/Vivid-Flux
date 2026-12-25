extends RefCounted
## What Vela's body does: the clips of vela.glb, mixed by an AnimationTree that is built here, so a new export leaves no scene to repair.
##
## Walk, jog, run, sprint and dash are equally long and begin with her right foot touching down. So neighbours can be mixed
## at any speed, and how fast the mixture plays follows from the length of its stride: a foot on the ground stays where it is.
##
## In a fight nothing is mixed: `cut` goes over to the next clip at once and VividBodyInertia lets the speed she had die away,
## so one blow flows out of the one before it.
##
## A blow is a clip of the whole body when she stands. When she moves, the legs go on and only the part above the pelvis strikes (`strike_over`).

const GAIT := &"gait"
const GAITS: Array[StringName] = [&"walk", &"jog", &"run", &"sprint", &"dash"]
const LEGS: Array[String] = ["Root", "Hips", "UpperLeg", "LowerLeg", "Foot", "Toes", "Glute", "Thigh", "Knee"] # what a blow in motion leaves to the gait
const OVER_IN := 0.15            # seconds in which the upper body leaves the gait for a blow ..
const OVER_OUT := 0.3            # .. and comes back ..
const OVER_ENDS := 0.15          # .. from so many seconds before the clip ends: the arm is home by then
const OVER_NEXT := 0.16         # .. and in which one blow in motion goes over into the next
const SETS_OFF := 0.2            # seconds in which her legs go over from a standing clip to the gait

var clip := &""                  # the one that plays; GAIT for any walk or run
var time := 0.0                  # since it began
var inertia: VividBodyInertia    # of her skeleton
var _tree: AnimationTree
var _switch := AnimationNodeTransition.new()
var _speeds := PackedFloat32Array()  # m/s, of the clips in GAITS
var _strides := PackedFloat32Array() # metres of two steps
var _cycle := 1.0                # seconds of a gait clip
var _rate := 1.0
var _length := {}
var _blow := AnimationNodeAnimation.new()
var _over := 0.0                 # how much of the upper body the blow has
var _over_left := 0.0            # seconds of it
var _begun := AnimationNodeAnimation.new() # the clip of the standing blow she sets off out of
var _turned := 1.0               # how far she came from it to the one for the gait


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
	var over := AnimationNodeBlend2.new()
	over.filter_enabled = true
	for one in player.get_animation_list():
		var clip_of := player.get_animation(one)
		for i in clip_of.get_track_count():
			var path := clip_of.track_get_path(i)
			if not LEGS.any(func(part): return path.get_concatenated_subnames().contains(part)):
				over.set_filter_path(path, true)
	plan.add_node(&"over", over)
	_blow.animation = GAITS[0]
	plan.add_node(&"blow", _blow)
	plan.add_node(&"blow_at", AnimationNodeTimeSeek.new())
	plan.connect_node(&"blow_at", 0, &"blow")
	_begun.animation = GAITS[0]
	plan.add_node(&"begun", _begun)
	plan.add_node(&"begun_at", AnimationNodeTimeSeek.new())
	plan.connect_node(&"begun_at", 0, &"begun")
	var turned := AnimationNodeBlend2.new()
	turned.sync = true # both keep the time while only one is seen
	plan.add_node(&"turned", turned)
	plan.connect_node(&"turned", 0, &"begun_at")
	plan.connect_node(&"turned", 1, &"blow_at")
	plan.connect_node(&"over", 0, &"switch")
	plan.connect_node(&"over", 1, &"turned")
	plan.connect_node(&"output", 0, &"over")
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
func play(p_clip: StringName, blend: float, again := false) -> void:
	if clip == p_clip and not again:
		return
	clip = p_clip
	time = 0.0
	_switch.xfade_time = blend
	_tree.set(&"parameters/switch/transition_request", String(p_clip))


## The same without a mixture: she goes on with the speed she has, and after `seconds` nothing is left of it.
func cut(p_clip: StringName, seconds: float, again := false) -> void:
	if clip == p_clip and not again:
		return
	inertia.begin(seconds)
	play(p_clip, 0.0, again)


## Holds the clip at a moment of its own, in shares of its length (0 .. 1).
func hold(share: float) -> void:
	_tree.set("parameters/%s_at/seek_request" % clip, share * _length[clip])


## The part above the pelvis plays this clip from its second `from` on, whatever the legs do. `begun`: the standing clip that has
## already brought the arm to this moment. The chest leaves it as fast as the pelvis turns into the gait, so the fist keeps its line.
func strike_over(p_clip: StringName, from: float, begun := &"") -> void:
	_turned = 1.0
	if begun == &"" and _over > 0.0:
		inertia.begin(OVER_NEXT)
	if begun != &"":
		_turned = 0.0
		_over = 1.0
		_begun.animation = begun
		_tree.set(&"parameters/begun_at/seek_request", from)
	_blow.animation = p_clip
	_over_left = _length[p_clip] - from
	_tree.set(&"parameters/blow_at/seek_request", from)


## A blow that is loaded waits at the end of its wind-up: its clip is held at `p_time`, wherever it plays.
func hold_blow(p_strike: StringName, p_time: float) -> void:
	if clip.begins_with(p_strike):
		_tree.set("parameters/%s_at/seek_request" % clip, p_time)
	if _over_left > 0.0:
		_tree.set(&"parameters/blow_at/seek_request", p_time)
		_tree.set(&"parameters/begun_at/seek_request", p_time)
		_over_left = _length[_blow.animation] - p_time


## The part above the pelvis keeps this loop for as long as it is asked for.
func cover_over(p_clip: StringName) -> void:
	if _blow.animation != p_clip or _over_left <= OVER_ENDS:
		strike_over(p_clip, 0.0)
	_over_left = 1.0


## .. and leaves it at once.
func uncover() -> void:
	_over_left = 0.0


func has(p_clip: StringName) -> bool:
	return _length.has(p_clip)


func tick(delta: float) -> void:
	time += delta
	_over_left -= delta
	var strikes := _over_left > OVER_ENDS
	_over = move_toward(_over, 1.0 if strikes else 0.0, delta / (OVER_IN if strikes else OVER_OUT))
	_turned = minf(1.0, _turned + delta / SETS_OFF)
	_tree.set(&"parameters/turned/blend_amount", _turned)
	_tree.set(&"parameters/over/blend_amount", smoothstep(0.0, 1.0, _over))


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
