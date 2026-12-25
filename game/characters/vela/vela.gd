extends Node3D
## Vela in place of the bare capsule, seen from behind (presentation only).
##
## A child of VividPlayer. The player keeps its own camera as the EYE: spells, strikes and the
## interact ray start there. This node adds the camera that is shown. It looks exactly where the mouse
## looks and is only shifted, never turned; the EYE is turned instead, to the point that lies under the
## crosshair, so what is cast from her flies there.
## The model comes from art/characters/vela (vela_export.py); *.glb is not in git, without it the
## game falls back to the first person view.

const MODEL_PATH := "res://characters/vela/vela.glb"
const DATA_PATH := "res://characters/vela/vela.json"
const SOLE := 0.9                 # metres from the middle of the capsule down to the sole
const JUMP_CUT := 4.0             # metres in one tick: a teleport, not a movement
const SOLID := 2 | 16 | 32        # terrain, barrier, debris (vivid_physics_layers.h)
const AIMED := SOLID | 8          # and enemies
const NEAREST := 0.28             # limits of the wheel, metres from the middle of the head
const FARTHEST := 9.0
const AIM_FAR := 200.0
const REACH := Rect2(-0.9, -0.7, 1.8, 1.6) # limits of the arrows, see `shift`
const FACE := 1.5                 # above the sole: what the camera goes round, near by ..
const TRUNK := 1.38               # .. and from afar
const NARROW := 40.0              # field of view at the face, or it would be bent as in a door viewer
const Look := preload("res://characters/vela/vela_look.gd")
const Moves := preload("res://characters/vela/vela_moves.gd")
const Trail := preload("res://vfx/strike_trail.gd")
const SWIMS_FROM := 0.62           # of the body under water (vivid_fluid.h)
const GLIDE_FROM := 13.0          # m/s: no legs run faster, here she lets the wind carry her ..
const GLIDE_TO := 11.5            # .. and here she runs again. A stand-in until fast travel is a skill
const BRAKES_FROM := 3.0          # m/s: slower she just stops
const PARRY_LASTS := 0.4          # s, the clip
const CAUGHT_LASTS := 0.5         # s a blow on her guard throws her back, the clip
const DUCK_LASTS := 0.4            # s she bends down when she dodges on the spot
const LEAP_LASTS := 0.72           # s of a dodge to a side with the landing; the game carries her in the first of them
const LEAP_LANDS := 0.34           # .. from here on she may walk on
const STANDS_BELOW := 1.0         # m/s: a blow begun slower than this is one of the whole body
const LONG_IDLE: Array[StringName] = [&"idle_look", &"idle_weight", &"idle_stretch_arms", &"idle_stretch_legs"]
const OWN_LOOK: Array[StringName] = [&"idle_look", &"idle_stretch_arms", &"idle_stretch_legs"]
const MET_AT := 72.0              # degrees aside of her chest: a camera nearer to the middle meets her eyes ..
const LEFT_AT := 79.0             # .. and loses them here, the end of her reach (vivid_gaze.h)
## The ends of what strikes, near and far: between them the trail is drawn.
const LIMB := {&"jab": ["LeftMiddleProximal"], &"hook": ["LeftMiddleProximal"], &"kick": ["RightLowerLeg", "RightToes"], &"shove": [], &"cross": ["RightMiddleProximal"],
	&"uppercut": ["RightMiddleProximal"], &"elbow": ["LeftLowerArm"], &"backfist": ["RightMiddleProximal"], &"knee": ["RightLowerLeg"],
	&"push_kick": ["RightToes"], &"spin_kick": ["RightLowerLeg", "RightToes"], &"back_kick": ["RightToes"]}
