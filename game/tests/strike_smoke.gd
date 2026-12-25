extends SceneTree
## Blows end to end: who is hit, how far the beast goes, whether what is seen is what hits. Exit code = failed checks:
##   Godot_console.exe --headless --fixed-fps 60 --path . -s res://tests/strike_smoke.gd
##   bash tools/play.sh -s res://tests/strike_smoke.gd -- film [jab hook kick shove] [front side back]   -> logs/strike/*.png

const MOVES := {"jab": [&"attack", false], "hook": [&"attack", true], "kick": [&"kick", true], "shove": [&"shove", false]} # action, A held
const NAMES := ["stands", "steps", "falls"]
const LIMB := {&"jab": ["LeftMiddleProximal"], &"hook": ["LeftMiddleProximal"], &"kick": ["RightFoot", "RightToes"], &"shove": ["LeftMiddleProximal", "RightMiddleProximal"],
	&"cross": ["RightMiddleProximal"], &"uppercut": ["RightMiddleProximal"], &"backfist": ["RightMiddleProximal"], &"elbow": ["LeftLowerArm"], &"knee": ["RightLowerLeg"],
	&"push_kick": ["RightFoot", "RightToes"], &"spin_kick": ["RightFoot", "RightToes"], &"back_kick": ["RightFoot", "RightToes"]} # clip: what strikes, as in vela_export.py
## What she does for a clip: key, direction, held down. The last two come only out of the turn of the spinning kick.
const KEYS := {&"jab": [&"attack", &"", false], &"hook": [&"attack", &"move_left", false], &"kick": [&"kick", &"move_right", false], &"shove": [&"shove", &"", false],
	&"cross": [&"attack", &"", true], &"uppercut": [&"attack", &"move_back", false], &"elbow": [&"attack", &"move_left", true], &"knee": [&"kick", &"move_forward", false],
	&"push_kick": [&"kick", &"", false], &"spin_kick": [&"kick", &"move_right", true], &"backfist": [&"attack", &"", false], &"back_kick": [&"kick", &"", false]}
const AWAY := {"jab": 1.0, "hook": 0.75, "kick": 1.35, "shove": 0.9} # metres from her to the skin of the beast it is good at

var _failed := 0
var _scene: Node
var _player: CharacterBody3D
var _vela: Node3D
var _landed: Array = []
var _cam: Camera3D

func _initialize() -> void:
	_scene = load("res://scenes/levels/enemy_lab.tscn").instantiate()
	_scene.refill = false
	(_scene.get_node("VividEnemyDirector") as VividEnemyDirector).threat_budget = 0
	_player = _scene.get_node("VividPlayer")
	_vela = Node3D.new() # the lab has the bare player
	_vela.set_script(load("res://characters/vela/vela.gd"))
	_vela.name = "Vela"
	_player.add_child(_vela)
	root.add_child(_scene)
	current_scene = _scene
	_player.strike_landed.connect(func(move, at, push, balance): _landed.append([move, at, push, balance]))
	await _ticks(40)
	if OS.get_cmdline_user_args().has("film"):
		await _film()
	else:
		await _table()
		await _aim()
		if _vela.get("_skeleton"): await _seen() # a clone of the repository has no model
		await _others()
	print("STRIKE: %d failed" % _failed)
	quit(_failed)

func _check(ok: bool, what: String) -> void:
	print("STRIKE %s %s" % ["PASS" if ok else "FAIL", what])
	if not ok: _failed += 1

func _ticks(n: int) -> void:
	for i in n: await physics_frame

## A beast that only stands. `from`: where she stands for it: front, side or back.
func _beast(from: String, away: float) -> VividEnemy:
	_player.velocity = Vector3.ZERO
	_player.global_position = Vector3(0, 0.95, 10)
	_player.rotation = Vector3.ZERO
	_vela.set("_fists_up", 4.0)
	var e := VividEnemy.new()
	e.data = load("res://resources/enemies/inugami.tres")
	e.enable_attack = false
	e.max_hp = 100000.0
	# the skin: the nose is 1.2 m ahead of its middle, the flank 0.25 aside, the croup 0.7 behind
	e.position = Vector3(0, 0.05, 10.0 - away - {"front": 1.2, "side": 0.25, "back": 0.7}[from])
	e.rotation.y = {"front": PI, "side": PI / 2.0, "back": 0.0}[from]
	_scene.add_child(e)
	await _ticks(12)
	_landed.clear()
	return e

