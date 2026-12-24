extends SceneTree
## Looks at the water: walks a free camera over the falls, lakes and rivers near the origin and saves a
## picture of each to logs/water_*.png. No checks, the pictures are for the eye.
##   bash tools/play.sh -s res://tests/water_film.gd -- settings=user://water_film.cfg [only=fall,lake,river,wide] [weather=1] [seed=N]

var _args := OS.get_cmdline_user_args()
var _m: Node
var _p: CharacterBody3D
var _cam: Camera3D
var _shots := 0

func _arg(name: String, fallback: String) -> String:
	for a in _args:
		if a.begins_with(name + "="): return a.get_slice("=", 1)
	return fallback

func _hold(at: Vector3, seconds: float) -> void:
	var end := Time.get_ticks_msec() + int(seconds * 1000.0)
	while Time.get_ticks_msec() < end:
		_p.global_position = at
		_p.velocity = Vector3.ZERO
		await process_frame

## The same view with a thing and without it, in turns; the median of each.
func _price(what: String, from: Vector3, to: Vector3, turn_it: Callable) -> void:
	await _hold(from, 6.0)
	_cam.global_position = from
	_cam.look_at(to)
	var found := {true: [], false: []}
	for turn in 12:
		var on := turn % 2 == 1
		turn_it.call(on)
		for f in 150:
			await process_frame
			if f > 30: found[on].append(RenderingServer.viewport_get_measured_render_time_gpu(root.get_viewport_rid()))
	for on in found:
		found[on].sort()
		print("WATER price ", "with " if on else "without ", what, ": gpu median ", snappedf(found[on][found[on].size() / 2], 0.001), " p95 ", snappedf(found[on][found[on].size() * 95 / 100], 0.001), " ms")

func _hide_hud() -> void:
	if _args.has("hud"): return
	for kind in ["CanvasItem", "CanvasLayer"]:
		for n in root.find_children("*", kind, true, false): n.visible = false

func _snap(name: String, from: Vector3, to: Vector3, wait := 5.0) -> void:
	var ground: float = _m.call("ground_height", from.x, from.z)
	from.y = maxf(from.y, ground + 1.7)
	_cam.global_position = from
	_cam.look_at(to)
	await _hold(from + Vector3(0, 0.5, 0), wait)
	_cam.global_position = from
	_cam.look_at(to)
	_hide_hud()
	for i in 3: await process_frame
	await RenderingServer.frame_post_draw
	root.get_texture().get_image().save_png("res://logs/water_%s%s.png" % [name, _arg("tag", "")])
	_shots += 1
	print("WATER shot ", name, " from ", from, " to ", to, " gpu ", RenderingServer.viewport_get_measured_render_time_gpu(root.get_viewport_rid()), " ms")

## Dry ground by a lake, on the side where it comes first.
func _shore(at: Vector3) -> Vector3:
	for r in range(8, 400, 4):
		for k in 12:
			var p := at + Vector3(r, 0, 0).rotated(Vector3.UP, k * TAU / 12.0)
			var h: float = _m.call("ground_height", p.x, p.z)
			if h > at.y + 0.8 and r > 25: return Vector3(p.x, h, p.z)
	return at