const NEAR := 1.6                 # metres: a camera that looks into her face, not at her
## To judge joints and springs by eye: a key plays its clip, the same key or a step ends it. 0 .. 3 are the teleports.
const TRIALS := {&"test_arms": KEY_4, &"test_legs": KEY_5, &"test_trunk": KEY_6, &"test_jiggle": KEY_7, &"test_head": KEY_8}
const HEAD_KEY := KEY_9           # the head follows the look, or the eyes alone

@export var distance: float = 3.2          # of the camera behind the shoulder
@export var shift := Vector2(0.18, 0.1)    # of the camera across the picture, in halves of its height: she keeps her place on the screen at any distance
@export var zoom_step: float = 1.15        # one notch of the wheel
@export var shift_speed: float = 0.6       # arrows, halves of the picture a second
@export var turn_speed: float = 12.0       # how fast she turns to where she goes
@export var strike_turn_speed: float = 30.0 # and to where she strikes
@export var fists_up_for: float = 4.0      # seconds in the fighting stance after the last blow
@export var long_idle_after: float = 12.0  # seconds of standing before she looks round or stretches
@export var eyes_follow := true            # she looks where the crosshair is, and at the camera when it is before her face
## Metres a second for clear sky, rain and snow, until the world has a wind of its own; and where it blows to.
@export var wind_by_weather := PackedFloat32Array([1.2, 3.0, 1.8])
@export var wind_direction := Vector3(1.0, 0.0, 0.4)
## What her face does by itself: how strong each face of the sliders in Blender is.
@export var focus: float = 0.5              # brows down while she aims or casts; the eyes stay open
@export var strain: float = 0.75            # in a long run and after it
@export var warmth: float = 0.75            # a smile for the one who looks into her face from near
@export var head_follows := true           # the head turns after the eyes, as far as a neck goes; off: the eyes alone

var _player: CharacterBody3D
var _eye: Camera3D
var _turn: Node3D                 # above the eye: turns it to the point under the crosshair
var _view: Camera3D
var _model: Node3D
var _moves: Moves
var _gaze: VividBodyGaze
var _springs: VividBodySprings
var _life: VividBodyLife
var _skeleton: Skeleton3D
var _weather: Node
var _top: ShaderMaterial
var _pull := Vector2.ZERO         # how far the arms draw the top, right and left
var _trial := &""                  # the clip a key asked for
var _strike := &""                 # the clip of the blow that runs
var _strike_time := 0.0            # since it began
var _strike_length := 0.0
var _blow: VividMove                # that blow
var _trail: Trail
var _trail_on := false
var _struck := false               # it began since the last frame
var _chained := false              # .. out of another blow
var _parry := 0.0                  # seconds the parry still shows
var _duck := 0.0
var _leap := 0.0                   # s left of a dodge to a side
var _caught := 0.0                 # .. and the blow that met her guard
var _covers := false               # the arms are up before the face
var _fists_up := 0.0               # seconds she still keeps the fighting stance; 0 she stands at ease
var _facing := Vector3.FORWARD
var _before := Vector3.ZERO
var _now := Vector3.ZERO
var _zoom := 0.0                  # the distance the wheel asked for
var _back := 0.0                  # how far the camera is right now
var _air_time := 0.0
var _still_time := 0.0
var _aim_time := 0.0
var _velocity := Vector3.ZERO     # what became of the wish: against a wall it is zero
var _fall := 0.0                  # speed down, m/s
var _lift := 0.0                  # the greatest speed up of this jump
var _top_pace := 0.0              # how fast she went just now
var _gliding := false
var _met := false                  # the camera is where she can look into it
var _seen_time := 0.0              # how long the camera has looked into her face