func _strike(what: String) -> bool:
	if MOVES[what][1]: Input.action_press(&"move_left")
	var began: bool = _player.start_move(MOVES[what][0])
	Input.action_release(&"move_left")
	return began

func _table() -> void:
	# how it stands after a blow from the front, from its side, from behind
	var expected := {"jab": [0, 0, 0], "hook": [0, 0, 0], "kick": [1, 1, 1], "shove": [1, 2, 1]}
	for what: String in MOVES:
		var i := 0
		for from: String in ["front", "side", "back"]:
			var e := await _beast(from, AWAY[what] - 0.25)
			var was := e.global_position
			var stood := _player.global_position
			_strike(what)
			var fell := false
			for t in 150:
				await physics_frame
				fell = fell or e.get_state() == VividEnemy.STATE_DOWN
			var went := Vector2(e.global_position.x - was.x, e.global_position.z - was.z).length()
			var hit: Array = _landed[0] if _landed.size() == 1 else []
			var balance: int = hit[3] if hit else -1
			var push: float = hit[2].length() if hit else 0.0
			var reach := push / 35.0 * (sqrt(0.55 / 9.8) + (0.15 if what == "shove" else 0.0)) # a push goes with it while it lasts
			_check(balance == expected[what][i], "%s from the %s: %s, %.0f N*s, it went %.2f m of %.2f" % [what, from, NAMES[balance] if hit else "hits %d" % _landed.size(), push, went, reach])
			if balance == 1: _check(absf(went - reach) < 0.12, "  .. as far as the capture point")
			if balance == 0: _check(went < 0.05, "  .. and does not leave its place")
			if balance == 2: _check(fell and e.get_state() == VividEnemy.STATE_IDLE, "  .. it was down and is up again")
			var stepped := stood.z - _player.global_position.z
			_check(absf(stepped - (0.34 if what == "shove" else 0.0)) < 0.03, "  .. she herself went %.2f m" % stepped)
			e.queue_free()
			i += 1

## The way of the blow belongs to the target ahead of her, not to one behind or far away.
func _aim() -> void:
	for spot in [[Vector3(0.75, 0, -0.85), 1, "45 degrees aside"], [Vector3(0, 0, 1.0), 0, "behind her"], [Vector3(0, 0, -4.0), 0, "4 m away"]]:
		var e := await _beast("side", 1.0)
		e.global_position = _player.global_position + Vector3(0, -0.9, 0) + spot[0]
		await _ticks(3)
		_strike("jab")
		await _ticks(40)
		_check(_landed.size() == spot[1], "jab at a beast %s: %d hits" % [spot[2], _landed.size()])
		e.queue_free()
	# how near and how far each blow reaches a beast that faces her, on ground that is not level
	var reaches := {"jab": [0.2, 0.7], "hook": [0.1, 0.45], "kick": [0.4, 1.0], "shove": [0.2, 0.7]} # metres to its nose
	for what: String in reaches:
		var missed: Array = []
		for away: float in reaches[what]:
			for high: float in [-0.12, 0.0, 0.12]:
				var b := await _beast("front", away)
				b.set_physics_process(false)
				b.global_position.y += high
				await _ticks(2)
				_strike(what)
				await _ticks(56)
				if _landed.is_empty() or _landed[0][2] == Vector3.ZERO: missed.append([away, high])
				b.queue_free()
		_check(missed.is_empty(), "%s reaches the head from %.1f to %.1f m, 12 cm up and down; missed %s" % [what, reaches[what][0], reaches[what][1], missed])
	# a dead one or one put away in the pool is not there, though its areas are
	var gone := await _beast("side", 0.7)
	gone.take_damage(1e9, _player)
	_strike("jab")
	await _ticks(20)
	_check(_landed.is_empty(), "nobody strikes a dead beast")
	await _ticks(60)
	# pushes add up: a shove from the front leaves it standing on its last foot, a kick sends it over
	var e := await _beast("side", 0.7)
	e.take_strike(Vector3(0, 0, -60), 0.0, 0.0, _player)
	var ends := e.take_strike(Vector3(0, 0, -50), 0.0, 0.0, _player)
	_check(ends == 2, "two pushes in a row throw it down: %s" % NAMES[ends])
	e.queue_free()

