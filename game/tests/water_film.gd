extends SceneTree
## Looks at the water: walks a free camera over the falls, lakes and rivers near the origin and saves a
## picture of each to logs/water_*.png. No checks, the pictures are for the eye.
##   bash tools/play.sh -s res://tests/water_film.gd -- settings=user://water_film.cfg [only=fall,lake,river,wide,pit] [weather=1] [seed=N] [pace=0.6: shorter waits]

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
	var end := Time.get_ticks_msec() + int(seconds * 1000.0 * float(_arg("pace", "1")))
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
	RenderingServer.force_draw(false) # frame_post_draw never comes while the window is not shown
	root.get_texture().get_image().save_png("res://logs/water_%s%s.png" % [name, _arg("tag", "")])
	_shots += 1
	printerr("shot ", name, " at ", Time.get_ticks_msec() / 1000.0)
	print("WATER shot ", name, " from ", from, " to ", to, " gpu ", RenderingServer.viewport_get_measured_render_time_gpu(root.get_viewport_rid()), " ms")

## Dry ground by a lake, on the side where it comes first.
func _shore(at: Vector3) -> Vector3:
	for r in range(8, 400, 4):
		for k in 12:
			var p := at + Vector3(r, 0, 0).rotated(Vector3.UP, k * TAU / 12.0)
			var h: float = _m.call("ground_height", p.x, p.z)
			if h > at.y + 0.8 and r > 25: return Vector3(p.x, h, p.z)
	return at

## Where the bank of a lake is lowest for 16 m inland: the waterline there and the way out of the lake.
func _flat_shore(lakes: Array, water: Node) -> Dictionary:
	var best := {}
	for l in lakes:
		if l.frozen or l.area < 4000.0: continue
		for k in 24:
			var way := Vector3(1, 0, 0).rotated(Vector3.UP, k * TAU / 24.0)
			for r in range(8, 200):
				var p: Vector3 = l.at + way * r
				if water.call("state_at", p).near: continue
				var high := 0.0
				var low := 9.0
				for q in range(1, 16):
					var over: float = _m.call("ground_height", p.x + way.x * q, p.z + way.z * q) - l.at.y
					high = maxf(high, over)
					low = minf(low, over + (0.0 if q > 4 else 1.0))
				if low < 0.3: break
				var pit := p + way * 10.0 # not on a spit: the pit must not reach the water some other way
				if range(16).any(func(q): return water.call("state_at", pit + Vector3(8, 0, 0).rotated(Vector3.UP, q * TAU / 16.0)).near): break
				if high < best.get("high", 1e9): best = {"high": high, "at": p, "out": way, "level": l.at.y}
				break
	return best