func _ready() -> void:
	_player = get_parent() as CharacterBody3D
	if _player == null or not ResourceLoader.exists(MODEL_PATH):
		push_warning("Vela: no player above or no model, first person view stays")
		set_process(false)
		set_physics_process(false)
		return
	top_level = true # placed by hand below, between the physics ticks
	_model = (load(MODEL_PATH) as PackedScene).instantiate() as Node3D
	add_child(_model)
	_view = Camera3D.new()
	_view.name = "ThirdPersonCamera"
	_view.top_level = true
	add_child(_view)
	_back = distance
	_zoom = distance
	_now = _player.global_position
	_before = _now
	_facing = -_player.global_basis.z
	_player.connect(&"magic_beam", func(_a, _b, _c, _d, _e): _aim_time = 0.6)
	_player.connect(&"strike_started", _on_strike_started)
	_player.connect(&"blow_met", _on_blow_met)
	_player.connect(&"dodged", _on_dodged)
	var data: Dictionary = JSON.parse_string(FileAccess.get_file_as_string(DATA_PATH))
	_moves = Moves.new(_model.find_children("*", "AnimationPlayer", true, false)[0] as AnimationPlayer, data)
	_moves.play(&"idle", 0.0)
	var world := get_world_3d()
	var made := Look.dress(_model, data, world.environment if world.environment else world.fallback_environment)
	_top = made["VL_Top"]
	_skeleton = _model.find_children("*", "Skeleton3D", true, false)[0] as Skeleton3D
	_moves.inertia = VividBodyInertia.new() # before all of them: it works on the clips alone
	_skeleton.add_child(_moves.inertia)
	_life = VividBodyLife.new() # first the body, then the look, last the hair: it hangs on the head that is already turned
	_skeleton.add_child(_life)
	_life.setup(data["life"])
	_gaze = VividBodyGaze.new()
	_skeleton.add_child(_gaze)
	_gaze.setup()
	_gaze.jumped.connect(_life.blink)
	_springs = VividBodySprings.new()
	_skeleton.add_child(_springs)
	_springs.setup(data["springs"])
	_trail = Trail.new()
	add_child(_trail)
	_skeleton.skeleton_updated.connect(_draw_trail)
	_player.connect(&"strike_landed", _trail.burst)


func _physics_process(delta: float) -> void:
	if delta > 0.0: # when time stands still the engine divides the way by zero and the speed is no number
		_velocity = _player.get_real_velocity()
	_before = _now
	_now = _player.global_position
	if _before.distance_to(_now) > JUMP_CUT:
		_before = _now


func _process(delta: float) -> void:
	if _eye == null: # the player makes it in its own _ready, after ours
		_eye = _player.get_node_or_null(^"PlayerCamera") as Camera3D
		if _eye == null:
			return
		_turn = Node3D.new()
		_turn.name = "Aim"
		_player.add_child(_turn)
		_eye.reparent(_turn, false)
		_bind_camera()
	var flying: bool = _player.call(&"is_observer")
	var shown := _eye if flying else _view
	var other := _view if flying else _eye
	if other.current or get_viewport().get_camera_3d() == null: # a camera of somebody else keeps the screen
		shown.make_current()
	visible = not flying
	if flying:
		_turn.transform = Transform3D.IDENTITY
		return
	var up := _player.up_direction
	var sole := _before.lerp(_now, Engine.get_physics_interpolation_fraction()) - up * SOLE
	_move_body(sole, up, delta)
	_move_view(sole, up, delta)
	_springs.wind = _wind(up)
	_stretch_top()


## VividWeather knows what falls, not yet what blows.
func _wind(up: Vector3) -> Vector3:
	if _weather == null:
		_weather = get_tree().get_first_node_in_group(&"weather")
	var kind: int = _weather.call(&"get_kind") if _weather else 0
	return _across(wind_direction, up, _facing) * wind_by_weather[kind]


## A raised arm draws folds in the top. The angle is that of the drivers in Blender (vela_rig_controls.py, pull_right).
func _stretch_top() -> void:
	var chest := _skeleton.find_bone("UpperChest")
	var down := _skeleton.get_bone_global_pose(chest).basis * _skeleton.get_bone_global_rest(chest).basis.inverse() * Vector3.DOWN
	var lift := func(side: String) -> float:
		return smoothstep(1.1, 2.6, down.angle_to(_skeleton.get_bone_global_pose(_skeleton.find_bone(side + "UpperArm")).basis.y))
	var pull := Vector2(lift.call("Right"), lift.call("Left"))
	if not pull.is_equal_approx(_pull):
		_pull = pull
		_top.set_shader_parameter(&"pull", pull)


