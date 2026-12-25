extends SceneTree
## What a frame costs in the scenes one plays: always the same places, the same blows, no limit of FPS.
##   T=80 bash tools/play.sh --audio-driver Dummy -s res://tests/perf_tour.gd -- [only=stand,run,dig,slide,lake,river,rain,enemies,strikes] [tag=before]
## One line per scene on stdout and in logs/perf_tour<tag>.csv. "load": the world dug by "dig" and "slide" of a run before
## is opened again and only its first seconds are measured. Sections: [PERF] in logs/vividflux.log.
## About a minute for each half: only=stand,run,dig,slide and only=lake,river,rain,enemies,strikes.
## Nothing else may run meanwhile (tasklist); compare two runs of each in turns.

var SEED := 424243 # nobody plays here: its edits are wiped

var _args := {}
var _m: Node
var _p: CharacterBody3D
var _cam: Camera3D
var _rows: PackedStringArray = []

func _initialize() -> void:
	for a in OS.get_cmdline_user_args():
		var kv := a.split("=", true, 1)
		_args[kv[0]] = kv[1] if kv.size() > 1 else true
	if _args.has("world"): SEED = int(_args.world) # with only=load: a copy of a world somebody has dug up
	_run()

func _run() -> void:
	var only: PackedStringArray = String(_args.get("only", "stand,run,dig,slide,lake,river,rain,enemies,strikes")).split(",")
	if not only.has("load") and not _args.has("world"):
		var old := "user://saves/worlds/world_%d/" % SEED
		for sub in ["voxel_deltas/", ""]:
			if DirAccess.dir_exists_absolute(old + sub): for f in DirAccess.get_files_at(old + sub): DirAccess.remove_absolute(old + sub + f)
	var scene: Node = load("res://node_3d.tscn").instantiate()
	_m = scene.get_node("VividTerrainManager")
	_p = scene.get_node("VividPlayer")
	_m.set("seed", SEED)
	_m.set("verbose_logging", false)
	scene.get_node("VividWeather").set("forced", 0)
	if scene.has_node("VividEnemy"): scene.get_node("VividEnemy").free()
	root.add_child(scene)
	current_scene = scene
	_free_run()
	_p.set_process_input(false)
	RenderingServer.viewport_set_measure_render_time(root.get_viewport_rid(), true)
	_cam = Camera3D.new()
	_cam.far = 2000.0
	root.add_child(_cam)
	if only.has("load"):
		await _measure("load", 8.0)
		_finish()
		return
	await create_timer(7.0).timeout
	_free_run()
	var land: Dictionary = _m.get_node("Water").call("landmarks", Vector3.ZERO)
	if only.has("stand"): await _measure("stand", 5.0)
	if only.has("run"):
		var from := _p.global_position
		await _measure("run", 8.0, func(t: float):
			var x := from.x + 12.0 * t
			_p.global_position = Vector3(x, _m.call("ground_height", x, from.z) + 1.0, from.z)
			_p.velocity = Vector3.ZERO)
	if only.has("dig"):
		var from := _p.global_position
		var dug := [0]
		await _measure("dig", 8.0, func(t: float):
			while dug[0] < mini(40, int(t / 0.15)):
				var a: float = dug[0] * 0.45
				var at: Vector3 = from + Vector3(cos(a), 0, sin(a)) * (5.0 + dug[0] * 0.12)
				_m.call("deform_sphere", Vector3(at.x, _m.call("ground_height", at.x, at.z) - 0.5, at.z), 2.6)
				dug[0] += 1)
	if only.has("slide"):
		var hill := Vector3(0, -1e9, 0)
		for z in range(-420, 421, 14): for x in range(-420, 421, 14):
			var h: float = _m.call("ground_height", x, z)
			if h > hill.y: hill = Vector3(x, h, z)
		await _go(hill + Vector3(-70, 30, 70), hill - Vector3(0, 12, 0), 7.0)
		_m.call("deform_blade", hill - Vector3(0, 17, 0), Vector2(200, 200), Basis(Vector3(0, 0, 1), deg_to_rad(24.0)), Vector3(-3e8, 0, 0))
		await _measure("slide", 10.0)
	var lakes: Array = land.lakes.filter(func(l): return not l.frozen)
	lakes.sort_custom(func(a, b): return a.area > b.area)
	var rivers: Array = land.rivers.filter(func(r): return not r.frozen)
	rivers.sort_custom(func(a, b): return a.width > b.width)
	var river: Dictionary = rivers[rivers.size() / 4]
	var beside: Vector3 = river.at - river.way.normalized() * 14.0 + Vector3(-river.way.z, 0, river.way.x).normalized() * (river.width * 0.5 + 3.0) + Vector3(0, 3.5, 0)
	if only.has("lake"):
		await _go(lakes[0].at + Vector3(60, 9, 60), lakes[0].at, 5.0)
		await _measure("lake", 5.0)
	if only.has("river"):
		await _go(beside, river.at, 5.0)
		await _measure("river", 5.0)
	if only.has("rain"):
		await _go(beside, river.at, 2.0 if only.has("river") else 5.0)
		current_scene.get_node("VividWeather").call("force_now", 1)
		await create_timer(1.0).timeout
		await _measure("rain", 5.0)
		current_scene.get_node("VividWeather").call("force_now", 0)
	if only.has("enemies"):
		await _stand_at(Vector3(0, 0, 0), 5.0)
		var kind := load("res://resources/enemies/inugami.tres").duplicate() as VividEnemyData
		kind.attack_damage = 0.0
		var director := VividEnemyDirector.new()
		director.kinds = [kind] as Array[VividEnemyData]
		director.generate_points = false
		director.threat_budget = 24
		director.max_alive = 24
		for i in 8:
			var point := VividEnemyPoint.new()
			point.count = 3
			point.role = VividEnemy.ROLE_PATROL
			point.position = _p.global_position + Vector3(cos(TAU * i / 8), 0, sin(TAU * i / 8)) * 24.0
			point.position.y = _m.call("ground_height", point.position.x, point.position.z)
			current_scene.add_child(point)
		current_scene.add_child(director)
		await create_timer(2.0).timeout
		for e in director.get_children(): if e is VividEnemy: e.take_damage(1.0, _p)
		await create_timer(2.0).timeout
		await _measure("enemies", 5.0)
	if only.has("strikes"):
		if not only.has("enemies"): await _stand_at(Vector3(0, 0, 0), 5.0)
		var next := [0.0, 0]
		await _measure("strikes", 5.0, func(t: float):
			if t < next[0]: return
			_p.call("start_move", [&"attack", &"kick", &"shove"][next[1] % 3])
			next[0] = t + 0.8
			next[1] += 1)
	_finish()