func _initialize() -> void:
	var scene: Node = load("res://node_3d.tscn").instantiate()
	var seed_wanted := _arg("seed", "")
	if seed_wanted != "": scene.get_node("VividTerrainManager").set("seed", int(seed_wanted))
	root.add_child(scene)
	_m = scene.get_node("VividTerrainManager")
	_p = scene.get_node("VividPlayer")
	_p.set_physics_process(false)
	_p.visible = false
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
	if only.has("shore"): # the edge of a lake close by, eight pictures half a second apart
		var spot := _flat_shore(land.lakes, water)
		var away: Vector3 = spot.out
		for k in 8: await _snap("shore%d" % k, spot.at + away * 5.0 + Vector3(-away.z, 0, away.x) * 3.0 + Vector3(0, 2.2, 0), spot.at - away * 3.0, 6.0 if k == 0 else 0.5)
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
			print("WATER river ", i, " speed ", r.speed, " width ", r.width, " rough ", r.rough)
	if only.has("flow"): # the same place three times, 0.4 s apart: what moves and which way
		var rivers: Array = land.rivers.filter(func(r): return not r.frozen and r.width > 6.0 and r.rough < 0.3)
		rivers.sort_custom(func(a, b): return a.speed < b.speed)
		for part in [0.2, 0.5, 0.95]:
			var r: Dictionary = rivers[int(rivers.size() * part)]
			var way: Vector3 = r.way.normalized()
			var side := Vector3(-way.z, 0, way.x)
			print("WATER flow ", part, " speed ", r.speed, " width ", r.width, " rough ", r.rough)
			for k in 3:
				await _snap("flow%d_%d" % [int(part * 100), k], r.at + side * (r.width * 0.5 + 5.0) + Vector3(0, 5, 0), r.at + way * 2.0, 5.0 if k == 0 else 0.3)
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
	if only.has("pit"): # a pit by a lake, deeper than its level: closed first, then let in through a channel, then filled up again
		var spot := _flat_shore(land.lakes, water)
		var out: Vector3 = spot.out
		var level: float = spot.level
		var pit: Vector3 = spot.at + out * 10.0
		var from: Vector3 = spot.at + out * 20.0 + Vector3(-out.z, 0, out.x) * 9.0 + Vector3(0, 7.5, 0)
		var above: Vector3 = spot.at + out * 5.1 + Vector3(0, 24, 0)
		print("WATER pit ", spot)
		await _snap("pit0", from, pit - out * 4.0, 8.0)
		var turn := Basis(Vector3.UP, atan2(-out.z, out.x))
		_m.call("deform_box", Vector3(pit.x, level + 1.0, pit.z), Vector3(2.8, 4.0, 2.8), turn)
		await _snap("pit1_closed", from, pit - out * 2.0, 6.0)
		await _snap("pit1_closed_top", above, spot.at + out * 5.0, 0.3)
		print("WATER pit closed: ", water.call("state_at", Vector3(pit.x, level - 2.0, pit.z)))
		_m.call("deform_box", Vector3(spot.at.x, level + 1.0, spot.at.z) + out * 3.5, Vector3(5.5, 2.2, 1.3), turn)
		for k in 6:
			await _snap("pit2_open%d" % k, from, pit - out * 2.0, 1.2 if k < 5 else 14.0)
			print("WATER pit open: ", water.call("state_at", Vector3(pit.x, level - 2.0, pit.z)))
		await _snap("pit2_open_top", above, spot.at + out * 5.0, 0.3)
		_m.call("heap_up", spot.at + out * 2.0, Vector2(2.2, 2.2), level + 0.8)
		await _snap("pit3_shut", from, pit - out * 2.0, 6.0)
	if only.has("dam"): # a river of the plain is dammed up, then the dam is cut through
		var rivers: Array = land.rivers.filter(func(r): return not r.frozen and r.width > 7.0 and r.rough < 0.1 and absf(r.at.x) < 500.0 and absf(r.at.z) < 500.0)
		var r: Dictionary = rivers[int(_arg("n", str(rivers.size() / 2)))] # n=: a stretch well below the outlet
		var way: Vector3 = r.way.normalized()
		var side := Vector3(-way.z, 0, way.x)
		var from: Vector3 = r.at - way * 38.0 + side * 34.0 + Vector3(0, 20, 0)
		print("WATER dam in ", rivers.size(), " places, at ", r)
		await _snap("dam0", from, r.at, 7.0)
		_m.call("heap_up", r.at, Vector2(4, 36) if absf(way.x) > absf(way.z) else Vector2(36, 4), r.at.y + 2.5)
		for k in 3:
			await _snap("dam%d" % (k + 1), from, r.at, [3.0, 6.0, 14.0][k])
			var after: Dictionary = water.call("landmarks", r.at)
			print("WATER dam settles in ", after.get("settles_in"), " open ", after.rivers.filter(func(q): return q.open).size(), " pools ", after.pools)
		if not only.has("whole"):
			_m.call("deform_box", r.at + Vector3(0, 2, 0), Vector3(6, 4, 6))
			await _snap("dam4", from, r.at, 8.0)
	if only.has("breach"): # a lake is let out through a trench: the stream on its way, the end
		var best := {}
		for l in land.lakes:
			if l.frozen or l.closed or l.at.y - _m.call("ground_height", l.at.x, l.at.z) < 3.0: continue
			for k in 16:
				var way := Vector3(1, 0, 0).rotated(Vector3.UP, k * TAU / 16.0)
				for r in range(24, 130, 4):
					var p: Vector3 = l.at + way * r
					var h: float = _m.call("ground_height", p.x, p.z)
					if h < l.at.y - 4.0 and not water.call("state_at", p).near:
						if best.is_empty() or r < best.r: best = {"lake": l, "way": way, "r": r}
						break
		print("WATER breach ", best)
		if not best.is_empty():
			var at: Vector3 = best.lake.at
			var side := Vector3(-best.way.z, 0, best.way.x)
			var mouth: Vector3 = at + best.way * best.r
			var from: Vector3 = mouth + best.way * 45.0 + side * 30.0 + Vector3(0, 18, 0)
			await _snap("breach0", from, mouth, 7.0)
			for r in range(8, int(best.r) + 8, 6): _m.call("deform_box", at + best.way * r + Vector3(0, 3.0, 0), Vector3(5, 6.0, 5))
			for k in 4:
				await _snap("breach%d" % (k + 1), from, mouth, [2.0, 5.0, 8.0, 18.0][k])
				var after: Dictionary = water.call("landmarks", at)
				if k == 0:
					print("WATER breach lake now ", after.lakes.filter(func(l): return l.at.x == at.x and l.at.z == at.z)[0].at.y)
					for r in after.rivers.filter(func(r): return r.open): print("WATER open ", r.at, " ground ", _m.call("ground_height", r.at.x, r.at.z), " speed ", r.speed)
					for r in range(0, int(best.r) + 20, 4): print("WATER trench ", r, " ", at + best.way * r, " ", _m.call("ground_height", at.x + best.way.x * r, at.z + best.way.z * r))
				print("WATER breach settles in ", after.settles_in, " open ", after.rivers.filter(func(r): return r.open).size(), " pools ", after.pools.size())
	if only.has("rewind"): # a hill by the water loses its top, then time goes back; and what a frame costs meanwhile
		var best := {}
		for z in range(-420, 421, 14):
			for x in range(-420, 421, 14):
				var h: float = _m.call("ground_height", x, z)
				var over := 1e9
				for d in [Vector2(40, 0), Vector2(-40, 0), Vector2(0, 40), Vector2(0, -40)]: over = minf(over, h - _m.call("ground_height", x + d.x, z + d.y))
				if over > best.get("over", -1e9): best = {"over": over, "at": Vector3(x, h, z)}
		var at: Vector3 = best.at
		var from := at + Vector3(-62, 6, 78) * float(_arg("far", "1"))
		print("WATER rewind hill ", best)
		_cam.global_position = from
		_cam.look_at(at - Vector3(8, 14, 0))
		await _snap("rewind0", from, at - Vector3(8, 14, 0), 9.0)
		var then: float = _m.call("get_world_time")
		_m.call("deform_blade", at + Vector3(0, -float(_arg("deep", "17")), 0), Vector2(200, 200), Basis(Vector3(0, 0, 1), deg_to_rad(float(_arg("tilt", "16")))), Vector3(-3e8, 0, 0))
		for k in 3: await _snap("rewind%d" % (k + 1), from, at - Vector3(8, 14, 0), [2.2, 2.0, 7.0][k])
		print("WATER rewind past ", _m.call("past_stats"))
		for m in water.find_children("*", "MeshInstance3D", true, false): # what one remembered state of the water weighs
			var bytes := 0
			for k in m.mesh.get_surface_count() if m.mesh else 0:
				for part in m.mesh.surface_get_arrays(k): if part != null: bytes += var_to_bytes(part).size()
			if bytes > 0 and Vector2(m.global_position.x, m.global_position.z).length() < 1.0: print("WATER rewind mesh of a state: ", bytes / 1024, " KB")
		var frames := []
		var last := Time.get_ticks_usec()
		for f in 200:
			await process_frame
			frames.append((Time.get_ticks_usec() - last) / 1000.0)
			last = Time.get_ticks_usec()
		frames.sort()
		print("WATER rewind frames before: median ", frames[100], " p99 ", frames[197], " max ", frames[-1])
		_m.call("rewind_to", at, 30.0, then)
		frames.clear()
		var shot := 4
		var began := Time.get_ticks_msec()
		while _m.call("is_rewinding"):
			_p.global_position = from
			await process_frame
			frames.append((Time.get_ticks_usec() - last) / 1000.0)
			last = Time.get_ticks_usec()
			if _arg("shots", "1") == "1" and shot < 8 and Time.get_ticks_msec() - began > [700, 1500, 2300, 3100][shot - 4]:
				RenderingServer.force_draw(false)
				root.get_texture().get_image().save_png("res://logs/water_rewind%d%s.png" % [shot, _arg("tag", "")])
				shot += 1
				last = Time.get_ticks_usec()
		frames.sort()
		print("WATER rewind took ", Time.get_ticks_msec() - began, " ms, frames ", frames.size(), ": median ", frames[frames.size() / 2], " p99 ", frames[frames.size() * 99 / 100], " max ", frames[-1])
		await _snap("rewind9", from, at - Vector3(8, 14, 0), 4.0)
	if only.has("loud"): # what reaches the ear at 2, 10 and 40 m: peaks of the Ambience bus, dB of full scale
		var bus := AudioServer.get_bus_index("Ambience")
		var rivers: Array = land.rivers.filter(func(r): return not r.frozen)
		rivers.sort_custom(func(a, b): return a.speed < b.speed)
		var falls: Array = land.falls
		falls.sort_custom(func(a, b): return a.drop > b.drop)
		var spots := {"lake": land.lakes[0].at, "calm river": rivers[rivers.size() / 5].at, "quick river": rivers[rivers.size() * 9 / 10].at, "fall": falls[0].at}
		for what in spots:
			var heard := []
			for far in [2.0, 10.0, 40.0]:
				var at: Vector3 = spots[what] + Vector3(0, far, 0)
				_cam.global_position = at
				await _hold(at, 1.5)
				var peak := -99.0
				for f in 120:
					await process_frame
					peak = maxf(peak, AudioServer.get_bus_peak_volume_left_db(bus, 0))
				heard.append(snappedf(peak, 0.1))
			printerr("LOUD ", what, " ", heard)
	if only.has("menu"): # the settings, page by page
		var menu := _p.get_node("SettingsMenu") as CanvasLayer
		menu.call("toggle")
		var pages := menu.find_children("*", "TabContainer", true, false)[0] as TabContainer
		for i in pages.get_tab_count():
			pages.current_tab = i
			for k in 5: await process_frame
			RenderingServer.force_draw(false)
			root.get_texture().get_image().save_png("res://logs/water_menu%d.png" % i)
		menu.call("toggle")
	if only.has("price"): await _price("water", Vector3(194, 30, -398), Vector3(84, 6, -508), func(on): water.visible = on)
	if only.has("price"): await _price("puddles", Vector3(60, 14, 60), Vector3(0, 2, 0), func(on): weather.call("set_flood", 1.0 if on else 0.0))
	for i in _args:
		if i.begins_with("at="):
			var v := i.get_slice("=", 1).split(",")
			await _snap("at", Vector3(float(v[0]), float(v[1]), float(v[2])), Vector3(float(v[3]), float(v[4]), float(v[5])), 8.0)
			var there: Dictionary = water.call("landmarks", Vector3(float(v[3]), float(v[4]), float(v[5])))
			print("WATER at settles in ", there.get("settles_in"), " open ", there.rivers.filter(func(q): return q.open).size(), " pools ", there.pools)
	quit()