# ---- the body
func _on_strike_started(move: VividMove) -> void:
	if not _moves.has(move.clip):
		return
	_chained = _strike != &"" or _covers
	_strike = move.clip
	_blow = move
	_strike_time = 0.0
	_strike_length = move.windup_time + move.strike_time + move.recovery_time
	_struck = true
	_aim_time = maxf(_aim_time, _strike_length + 0.2)


func _on_blow_met(end: int, at: Vector3, push: Vector3) -> void:
	if end != VividPlayer.BLOW_PARRIED and end != VividPlayer.BLOW_BLOCKED:
		return
	var parried := end == VividPlayer.BLOW_PARRIED
	_trail.puff(at, push.cross(_player.up_direction) * -1.0 if parried else -push * 0.1)
	if parried:
		_parry = PARRY_LASTS
		if _moves.clip == &"parry": # another one at once
			_moves.cut(&"parry", 0.08, true)
	elif _moves.clip == &"block" or _moves.clip == &"block_hit":
		_caught = CAUGHT_LASTS
		_moves.cut(&"block_hit", 0.08, true)


func _on_dodged(direction: int) -> void:
	if _fists_up > 0.0 or _aim_time > 0.0:
		_aim_time = maxf(_aim_time, 0.6) # she does not turn her back to the one she fights
	if not _player.is_on_floor():
		return
	if direction == 0:
		_duck = DUCK_LASTS
		_moves.cut(&"duck", _calmed(0.1), true)
		return
	# By where she looks, not by the key: who runs to the left has the left ahead of her.
	var up := _player.up_direction
	var way: Vector3 = _player.call(&"get_dash_way")
	var faces := _across(-_player.global_basis.z, up, _facing) if _aim_time > 0.0 else _facing
	var aside := way.dot(faces.cross(up)) # her right is positive
	var ahead := way.dot(faces)
	var one := StringName("dodge_" + (("front" if ahead > 0.0 else "back") if absf(ahead) > absf(aside) else "right" if aside > 0.0 else "left"))
	if _moves.has(one): # a model of before has none
		_leap = LEAP_LASTS
		_moves.cut(one, 0.12, true)


func _move_body(sole: Vector3, up: Vector3, delta: float) -> void:
	var v := _velocity
	_fall = -v.dot(up)
	v -= up * v.dot(up)
	var pace := v.length()
	_aim_time = maxf(0.0, _aim_time - delta)
	if [&"attack", &"kick", &"shove", &"block", &"cast_wall"].any(func(action): return Input.is_action_pressed(action)):
		_aim_time = 0.6
	var way := _facing
	if _strike != &"":
		way = _player.call(&"get_strike_way") # she turns to the one she strikes
	elif _aim_time > 0.0 or _fists_up > 0.0 and pace < STANDS_BELOW:
		way = -_player.global_basis.z
	elif _leap > 0.0:
		way = _facing # a leap does not turn her to where she flies
	elif pace > 0.4:
		way = v
	# Gravity may turn: both are kept across `up`.
	way = _across(way, up, -_player.global_basis.z)
	_facing = _across(_facing, up, way)
	_facing = _facing.rotated(up, _facing.signed_angle_to(way, up) * (1.0 - exp(-(strike_turn_speed if _strike != &"" else turn_speed) * delta))).normalized()
	global_transform = Transform3D(Basis.looking_at(_facing, up), sole)

	_moves.tick(delta)
	_choose_move(pace, delta)
	_live(v, up, pace)
	_show_blow()