func _initialize() -> void:
	var scene: Node = load("res://node_3d.tscn").instantiate()
	var seed_wanted := _arg("seed", "")
	if seed_wanted != "": scene.get_node("VividTerrainManager").set("seed", int(seed_wanted))
	root.add_child(scene)
	_m = scene.get_node("VividTerrainManager")
	_p = scene.get_node("VividPlayer")
	_p.set_physics_process(false)
	_p.set_process_input(false)
	var weather := scene.get_node_or_null("VividWeather")
	if weather: weather.call("force_now", int(_arg("weather", "0")))
	_cam = Camera3D.new()
	_cam.far = 2000.0
	_cam.fov = 70.0
	root.add_child(_cam)
	_cam.make_current()
	await _hold(Vector3(0, 30, 0), 4.0)
	var water := _m.get_node("Water")
	var land: Dictionary = water.call("landmarks", Vector3.ZERO)
	for i in _args: # set=reflections:0 — a uniform of the water, to see what a part of the picture comes from
		if i.begins_with("set="):
			for m in water.find_children("*", "MeshInstance3D", true, false):
				if m.material_override: m.material_override.set_shader_parameter(i.get_slice("=", 1).get_slice(":", 0), float(i.get_slice(":", 1)))
	var only := _arg("only", "wide,fall,lake,river").split(",")
	if only.has("wide"):
		var lakes: Array = land.lakes.filter(func(l): return not l.frozen)
		lakes.sort_custom(func(a, b): return a.area > b.area)
		for i in mini(3, lakes.size()):
			var at: Vector3 = lakes[i].at
			await _snap("wide%d" % i, at + Vector3(90, 24, 90), at - Vector3(20, 0, 20), 7.0)
	if only.has("top"):
		for i in 2:
			var at := Vector3(-300 + 600 * i, 0, 0)
			_cam.rotation = Vector3(-PI / 2, 0, 0)
			_cam.global_position = at + Vector3(0, 480, 0)
			await _hold(at + Vector3(0, 60, 0), 4.0)
			await RenderingServer.frame_post_draw
			root.get_texture().get_image().save_png("res://logs/water_top%d.png" % i)
	if only.has("lake"):
		var lakes: Array = land.lakes.filter(func(l): return not l.frozen)
		lakes.sort_custom(func(a, b): return a.area > b.area)
		var at: Vector3 = lakes[0].at
		await _snap("lake", _shore(at) + Vector3(0, 2, 0), at, 6.0)
	if only.has("fall"):
		var falls: Array = land.falls
		falls.sort_custom(func(a, b): return a.drop > b.drop)
		for i in mini(3, falls.size()):
			var f: Dictionary = falls[i]
			var side := Vector3(-f.way.z, 0, f.way.x)
			await _snap("fall%d" % i, f.at + f.way * 16.0 + side * 7.0 + Vector3(0, 4, 0), f.at + Vector3(0, f.drop * 0.45, 0), 6.0)
	if only.has("river"):
		var rivers: Array = land.rivers.filter(func(r): return not r.frozen)
		rivers.sort_custom(func(a, b): return a.width > b.width)
		for i in [0, rivers.size() / 4, rivers.size() / 2]:
			var r: Dictionary = rivers[i]
			var way: Vector3 = r.way.normalized()
			var side := Vector3(-way.z, 0, way.x)
			await _snap("river%d" % i, r.at - way * 14.0 + side * (r.width * 0.5 + 3.0) + Vector3(0, 3.5, 0), r.at + way * 12.0, 6.0)
	if only.has("puddle"):
		await _snap("puddle0", Vector3(14, 4, 10), Vector3(4, 1, -4), 4.0)
		await _snap("puddle1", Vector3(60, 14, 60), Vector3(0, 2, 0), 4.0)
	if only.has("under"):
		var lakes: Array = land.lakes.filter(func(l): return not l.frozen)
		lakes.sort_custom(func(a, b): return a.area > b.area)
		var at: Vector3 = lakes[1].at
		_cam.global_position = at + Vector3(0, -1.6, 0)
		_cam.look_at(at + Vector3(20, 1.0, 5))
		await _hold(at, 6.0)
		_hide_hud()
		await RenderingServer.frame_post_draw
		root.get_texture().get_image().save_png("res://logs/water_under.png")
	if only.has("cut"): # a river before and after a slice of 7 m is taken out of the land under it
		var rivers: Array = land.rivers.filter(func(r): return not r.frozen and r.depth > 1.0 and r.width > 7.0 and r.width < 16.0 and absf(r.way.y) < 0.3)
		var r: Dictionary = rivers[rivers.size() / 3]
		var way: Vector3 = r.way.normalized()
		var side := Vector3(-way.z, 0, way.x)
		var from: Vector3 = r.at + way * 34.0 + side * 20.0 + Vector3(0, 12, 0)
		await _snap("cut0", from, r.at, 6.0)
		_m.call("deform_box", r.at + Vector3(0, 1.0, 0), Vector3(17, 7, 17))
		await _snap("cut1", from, r.at, 6.0)
	if only.has("price"): await _price("water", Vector3(194, 30, -398), Vector3(84, 6, -508), func(on): water.visible = on)
	if only.has("price"): await _price("puddles", Vector3(60, 14, 60), Vector3(0, 2, 0), func(on): weather.call("set_flood", 1.0 if on else 0.0))
	for i in _args:
		if i.begins_with("at="):
			var v := i.get_slice("=", 1).split(",")
			await _snap("at", Vector3(float(v[0]), float(v[1]), float(v[2])), Vector3(float(v[3]), float(v[4]), float(v[5])), 8.0)
	quit()
