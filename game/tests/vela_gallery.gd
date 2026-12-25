extends SceneTree
## Pictures for gifs of every clip and every blow; tools/make_gifs.py puts them together (it starts this too).
##   bash tools/play.sh --fixed-fps 60 -s res://tests/vela_gallery.gd -- clips|fights [names]     -> logs/gallery/<name>/*.png, info.json

const OUT := "res://logs/gallery/"
const SIZE := Vector2i(360, 400)
const ALL_KEYS: Array[StringName] = [&"attack", &"kick", &"shove", &"block", &"dash", &"move_left", &"move_right", &"move_forward", &"move_back", &"sprint", &"jump"]
## name: [metres to the beast (0 none), does it attack, ticks to film, [[tick, key, down], ..]]
const FIGHTS := {
	"01_jab": [1.9, false, 50, [[4, "attack", 1], [6, "attack", 0]]],
	"02_power_straight": [1.9, false, 75, [[4, "attack", 1], [24, "attack", 0]]],
	"03_lunge": [1.9, false, 65, [[2, "move_forward", 1], [4, "attack", 1], [6, "attack", 0], [6, "move_forward", 0]]],
	"04_uppercut": [1.6, false, 60, [[2, "move_back", 1], [4, "attack", 1], [6, "attack", 0], [6, "move_back", 0]]],
	"05_hook": [1.6, false, 60, [[2, "move_left", 1], [4, "attack", 1], [6, "attack", 0], [6, "move_left", 0]]],
	"06_elbow": [1.6, false, 80, [[2, "move_left", 1], [4, "attack", 1], [6, "move_left", 0], [24, "attack", 0]]],
	"07_push_kick": [1.9, false, 70, [[4, "kick", 1], [6, "kick", 0]]],
	"08_axe_kick": [1.9, false, 90, [[4, "kick", 1], [24, "kick", 0]]],
	"09_knee": [1.6, false, 70, [[2, "move_forward", 1], [4, "kick", 1], [6, "kick", 0], [6, "move_forward", 0]]],
	"10_sweep": [1.9, false, 70, [[2, "move_back", 1], [4, "kick", 1], [6, "kick", 0], [6, "move_back", 0]]],
	"11_roundhouse": [1.9, false, 70, [[2, "move_right", 1], [4, "kick", 1], [6, "kick", 0], [6, "move_right", 0]]],
	"12_spinning_kick": [1.9, false, 95, [[2, "move_right", 1], [4, "kick", 1], [6, "move_right", 0], [24, "kick", 0]]],
	"13_shove": [1.6, false, 70, [[4, "shove", 1], [6, "shove", 0]]],
	"19_backfist": [1.9, false, 125, [[2, "move_right", 1], [4, "kick", 1], [6, "move_right", 0], [24, "kick", 0], [62, "attack", 1], [64, "attack", 0]]],
	"20_back_kick": [1.9, false, 135, [[2, "move_right", 1], [4, "kick", 1], [6, "move_right", 0], [24, "kick", 0], [62, "kick", 1], [64, "kick", 0]]],
	"30_chain_jab_uppercut_kick_hook": [1.7, false, 160, [[4, "attack", 1], [6, "attack", 0], [28, "move_back", 1], [30, "attack", 1], [32, "attack", 0], [32, "move_back", 0],
		[60, "kick", 1], [62, "kick", 0], [104, "move_left", 1], [106, "attack", 1], [108, "attack", 0], [108, "move_left", 0]]],
	"31_chain_knee_elbow": [1.6, false, 130, [[2, "move_forward", 1], [4, "kick", 1], [6, "kick", 0], [6, "move_forward", 0], [44, "move_left", 1], [46, "attack", 1], [48, "move_left", 0], [66, "attack", 0]]],
	"40_block": [3.4, true, 75, [[0, "block", 1]]],
	"41_parry": [3.4, true, 60, []],
	"42_duck": [1.9, false, 50, [[4, "dash", 1], [6, "dash", 0]]],
	"43_dodge_back": [1.9, false, 60, [[4, "move_back", 1], [4, "dash", 1], [7, "dash", 0], [7, "move_back", 0]]],
	"44_dodge_side": [1.9, false, 60, [[4, "move_right", 1], [4, "dash", 1], [7, "dash", 0], [7, "move_right", 0]]],
	"46_dodge_left": [1.9, false, 60, [[4, "move_left", 1], [4, "dash", 1], [7, "dash", 0], [7, "move_left", 0]]],
	"47_dodge_walks_on": [0.0, false, 80, [[4, "move_right", 1], [4, "dash", 1], [7, "dash", 0]]],
	"45_dodge_into_jab": [3.4, false, 75, [[4, "move_forward", 1], [6, "dash", 1], [6, "attack", 1], [9, "attack", 0], [20, "dash", 0], [20, "move_forward", 0]]],
}