func _choose_move(pace: float, delta: float) -> void:
	var flew := _air_time
	var swims: bool = _player.call(&"get_sunk") > SWIMS_FROM # no clip of her own for it yet: she glides or stands in the water
	_air_time = 0.0 if swims or _player.is_on_floor() else _air_time + delta
	var in_air := _air_time > 0.2 or (_air_time > 0.04 and _fall < -3.0) # a jump at once, a bump of the ground not at all
	var walks := pace > 0.3 and Input.get_vector(&"move_left", &"move_right", &"move_forward", &"move_back") != Vector2.ZERO
	_top_pace = pace if _strike != &"" else maxf(pace, _top_pace * exp(-5.0 * delta)) # what she lost during a blow is not braked for afterwards
	_gliding = pace > (0.5 if swims else GLIDE_TO if _gliding else GLIDE_FROM)
	if pace > 0.3 or in_air or _aim_time > 0.0:
		_trial = &""
	if pace > 0.3 or in_air or _trial != &"":
		_still_time = 0.0
	if _strike != &"" and not _struck and _player.call(&"get_attack_phase") == 0: # it is over, or was given up for a guard or a dodge
		_strike = &""
		_moves.uncover()
	_parry -= delta
	_caught -= delta
	_duck -= delta
	_leap -= delta
	if _strike == &"" and _covers_up(walks or in_air or swims):
		return
	if _duck > 0.0 and _strike == &"" and _moves.clip == &"duck" and not (walks or in_air or swims):
		_fists_up = fists_up_for
		return
	if _leap > 0.0 and _strike == &"" and _moves.clip.begins_with("dodge") and not (in_air or swims) and (_leap > LEAP_LASTS - LEAP_LANDS or not walks):
		_fists_up = fists_up_for
		_top_pace = 0.0 # nothing to brake for
		return
	if _strike != &"" and _strikes_standing(not _blow.plants and not _player.call(&"holds_feet") and (walks or in_air or swims or pace > STANDS_BELOW), delta):
		return
	if walks or in_air or swims:
		_fists_up = 0.0
	if _trial != &"":
		if _moves.clip == _trial and _moves.has_ended(): # it ends in the pose the standing loop begins with
			_trial = &""
			_moves.play(&"idle", 0.3)
		else:
			_moves.play(_trial, 0.3)
	elif _gliding:
		_moves.play(&"glide", 0.3)
	elif in_air:
		_fly(pace, delta)
	elif flew > 0.2 and not walks and not swims:
		_moves.play(&"land", 0.06)
	elif walks:
		_moves.go(pace, 0.1 if flew > 0.2 else Moves.SETS_OFF, 0.0 if flew > 0.2 else 0.2) # the leap ends over her right foot
	elif _moves.clip == &"stop" or _moves.clip == &"land":
		if _moves.has_ended():
			_moves.play(&"idle", 0.3)
		elif pace > 1.0 and _moves.time > 0.5: # something carries her on
			_moves.go(pace, 0.3, 0.2)
	elif _top_pace > BRAKES_FROM and _strike == &"": # she brakes leaning back, a blow would go to the sky: she runs out first
		_moves.play(&"stop", 0.12)
	elif pace > 0.3:
		_moves.go(pace, 0.2, 0.2)
	else:
		_stand(delta)


## Seconds to go over into a guard or a dodge: a leg in the air is a metre from home and cannot be there at once.
func _calmed(seconds: float) -> float:
	return maxf(seconds, 0.4) if _blow and _moves.clip.begins_with(_blow.clip) and not _moves.has_ended() else seconds