## LIMB-PATH: the place that hits is the place of the drawn fist or foot.
func _seen() -> void:
	for clip: StringName in KEYS:
		for low: bool in [false, true] if clip in [&"jab", &"hook"] else [false]:
			await _ticks(110) # the last blow and the time its position lasts
			var e := await _beast("side" if low else "front", 0.7 if low else 3.0)
			if clip in [&"backfist", &"back_kick"]:
				await _press(KEYS[&"spin_kick"])
				await _ticks(28)
			await _press(KEYS[clip])
			var worst := await _off(clip)
			_check(worst < 0.09, "%s%s: the limb is drawn %.0f mm from where it hits" % [clip, " low" if low else "", worst * 1000.0])
			e.queue_free()

func _press(keys: Array) -> void:
	for down: bool in [true, false]:
		for action: StringName in [keys[1], keys[0]]:
			if action == &"": continue
			var key := InputEventAction.new()
			key.action = action
			key.pressed = down
			Input.parse_input_event(key)
			if down: await _ticks(1)
		if down: await _ticks(16 if keys[2] else 1)

## Metres between the drawn limb and its path while the clip strikes; far off if it never does.
func _off(clip: StringName) -> float:
	var bones: Skeleton3D = _vela.get("_skeleton")
	var worst := -1.0
	for t in 70:
		await bones.skeleton_updated # only here the bones stand as they are drawn
		var move: VividMove = _vela.get("_blow")
		if move == null or move.clip != clip or _vela.get("_strike") == &"": continue
		var at: float = _vela.get("_strike_time") - move.windup_time
		if at < 0.0 or at > move.strike_time + 0.02: continue
		var place := Vector3.ZERO
		for bone: String in LIMB[clip]: place += bones.global_transform * bones.get_bone_global_pose(bones.find_bone(bone)).origin / LIMB[clip].size()
		var path := move.limb_path
		var nearest := 9.0
		for k in 40: # nearest place of the path: a frame of delay is not an error of place
			var f := k / 39.0 * (path.point_count - 1)
			var p := path.get_point_position(int(f)).lerp(path.get_point_position(mini(int(f) + 1, path.point_count - 1)), fmod(f, 1.0))
			p = Vector3.UP + (p - Vector3.UP).rotated(Vector3.RIGHT, -_player.get_strike_bend())
			nearest = minf(nearest, (_vela.global_transform * p).distance_to(place))
		worst = maxf(worst, nearest)
	return worst if worst >= 0.0 else 9.0

func _others() -> void:
	# on the run
	var e := await _beast("side", 4.0)
	_player.speed = 5.0
	Input.action_press(&"move_forward")
	while _player.global_position.z - e.global_position.z > 1.9: await physics_frame
	_player.start_move(&"attack")
	await _ticks(30)
	Input.action_release(&"move_forward")
	_check(_landed.size() == 1 and _landed[0][0].display_name == "Lunge" and _landed[0][2].length() > 36.0, "a lunge on the run hits harder: %.1f N*s, standing 34.5" % (_landed[0][2].length() if _landed else 0.0))
	e.queue_free()
	# kick on the run: she stops for it
	e = await _beast("side", 9.0)
	Input.action_press(&"move_forward")
	await _ticks(30)
	_player.start_move(&"kick")
	await _ticks(15)
	var pace := Vector2(_player.velocity.x, _player.velocity.z).length()
	Input.action_release(&"move_forward")
	_check(pace < 0.3, "a kick on the run stops her: %.2f m/s" % pace)
	await _ticks(60)
	e.queue_free()

func _film() -> void:
	DirAccess.make_dir_recursive_absolute("res://logs/strike/")
	var ask := OS.get_cmdline_user_args()
	for n in root.find_children("*", "CanvasLayer", true, false): (n as CanvasLayer).visible = false
	_cam = Camera3D.new(); _cam.fov = 45; root.add_child(_cam)
	for what: String in MOVES:
		if MOVES.keys().any(func(m): return m in ask) and not what in ask: continue
		for from: String in ["front", "side", "back"]:
			if not from in ask: continue
			var e := await _beast(from, AWAY[what] - 0.25)
			await create_timer(0.8).timeout
			_vela.set("_fists_up", 4.0)
			_cam.look_at_from_position(Vector3(4.2, 1.5, 9.6), Vector3(0, 0.85, 8.9)); _cam.make_current()
			_strike(what)
			for n in 16:
				await RenderingServer.frame_post_draw
				root.get_texture().get_image().save_png("res://logs/strike/%s_%s_%02d.png" % [what, from, n])
				for i in (3 if n < 9 else 9): await process_frame
			e.queue_free()
			await create_timer(0.5).timeout
