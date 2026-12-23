extends SceneTree
## Walking on cut ground: a crack stays open, does not swallow who walks over a narrow one, and
## nobody ends up under the ground when it closes over them.
##   Godot_console.exe --headless --fixed-fps 60 --path . -s res://tests/walk_smoke.gd -- settings=user://smoke_settings.cfg

const SEED := 424246 # not a world anybody plays: its edits are wiped
var _m: Node
var _p: CharacterBody3D
var _failed := 0
var _slits := ["run", "walk", "stop"]

func _initialize() -> void: _run()

func _check(ok: bool, what: String, told := "") -> void:
	print("[WALK] ", "ok   " if ok else "FAIL ", what, "  ", told)
	if not ok: _failed += 1

func _ground(p: Vector3) -> float: return _m.call("ground_height", p.x, p.z)

func _wait(seconds: float, each := Callable()) -> void:
	for i in int(seconds * 60.0):
		await physics_frame
		if each.is_valid(): each.call()

func _put(p: Vector3) -> void:
	_p.global_position = p
	_p.velocity = Vector3.ZERO

func _run() -> void:
	var dir := "user://saves/worlds/world_%d/voxel_deltas/" % SEED
	if DirAccess.dir_exists_absolute(dir): for f in DirAccess.get_files_at(dir): DirAccess.remove_absolute(dir + f)
	var scene: Node = load("res://node_3d.tscn").instantiate()
	_m = scene.get_node("VividTerrainManager")
	_p = scene.get_node("VividPlayer")
	_m.set("seed", SEED)
	_m.set("verbose_logging", false)
	root.add_child(scene)
	current_scene = scene
	for i in 3: await process_frame
	# The flattest soil around.
	var at := Vector3.ZERO
	var best := 1e9
	for x in range(-120, 121, 12):
		for z in range(-120, 121, 12):
			var low := 1e9
			var high := -1e9
			for k in 16:
				var h := _ground(Vector3(x + (k % 4) * 8 - 12, 0, z + (k / 4) * 8 - 12))
				low = minf(low, h)
				high = maxf(high, h)
			if high - low < best and high > 3.0:
				best = high - low
				at = Vector3(x, 0, z)
	at.y = _ground(at)
	print("[WALK] place ", at, " uneven by ", best)
	await _wait(6.0, func(): _put(at + Vector3(0, 6, 14)))
	# The vertical blow of the player.
	var half := Vector2(45, 40)
	_m.call("deform_blade", at + Vector3(18, 0, 0), half, Basis(Vector3.RIGHT, Vector3.BACK, Vector3.RIGHT.cross(Vector3.BACK)), Vector3(2e7, 0, 0))
	var depth := func() -> Array:
		var deep := 0.0
		var wide := 0
		for z in range(-8, 9):
			var d: float = at.y - _ground(at + Vector3(10, 0, z))
			deep = maxf(deep, d)
			wide += int(d > 1.5)
		return [snappedf(deep, 0.1), wide]
	var log := []
	for i in 10:
		await _wait(0.5, func(): _put(at + Vector3(0, 6, 14)))
		log.append(depth.call())
	print("[WALK] deep, wide every 0.5 s: ", log)
	var most := 0.0
	for l in log: most = maxf(most, l[0])
	_check(most > 3.0 and log[-1][0] > 0.7 * most, "crack stays open", "%.1f m, after 5 s %.1f m" % [most, log[-1][0]])
	# A slit one metre wide right across the way: walked over at a run, slowly, and stood on.
	var slit := at + Vector3(0, 0, 40)
	slit.y = _ground(slit)
	_m.call("deform_box", slit, Vector3(12, 6, 0.55), Basis())
	await _wait(3.0, func(): _put(slit + Vector3(0, 4, 8)))
	print("[WALK] slit deep ", slit.y - _ground(slit))
	for run in _slits:
		_put(slit + Vector3(3, 1.2, 5))
		_p.rotation = Vector3.ZERO # forward is -z
		await _wait(0.7)
		var low := [1e9]
		Input.action_press("move_forward", 1.0 if run == "run" else 0.4)
		if run == "run": Input.action_press("sprint")
		for i in 240:
			await physics_frame
			if absf(_p.global_position.z - slit.z) < 2.0: low[0] = minf(low[0], _p.global_position.y - 0.9 - slit.y)
			if _p.global_position.z < slit.z - 3.0: break
			if run == "stop" and absf(_p.global_position.z - slit.z) < 0.15: break
		Input.action_release("move_forward")
		Input.action_release("sprint")
		if run == "stop": # and stood on
			_put(slit + Vector3(3, 1.2, 0))
			for i in 90:
				await physics_frame
				low[0] = minf(low[0], _p.global_position.y - 0.9 - slit.y)
		var went: float = slit.z - _p.global_position.z
		_check(low[0] > -0.8 and (went > 2.0 or run == "stop"), "slit, " + run, "lowest %.2f m, past it by %.1f m" % [low[0], went])
	# At the bottom of a trench too deep to stand: its walls come down on who is there.
	var pit := at + Vector3(0, 0, 90)
	pit.y = _ground(pit)
	_put(pit + Vector3(0, 3, 10))
	await _wait(3.0, func(): _put(pit + Vector3(0, 6, 12)))
	_m.call("deform_box", pit, Vector3(9, 32, 1.6), Basis())
	await _wait(0.25)
	_put(Vector3(pit.x, _ground(pit) + 1.5, pit.z))
	var before := _ground(pit)
	var under := 0.0
	for i in 360:
		await physics_frame
		under = minf(under if i > 0 else 0.0, _p.global_position.y - 0.9 - _ground(_p.global_position))
	var left: float = _p.global_position.y - 0.9 - _ground(_p.global_position)
	_check(_ground(pit) > before + 3.0, "deep trench falls in", "%.1f m up" % (_ground(pit) - before))
	_check(left > -0.6 and _p.global_position.y > before, "nobody is left under the ground", "worst %.1f m, in the end %.1f m" % [under, left])
	quit(_failed)