## The guard: on the spot with the whole body, else with the arms over whatever the legs do.
func _covers_up(in_motion: bool) -> bool:
	var covers: bool = _player.call(&"is_guarding") or _parry > 0.0
	if _covers and (not covers or not in_motion):
		_moves.uncover()
	_covers = covers and _moves.has(&"block") # a model of before has no guard
	if not _covers:
		return false
	_fists_up = fists_up_for
	_aim_time = maxf(_aim_time, 0.2)
	if in_motion:
		_moves.cover_over(&"parry_run" if _parry > 0.0 else &"block_run")
	else:
		_moves.cut(&"parry" if _parry > 0.0 else &"block_hit" if _caught > 0.0 else &"block", _calmed(0.08 if _parry > 0.0 else 0.15))
	return not in_motion


## A blow on the spot has the whole body. In motion the legs go on and the rest strikes; that may begin in the middle of it.
func _strikes_standing(in_motion: bool, delta: float) -> bool:
	var first := _struck
	_struck = false
	if first and not in_motion:
		var step := StringName(_strike + "_step") # out of the relaxed pose her front foot steps into the stance
		_moves.cut(_strike if _fists_up > 0.0 else step, 0.16 if _chained else 0.1, true) # by the touch it is over
		_fists_up = fists_up_for
	elif in_motion and (first or _moves.clip.begins_with(_strike)):
		_moves.strike_over(_strike + "_run", _strike_time, &"" if first else _moves.clip)
	_strike_time += delta
	if _player.call(&"get_attack_phase") == 1 and _strike_time > _blow.windup_time: # loaded: the game waits
		_strike_time = _blow.windup_time
		_moves.hold_blow(_strike, _strike_time)
	if _strike_time >= _strike_length:
		_strike = &""
	return not in_motion and _fists_up > 0.0


## Nothing in the air tells the time but the fall itself: rising she is at the beginning of the clip, at the top in its middle.
func _fly(pace: float, delta: float) -> void:
	if _moves.clip != &"leap" and _moves.clip != &"hop":
		_lift = 3.0
		_moves.play(&"leap" if pace > 2.5 else &"hop", 0.1)
	_lift = maxf(_lift, -_fall)
	var share := 0.5 + 0.5 * _fall / _lift
	_moves.hold(share if share < 0.9 else 0.85 + 0.05 * cos((_air_time - delta) * 2.5)) # a long fall: ready for the ground, not stiff


## Breath, blinks, faces and lean go on whatever clip plays (VividBodyLife). Here only: what is she busy with?
## She bends to a low target by the moment of the touch, and the air shows the way of the fist.
func _show_blow() -> void:
	if _strike == &"":
		_life.set_bow(0.0)
		return
	var touches := _blow.windup_time + _blow.strike_time
	var bent := smoothstep(0.0, _blow.windup_time, _strike_time) * (1.0 - smoothstep(touches + 0.06, _strike_length, _strike_time))
	_life.set_bow(_player.call(&"get_strike_bend") * bent)
	_trail_on = _strike_time > _blow.windup_time and _strike_time < touches + 0.05 and _blow.push_force == 0.0


## The bones stand as they are drawn only now, after all the modifiers.
func _draw_trail() -> void:
	var on := _trail_on and _strike != &""
	_trail.follow(LIMB[_strike].map(func(bone): return _skeleton.global_transform * _skeleton.get_bone_global_pose(_skeleton.find_bone(bone)).origin) if on else [], get_process_delta_time())


func _live(v: Vector3, up: Vector3, pace: float) -> void:
	var gravity := _player.get_gravity()
	if gravity.length_squared() < 0.01:
		gravity = -up * 0.05 # none: nothing to lean against
	var steps := _air_time <= 0.2 and _trial == &"" and pace > 0.3
	v -= _player.call(&"get_strike_step") # the clip of a shove leans by itself
	_life.set_steady(_leap > 0.0 or _strike != &"" and _player.call(&"holds_feet")) # the recording leans by itself
	_life.move(v if _air_time <= 0.2 else Vector3.ZERO, gravity, 0.25 if _gliding else clampf(pace / 6.0, 0.0, 1.0), _moves.get_stride() if steps else -1.0, _moves.get_stride_seconds())
	var busy := _aim_time > 0.0 or _fists_up > 0.0
	var own := _trial != &"" or LONG_IDLE.has(_moves.clip) # these clips have a face of their own
	_life.set_blinking(0.0 if own else 0.35 if busy else 1.0)
	var effort := _life.get_effort()
	_life.set_face(&"anger", focus if busy else strain * 0.4 * smoothstep(0.3, 0.8, effort))
	_life.set_face(&"sadness", 0.0 if busy else strain * smoothstep(0.3, 0.8, effort)) # inner ends of the brows up: tired
	_life.set_face(&"surprise", 0.7 * smoothstep(9.0, 16.0, _fall) if _air_time > 0.2 else 0.0)
	_life.set_face(&"smile", warmth * smoothstep(0.8, 1.6, _seen_time) if not busy and not own else 0.0)