var _scene: Node
var _player: CharacterBody3D
var _vela: Node3D
var _moves: RefCounted
var _eyes: Array[Camera3D] = []
var _views: Array[SubViewport] = []
var _touch := -1
var _tick := 0

func _initialize() -> void:
	_scene = load("res://scenes/levels/enemy_lab.tscn").instantiate()
	_scene.refill = false
	(_scene.get_node("VividEnemyDirector") as VividEnemyDirector).threat_budget = 0
	_player = _scene.get_node("VividPlayer")
	_vela = Node3D.new()
	_vela.set_script(load("res://characters/vela/vela.gd"))
	_vela.name = "Vela"
	_player.add_child(_vela)
	root.add_child(_scene)
	current_scene = _scene
	_player.speed = 5.0
	_player.strike_landed.connect(func(_move, _at, _push, _balance): if _touch < 0: _touch = _tick)
	for n in root.find_children("*", "CanvasLayer", true, false): (n as CanvasLayer).visible = false
	for i in 2:
		var view := SubViewport.new()
		view.size = SIZE
		view.msaa_3d = Viewport.MSAA_4X
		view.render_target_update_mode = SubViewport.UPDATE_ALWAYS
		root.add_child(view)
		view.world_3d = root.world_3d
		var eye := Camera3D.new()
		eye.fov = 32
		view.add_child(eye)
		eye.make_current()
		_views.append(view)
		_eyes.append(eye)
	await _ticks(60)
	_moves = _vela.get("_moves")
	var ask := OS.get_cmdline_user_args()
	if "clips" in ask: await _clips(ask)
	if "fights" in ask: await _fights(ask)
	quit()

func _ticks(n: int) -> void:
	for i in n: await physics_frame

func _key(action: StringName, down: bool) -> void:
	var e := InputEventAction.new()
	e.action = action
	e.pressed = down
	Input.parse_input_event(e)

func _shot(folder: String, n: int) -> void:
	await RenderingServer.frame_post_draw
	var both := Image.create_empty(SIZE.x * 2, SIZE.y, false, Image.FORMAT_RGB8)
	for i in 2:
		var one := _views[i].get_texture().get_image()
		one.convert(Image.FORMAT_RGB8)
		both.blit_rect(one, Rect2i(Vector2i.ZERO, SIZE), Vector2i(SIZE.x * i, 0))
	both.save_png("%s/%03d.png" % [folder, n]) # still ground stays the same to the bit: gifs keep only what moves

func _open(what: String) -> String:
	var folder := OUT + what
	DirAccess.make_dir_recursive_absolute(folder)
	for old in DirAccess.get_files_at(folder): DirAccess.remove_absolute(folder + "/" + old)
	return folder

func _note(folder: String, info: Dictionary) -> void:
	FileAccess.open(folder + "/info.json", FileAccess.WRITE).store_string(JSON.stringify(info))