func _free_run() -> void:
	Engine.max_fps = 0 # the settings have their own opinion
	DisplayServer.window_set_vsync_mode(DisplayServer.VSYNC_DISABLED)

func _stand_at(at: Vector3, wait: float) -> void:
	_p.call("set_observer", false)
	_p.find_child("PlayerCamera", true, false).make_current()
	_p.global_position = Vector3(at.x, _m.call("ground_height", at.x, at.z) + 1.0, at.z)
	_p.velocity = Vector3.ZERO
	await create_timer(wait).timeout

func _go(from: Vector3, to: Vector3, wait: float) -> void:
	_p.call("set_observer", true)
	from.y = maxf(from.y, _m.call("ground_height", from.x, from.z) + 1.7)
	_p.global_position = from
	_p.velocity = Vector3.ZERO
	_cam.make_current()
	_cam.global_position = from
	_cam.look_at(to)
	await create_timer(wait).timeout

func _measure(what: String, seconds: float, step := Callable()) -> void:
	_free_run()
	if what != "load": await create_timer(0.4).timeout # the switch itself costs a frame of 20 ms
	var times: PackedFloat32Array = []
	var gpu: PackedFloat32Array = []
	var began := Time.get_ticks_usec()
	var last := began
	while last - began < seconds * 1e6:
		if step.is_valid(): step.call((last - began) / 1e6)
		await process_frame
		var now := Time.get_ticks_usec()
		times.append((now - last) / 1000.0)
		gpu.append(RenderingServer.viewport_get_measured_render_time_gpu(root.get_viewport_rid()))
		last = now
	var sum := 0.0
	for t in times: sum += t
	var gpu_sum := 0.0
	for t in gpu: gpu_sum += t
	var worst := range(times.size()) # which frames, and when in the scene
	worst.sort_custom(func(a, b): return times[a] > times[b])
	var when := func(i: int) -> String:
		var t := 0.0
		for k in i: t += times[k]
		return "%.1f ms at %.2f s" % [times[i], t / 1000.0]
	print("TOUR worst of ", what, ": ", ", ".join(worst.slice(0, 6).map(when)))
	times.sort()
	gpu.sort()
	var n := times.size()
	_rows.append("%s,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%d" % [what, sum / n, times[n / 2], times[int(n * 0.99)], times[n - 1], gpu_sum / n, gpu[int(n * 0.99)], n])
	print("TOUR %-8s avg %.2f median %.2f p99 %.2f max %.2f ms | gpu avg %.2f p99 %.2f | %d frames" % [what, sum / n, times[n / 2], times[int(n * 0.99)], times[n - 1], gpu_sum / n, gpu[int(n * 0.99)], n])
	printerr("TOUR done ", what)

func _finish() -> void:
	var f := FileAccess.open("res://logs/perf_tour%s.csv" % _args.get("tag", ""), FileAccess.WRITE)
	f.store_string("scene,avg,median,p99,max,gpu_avg,gpu_p99,frames\n" + "\n".join(_rows) + "\n")
	f.close()
	quit()