func _stand(delta: float) -> void:
	if _aim_time > 0.0:
		_still_time = 0.0
	if _strike != &"": # begun on the way, and now she stands: the legs go into the stance under it
		_fists_up = fists_up_for
	if _fists_up > 0.0:
		_fists_up -= delta
		_still_time = 0.0
		_moves.cut(&"fight" if _fists_up > 0.0 else &"guard_down", 0.2)
		return
	if _moves.clip == &"guard_down" and not _moves.has_ended():
		return
	_still_time += delta
	if _still_time < long_idle_after:
		_moves.play(&"idle", 0.3)
	elif not LONG_IDLE.has(_moves.clip):
		_moves.play(&"idle_weight" if _met and distance <= NEAR else LONG_IDLE.pick_random(), 0.3) # nobody turns away from a face
	elif _moves.has_ended(): # it ends in the pose the standing loop begins with
		_still_time = 0.0
		_moves.play(&"idle", 0.3)


func _across(way: Vector3, up: Vector3, otherwise: Vector3) -> Vector3:
	var flat := way - up * way.dot(up)
	if flat.length_squared() < 1e-4:
		flat = otherwise - up * otherwise.dot(up)
	return flat.normalized()


# ---- the view
## The arrows also walked her (vivid_input defaults); here they belong to the camera, WASD walks.
func _bind_camera() -> void:
	for action: StringName in [&"move_left", &"move_right", &"move_forward", &"move_back"]:
		for event in InputMap.action_get_events(action):
			var key := event as InputEventKey
			if key and key.physical_keycode in [KEY_LEFT, KEY_RIGHT, KEY_UP, KEY_DOWN]:
				InputMap.action_erase_event(action, event)
	var keys := {&"camera_left": KEY_LEFT, &"camera_right": KEY_RIGHT, &"camera_up": KEY_UP, &"camera_down": KEY_DOWN}
	for action: StringName in keys:
		var event := InputEventKey.new()
		event.physical_keycode = keys[action]
		_bind(action, event)
	var wheel := {&"camera_closer": MOUSE_BUTTON_WHEEL_UP, &"camera_farther": MOUSE_BUTTON_WHEEL_DOWN}
	for action: StringName in wheel:
		var event := InputEventMouseButton.new()
		event.button_index = wheel[action]
		_bind(action, event)
	var trials := TRIALS.merged({&"vela_head": HEAD_KEY})
	for action: StringName in trials:
		var event := InputEventKey.new()
		event.physical_keycode = trials[action]
		_bind(action, event)


func _bind(action: StringName, event: InputEvent) -> void:
	if InputMap.has_action(action):
		return
	event.device = -1 # any device
	InputMap.add_action(action)
	InputMap.action_add_event(action, event)


func _input(event: InputEvent) -> void:
	# The wheel turns a wall being placed and sets the speed of the observer: then it is not ours.
	if _eye == null or not visible or not _has_control() or Input.is_action_pressed(&"cast_wall"):
		return
	for clip: StringName in TRIALS:
		if event.is_action_pressed(clip):
			_trial = &"" if _trial == clip else clip
	if event.is_action_pressed(&"vela_head"):
		head_follows = not head_follows
	if event.is_action_pressed(&"camera_closer"):
		_zoom = maxf(NEAREST, _zoom / zoom_step)
	elif event.is_action_pressed(&"camera_farther"):
		_zoom = minf(FARTHEST, _zoom * zoom_step)


