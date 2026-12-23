extends SceneTree
## What enemies cost on the real land: frame time without them, with N far away, with N in a fight.
##   Godot_console.exe --path . -s res://tests/enemy_bench.gd -- 40 settings=user://smoke_settings.cfg
##   (rendered; with --headless it shows the CPU side only). About 45 s.
## Enemy ticks alone: "enemies" in the [PERF] lines of logs/vividflux.log. Nothing else may be
## building or running meanwhile.

const SEED := 424242
const MEASURE := 6.0

var _player: Node3D
var _land: Node
var _director: VividEnemyDirector

func _initialize() -> void:
	var args := OS.get_cmdline_user_args()
	var count := int(args[0]) if args.size() > 0 and args[0].is_valid_int() else 40
	var scene: Node = load("res://node_3d.tscn").instantiate()
	_land = scene.get_node("VividTerrainManager")
	_land.set("seed", SEED)
	_land.set("verbose_logging", false)
	_player = scene.get_node("VividPlayer")
	scene.get_node("VividEnemy").free()
	root.add_child(scene)
	current_scene = scene
	Engine.max_fps = 0
	DisplayServer.window_set_vsync_mode(DisplayServer.VSYNC_DISABLED)
	await create_timer(8.0).timeout # the land around is built
	await _measure("no enemies")

	var harmless := load("res://resources/enemies/inugami.tres").duplicate() as VividEnemyData
	harmless.attack_damage = 0.0
	_director = VividEnemyDirector.new()
	_director.kinds = [harmless] as Array[VividEnemyData]
	_director.generate_points = false
	_director.threat_budget = count
	_director.max_alive = count
	_place(count, 78.0)
	scene.add_child(_director)
	await create_timer(3.0).timeout
	await _measure("%d far, walking" % _director.get_alive())

	for p in get_nodes_in_group("enemy_point"):
		p.free()
	_director.reset()
	_place(count, 27.0)
	await create_timer(2.0).timeout
	for e in _director.get_children():
		if e.get_state() == VividEnemy.STATE_IDLE:
			e.take_damage(1.0, _player)
	await create_timer(3.0).timeout
	await _measure("%d around the player" % _director.get_alive())
	quit()

func _place(count: int, distance: float) -> void:
	for i in 8:
		var a := TAU * i / 8
		var p := VividEnemyPoint.new()
		p.count = count / 8
		p.role = VividEnemy.ROLE_PATROL
		p.position = _player.global_position + Vector3(cos(a), 0, sin(a)) * distance
		p.position.y = _land.call("ground_height", p.position.x, p.position.z)
		current_scene.add_child(p)

func _measure(what: String) -> void:
	var times: PackedFloat32Array = []
	var end := Time.get_ticks_usec() + int(MEASURE * 1e6)
	var last := Time.get_ticks_usec()
	while last < end:
		await process_frame
		var now := Time.get_ticks_usec()
		times.append((now - last) / 1000.0)
		last = now
	times.sort()
	var sum := 0.0
	for t in times: sum += t
	var states := {}
	if _director:
		for e in _director.get_children():
			var key := "far" if e.is_far() else "near"
			states[key] = states.get(key, 0) + 1
	print("BENCH %-22s avg %.2f median %.2f p95 %.2f p99 %.2f ms, %d frames %s" % [what, sum / times.size(),
		times[times.size() / 2], times[int(times.size() * 0.95)], times[int(times.size() * 0.99)], times.size(), states])