## Every clip of the model by itself: from her right side and from ahead on the left.
func _clips(ask: PackedStringArray) -> void:
	_vela.set_process(false) # the clips are ours now
	var o := _vela.global_position
	_eyes[0].look_at_from_position(o + Vector3(4.3, 1.15, -0.2), o + Vector3(0, 0.9, -0.2))
	_eyes[1].look_at_from_position(o + Vector3(-1.7, 1.45, -3.9), o + Vector3(0, 0.9, -0.1))
	var strikes: Dictionary = JSON.parse_string(FileAccess.get_file_as_string("res://characters/vela/vela.json"))["strike_s"]
	var gaits: Array[StringName] = _moves.GAITS
	var names: Array[StringName] = gaits.duplicate()
	names.append_array(_moves._length.keys())
	for clip: StringName in names:
		if ask.size() > 1 and not String(clip) in ask: continue
		var folder := _open(clip)
		var runs := String(clip).ends_with("_run")
		var length: float
		_moves.play(&"fight", 0.0)
		_moves.uncover()
		await _go_on(40)
		if clip in gaits:
			_moves.go(_moves._speeds[gaits.find(clip)], 0.0, 0.0)
			await _go_on(60)
			length = _moves.get_stride_seconds() * (2 if _moves.get_stride_seconds() < 0.6 else 1)
		elif runs: # these are for the part above the pelvis, over legs that run
			_moves.go(5.0, 0.0, 0.0)
			await _go_on(60)
			_moves.strike_over(clip, 0.0)
			length = _moves._length[clip]
		else:
			_moves.play(clip, 0.0, true)
			length = _moves._length[clip]
		var every := 1 if length < 1.3 else 2 if length < 4.0 else 4
		var frames := int(length * 60.0 / every)
		for n in frames:
			await _shot(folder, n)
			await _go_on(every - 1)
			_moves.tick(1.0 / 60.0)
			if runs and clip == &"block_run": _moves._over_left = 1.0
		var marks: Variant = strikes.get(String(clip).trim_suffix("_step").trim_suffix("_run"))
		_note(folder, {"every": every, "frames": frames, "seconds": length, "strike": marks})
		print("GALLERY ", clip, " ", frames)

func _go_on(frames: int) -> void:
	for i in frames:
		_moves.tick(1.0 / 60.0)
		await process_frame

## Every blow through the keys of the game, at a beast.
func _fights(ask: PackedStringArray) -> void:
	for what: String in FIGHTS:
		if ask.size() > 1 and not what in ask: continue
		var plan: Array = FIGHTS[what]
		for action in ALL_KEYS: _key(action, false)
		await _ticks(110)
		_player.velocity = Vector3.ZERO
		_player.global_position = Vector3(0, 0.95, 10)
		_player.rotation = Vector3.ZERO
		_vela.set("_fists_up", 9.0)
		var goes := _player.global_position
		var e: VividEnemy = null
		if plan[0] > 0.0:
			e = VividEnemy.new()
			e.data = load("res://resources/enemies/inugami.tres")
			e.enable_attack = plan[1]
			e.max_hp = 100000.0
			e.position = Vector3(0, 0.05, 10.0 - plan[0])
			e.rotation.y = PI
			_scene.add_child(e)
		await _ticks(20)
		if plan[1]:
			if what == "40_block": _key(&"block", true)
			while e.get_state() != VividEnemy.STATE_ATTACK: await physics_frame
			if what == "41_parry": _key(&"block", true)
		var folder := _open(what)
		_touch = -1
		for n: int in plan[2]:
			_tick = n
			for k: Array in plan[3]:
				if k[0] == n: _key(k[1], k[2] == 1)
			if goes.distance_to(_player.global_position) > 0.25: # the eyes stand still until she leaves the place
				goes = _player.global_position + (goes - _player.global_position).limit_length(0.25)
			_eyes[0].look_at_from_position(goes + Vector3(5.6, 0.55, -0.8), goes + Vector3(0, -0.1, -0.8))
			_eyes[1].look_at_from_position(goes + Vector3(-3.0, 0.95, 3.6), goes + Vector3(0, -0.1, -0.6))
			await _shot(folder, n)
		_note(folder, {"every": 1, "frames": plan[2], "seconds": plan[2] / 60.0, "touch": _touch})
		print("GALLERY ", what, " touch at ", _touch)
		if e: e.queue_free()