func _has_control() -> bool: # a menu or the workbench frees the mouse
	return Input.mouse_mode == Input.MOUSE_MODE_CAPTURED


func _move_view(sole: Vector3, up: Vector3, delta: float) -> void:
	if _has_control():
		shift += Input.get_vector(&"camera_left", &"camera_right", &"camera_down", &"camera_up") * shift_speed * delta
		shift = shift.clamp(REACH.position, REACH.end)
	distance = lerpf(distance, _zoom, 1.0 - exp(-10.0 * delta))
	var close := 1.0 - smoothstep(0.5, 2.0, distance)
	var look := (_player.global_basis * _eye.basis).orthonormalized() # of the mouse, without our turn of the eye
	var ahead := -look.z
	_view.fov = lerpf(_eye.fov, NARROW, close)
	var half := distance * tan(deg_to_rad(_view.fov) * 0.5)
	var pivot := sole + up * lerpf(TRUNK, FACE, close)
	var arm := (look.x * shift.x + look.y * shift.y) * half - ahead * distance
	var length := arm.length()
	var wall := _ray(pivot, pivot + arm * (1.0 + 0.25 / length), SOLID)
	var room := length if wall.is_empty() else maxf(0.1, pivot.distance_to(wall["position"]) - 0.25)
	_back = room if room < _back else lerpf(_back, room, 1.0 - exp(-6.0 * delta)) # in at once, out gently
	var at := pivot + arm / length * _back
	_view.global_transform = Transform3D(look, at)
	_view.near = clampf(_back * 0.1, 0.02, 0.05)
	_view.far = _eye.far
	_model.visible = _back > 0.16 # never from inside the head
	_aim_eye(at, ahead)
	_look_at(at, ahead)


## The eye looks at what lies under the middle of the screen. Only what is ahead of her counts.
func _aim_eye(at: Vector3, ahead: Vector3) -> void:
	var eye := _eye.global_position
	var from := at + ahead * maxf(0.0, (eye - at).dot(ahead))
	var hit := _ray(from, from + ahead * AIM_FAR, AIMED)
	var far := AIM_FAR if hit.is_empty() else maxf(2.0, from.distance_to(hit["position"]))
	var to := (from + ahead * far - eye).normalized()
	var own := _player.global_basis.orthonormalized()
	var turn := Basis(Quaternion(own.inverse() * ahead, own.inverse() * to))
	_turn.transform = Transform3D(turn, _eye.position - turn * _eye.position)


## What the eyes and the head turn to. Clips that move the head themselves are left alone.
func _look_at(at: Vector3, ahead: Vector3) -> void:
	# Where the camera STANDS decides, not where it points: the arrows shift it far aside of its own look.
	var to := at - (_model.global_position + _model.global_basis.y * FACE)
	var aside := rad_to_deg(_facing.angle_to(_across(to, _model.global_basis.y, _facing)))
	_met = aside < (LEFT_AT if _met else MET_AT) and ahead.dot(to) < 0.0
	_seen_time = _seen_time + get_process_delta_time() if _met and distance <= NEAR else 0.0
	var own := _trial != &"" or OWN_LOOK.has(_moves.clip) # these clips turn the head themselves
	_gaze.look(at if _met else at + ahead * AIM_FAR, 1.0 if eyes_follow and not own else 0.0, head_follows, _met)


func _ray(from: Vector3, to: Vector3, mask: int) -> Dictionary:
	return get_world_3d().direct_space_state.intersect_ray(PhysicsRayQueryParameters3D.create(from, to, mask, [_player.get_rid()]))
