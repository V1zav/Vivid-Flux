extends SceneTree
## Eyes for the ground physics: one event from the blow to rest, in real time, seen from two sides.
##   [SIZE=1600x900] bash tools/play.sh -s res://tests/debris_film.gd -- scene=undermine mat=soil [perf] [world=3716 at=192,174]
## Writes logs/film/<name>/: a_0000.jpg + b_0000.jpg every 0.1 s, frames.csv (every frame), report.json.
## tools/film_sheet.py makes contact sheets of it. "perf": nothing is filmed, frame times are clean.
## mat: natural (what the place is made of), or every kind of ground replaced by soil / rock.
## snow=12: it snows from the 12th second on; still=25: one picture of the window then (with perf too).
## world=: a copy of a real world with its edits (never run it against the player's own save folder).

const SEED := 21 # not a world anybody plays: its edits are wiped
const HILL := Vector2(750, 75) # a green hill that stands on its own
const STEP := 0.1
const VIEW := Vector2i(640, 360)
const SETTLE_WAIT := 1.5
const KINDS := {"soil": 0, "rock": 1, "basalt": 2, "ice": 3, "dust": 5}

var _args := {}
var _hands
var _m: Node
var _p: CharacterBody3D
var _cams: Array[Camera3D] = []
var _view_b: SubViewport
var _dir := ""
var _perf := false
var _state := {}
var _half := 75.0
var _struck_at := -9.0
var _rose := {}
var _pops := []
const GIANT := 5000.0 # tonnes
var _v := {} # body: [where, velocity]
var _giants := {}
var _giant_log := []
var _giant_tick := 0
var _flick := {"shape": 0, "woken": 0, "pops": 0, "worst_pop": 0.0, "jumps": 0}
var _focus := Vector3.ZERO
var _hill := Vector3.ZERO
var _toward := Vector3.RIGHT # from the hill to its steepest side
var _script: Array = []      # [time, Callable, label]
var _shots: Array = []       # [name, Image]
var _csv: PackedStringArray = ["t,ms,bodies,awake,vmax,mass_t,event"]
var _events: Array = []
var _known := {}
var _t := 0.0
var _next_shot := 0.0
var _last := 0
var _quiet := 0.0
var _limit := 12.0
var _dist := 23.0 # of the cameras
var _high := 7.0 # of camera A over the scene
var _running := false
var _strike_end := 0.0
var _report := {}

func _initialize() -> void:
	for a in OS.get_cmdline_user_args():
		var kv := a.split("=", true, 1)
		_args[kv[0]] = kv[1] if kv.size() > 1 else true
	_perf = _args.has("perf")
	_run()

func _run() -> void:
	var name: String = "%s_%s" % [_args.get("scene", "undermine"), _args.get("mat", "natural")]
	if _args.has("world"): name = "w%s_%s" % [_args["world"], name]
	if _perf: name += "_perf"
	_dir = ProjectSettings.globalize_path("res://logs/film/%s/" % name)
	DirAccess.make_dir_recursive_absolute(_dir)
	for f in DirAccess.get_files_at(_dir): DirAccess.remove_absolute(_dir + f)
	if _args.has("world") and OS.get_user_data_dir().ends_with("/Vivid Flux"):
		printerr("FILM refused: this is the player's own save folder")
		quit(2)
		return
	var world := int(_args.get("world", SEED))
	if not _args.has("world"): _wipe()
	elif _args.has("fresh"): _wipe(world)
	var scene: Node = load("res://node_3d.tscn").instantiate()
	_m = scene.get_node("VividTerrainManager")
	_p = scene.get_node("VividPlayer")
	_m.set("seed", world)
	_m.set("verbose_logging", false)
	scene.get_node("VividWeather").set("forced", 0)
	root.add_child(scene)
	current_scene = scene
	DisplayServer.window_set_vsync_mode(DisplayServer.VSYNC_DISABLED)
	Engine.max_fps = 0 if _perf else 60
	for i in 3: await process_frame
	_p.call("set_observer", true)
	Input.mouse_mode = Input.MOUSE_MODE_VISIBLE
	if _args.has("at"):
		var at: PackedStringArray = String(_args["at"]).split(",")
		_hill = Vector3(float(at[0]), 0, float(at[1]))
	elif _args.get("scene", "") in ["peak", "giant"]: _hill = Vector3(1176, 0, -1068) # steep on all sides
	else: _find_hill()
	_materials()
	_hill.y = _ground(_hill.x, _hill.z)
	_find_side()
	_p.global_position = _hill + Vector3(0, 30, 0)
	_p.set_process_input(false)
	_hands = load("res://tests/hands.gd").new(root, _p, func():
		_p.call("set_observer", false)
		_p.find_child("PlayerCamera", true, false).make_current())
	for n in _all(scene):
		if n is CanvasLayer: n.visible = false
	_add_cameras()
	_plan(String(_args.get("scene", "undermine")))
	_aim()
	var wait := Time.get_ticks_msec() + 9000 # colliders of 5 x 5 chunks
	while Time.get_ticks_msec() < wait:
		if not _hands.taken: _p.global_position = _hill + Vector3(0, 30, 0)
		_p.velocity = Vector3.ZERO
		await process_frame
		Engine.max_fps = 0 if _perf else 60 # the settings menu has its own opinion
	_report["hang_before"] = _hanging()
	for b in _bodies(): _known[b.get_instance_id()] = [b.mass, b.global_position]
	_last = Time.get_ticks_usec()
	_running = true

## A big block is always "frozen" for the engine: the game itself moves it.
func _rests(b: RigidBody3D) -> bool:
	return b.freeze and b.freeze_mode == RigidBody3D.FREEZE_MODE_STATIC

## How fast it really goes: from where it was a step ago.
func _speed(b: RigidBody3D) -> Vector3:
	return _v.get(b.get_instance_id(), [Vector3.ZERO, Vector3.ZERO])[1] if b.freeze else b.linear_velocity

func _all(n: Node) -> Array:
	var out := [n]
	for c in n.get_children(): out.append_array(_all(c))
	return out

func _wipe(p_world := SEED) -> void:
	var dir := "user://saves/worlds/world_%d/voxel_deltas/" % p_world
	if not DirAccess.dir_exists_absolute(dir): return
	for f in DirAccess.get_files_at(dir): DirAccess.remove_absolute(dir + f)

func _materials() -> void:
	var mat: String = _args.get("mat", "natural")
	if not KINDS.has(mat): return
	var all: Array = _m.get("ground_materials")
	var one = all[KINDS[mat]]
	for i in all.size(): all[i] = one
	_m.set("ground_materials", all)

func _ground(x: float, z: float) -> float:
	return _m.call("ground_height", x, z)

func _bodies() -> Array:
	return _m.get_children().filter(func(n): return n is RigidBody3D and not n.is_queued_for_deletion())

## The highest point near HILL.
func _find_hill() -> void:
	_hill = Vector3(HILL.x, -1e9, HILL.y)
	for x in range(-14, 15):
		for z in range(-14, 15):
			var y := _ground(HILL.x + x, HILL.y + z)
			if y > _hill.y: _hill = Vector3(HILL.x + x, y, HILL.y + z)

func _find_side() -> void:
	var low := 1e9
	for a in 16:
		var d := Vector3(cos(a * TAU / 16.0), 0, sin(a * TAU / 16.0))
		var y := _ground(_hill.x + d.x * 16.0, _hill.z + d.z * 16.0)
		if y < low:
			low = y
			_toward = d

func _add_cameras() -> void:
	_view_b = SubViewport.new()
	_view_b.size = VIEW
	_view_b.render_target_update_mode = SubViewport.UPDATE_DISABLED if _perf else SubViewport.UPDATE_ALWAYS
	root.add_child(_view_b)
	_view_b.world_3d = root.world_3d
	for i in 2:
		var c := Camera3D.new()
		c.fov = 60.0
		c.far = 900.0
		(root if i == 0 else _view_b).add_child(c)
		c.make_current()
		_cams.append(c)

func _aim() -> void:
	_dist = float(_args.get("dist", _dist)) # dist= high=: a scene looked at from further away
	_high = float(_args.get("high", _high))
	var side := _toward.cross(Vector3.UP)
	# A: across the scene from above. B: near and low, from the other hand of the slope.
	var dirs := [_toward * 0.92 + side * 0.4, _toward * 0.75 - side * 0.66]
	for i in 2:
		var at: Vector3 = _focus + dirs[i].normalized() * _dist * (1.0 if i == 0 else 0.72)
		at.y = maxf(_focus.y + (_high if i == 0 else 2.0), _ground(at.x, at.z) + 2.0)
		_cams[i].global_position = at
		_cams[i].look_at(_focus)

# ===== WHAT THE PLAYER DOES =====

func _do(at: float, what: Callable, label: String) -> void:
	_script.append([at, what, label])
	_strike_end = maxf(_strike_end, at)

func _ball(at: float, where: Vector3, r: float) -> void:
	_do(at, func(): _m.call("deform_sphere", where, r), "ball r=%.1f" % r)

func _box(at: float, where: Vector3, half: Vector3, basis := Basis()) -> void:
	_do(at, func(): _m.call("deform_box", where, half, basis), "box")

func _blade(at: float, where: Vector3, half: Vector2, basis: Basis, momentum := Vector3.ZERO) -> void:
	_do(at, func(): _m.call("deform_blade", where, half, basis, momentum), "blade")

func _on(d: float, across := 0.0, up := 0.0) -> Vector3: # a point of the surface, d metres down the side
	var p := _hill + _toward * d + _toward.cross(Vector3.UP) * across
	p.y = _ground(p.x, p.z) + up
	return p

func _plan(what: String) -> void:
	var side := _toward.cross(Vector3.UP)
	var face := Basis(side, Vector3.UP, side.cross(Vector3.UP)) # x across, z along the slope
	_focus = _on(8.0)
	match what:
		"undermine": # digs into the foot of the hill, wider and deeper
			_focus = _on(7.0)
			var foot := _on(14.0, 0, 1.0)
			for i in 10: _ball(0.3 + i * 0.45, foot - _toward * (2.0 + 2.2 * floorf(i / 3.0)) + side * (float(i % 3) - 1.0) * 5.0, 4.0)
		"shelf": # the ground is taken from under the edge; a plate 2 m thick, 9 m long is left
			var edge := _on(9.0)
			_focus = edge + Vector3(0, 1, 0)
			_box(0.3, _on(13.5, 0, 0) + Vector3(0, 4, 0), Vector3(9, 12, 3), face)
			_box(0.9, edge - _toward * 4.0 + Vector3(0, -4.5, 0), Vector3(8, 2.5, 6), face)
			_ball(3.5, _on(7.0, 0, 0.5), 2.0)
			_limit = 14.0
		"arch": # a tunnel across the top, then blows on its back
			var y := _hill.y - 6.5
			_focus = Vector3(_hill.x, y + 2.0, _hill.z)
			for i in 9: _ball(0.3 + i * 0.25, Vector3(_hill.x, y, _hill.z) + _toward * (float(i) - 4.0) * 3.5, 4.2)
			_ball(4.0, _hill + Vector3(0, 0.5, 0), 2.5)
			_ball(4.6, _hill + side * 3.0 + Vector3(0, -0.5, 0), 2.5)
			_limit = 14.0
		"peak": # the top of a mountain, along a slanted cut that comes out on every side
			_toward = Vector3.RIGHT
			_focus = _hill - Vector3(0, 14, 0) + _toward * 20.0
			_dist = 110.0
			_high = 30.0
			_blade(0.3, _hill - Vector3(0, 15, 0), Vector2(75, 75), Basis(Vector3(0, 0, 1), deg_to_rad(-24.0)), _toward * 3e8)
			_limit = 20.0
		"giant": # one blow through a whole mountain, hundreds of metres
			_toward = Vector3.RIGHT
			var r := float(_args.get("r", 250.0))
			_focus = _hill - Vector3(0, 40, 0) + _toward * 20.0
			_dist = 230.0
			_high = 70.0
			_blade(0.3, _hill - Vector3(0, float(_args.get("deep", 45.0)), 0), Vector2(r, r), Basis(Vector3(0, 0, 1), deg_to_rad(float(_args.get("tilt", -20.0)))), _toward * 3e9)
			_limit = 22.0
		"crack": # a blade straight down into solid ground, away from the viewer
			_focus = _on(38.0)
			_dist = 34.0
			_high = 24.0
			_blade(0.3, _on(38.0), Vector2(45, 40), Basis(side, _toward, side.cross(_toward)), side * 2e7)
			_limit = 9.0
		"topflat": # the wide level cut (N)
			_focus = _hill - Vector3(0, 3, 0)
			_blade(0.3, _hill - Vector3(0, 6, 0), Vector2(75, 75), Basis(), side * 3e8)
		"sheets": # level cuts one under another: slices two metres thick, pushed off sideways
			_focus = _hill - Vector3(0, 6, 0) + side * 8.0
			_dist = 60.0
			_high = 22.0
			for i in 3: _blade(0.3 + i * 2.5, _hill - Vector3(0, 5.0 + 2.0 * i, 0), Vector2(75, 75), Basis(), side * 1.5e7)
			_limit = 14.0
		"rapid": # what a player with a beam does: rows of three, twice a second
			for i in 8:
				var d := 13.0 - 1.4 * i
				for k in 3: _ball(0.3 + i * 0.35, _on(d, (float(k) - 1.0) * 2.4 + 5.0 * sin(i * 1.7), 0.0), 3.0)
			_limit = 14.0
		"piece": # a block is cut free, comes to rest, then is hit three times
			var c := _on(10.0)
			_focus = c + Vector3(0, 1.5, 0)
			var low := c.y - 1.0
			for s in [-1.0, 1.0]: _blade(0.3, c + side * s * 6.0 - _toward * 3.0, Vector2(12, 8), Basis(Vector3.UP, side, _toward))
			_blade(0.3, c - _toward * 8.0, Vector2(7, 14), Basis(side, _toward, Vector3.UP))
			_blade(0.3, Vector3(c.x, low, c.z) - _toward * 3.0, Vector2(8, 9), Basis(side, deg_to_rad(-20.0)) * face)
			_do(5.0, func(): _hit_biggest(3.0), "hit the piece")
			_do(7.0, func(): _hit_biggest(3.0), "hit the piece")
			_do(9.0, func(): _hit_biggest(3.0), "hit the piece")
			_limit = 17.0
		"digdown": # straight down between the feet, ten times: walls of a pit
			_focus = _on(4.0)
			_high = 17.0
			for i in 10: _ball(0.3 + i * 0.35, _on(4.0) - Vector3(0, 1.7 * i, 0), 4.0)
		"hitbig": # a hilltop is cut off, then the beam works on what fell: rows of three
			_focus = _hill - Vector3(0, 3, 0)
			_blade(0.3, _hill - Vector3(0, 6, 0), Vector2(75, 75), Basis())
			for i in 6:
				for k in 3: _ball(4.0 + i * 0.7, _on(6.0 - 2.5 * i, (float(k) - 1.0) * 2.8, -1.0), 3.0)
			_limit = 16.0
		"session": # what the author did: three great cuts through one mountain, then blows on what lies. at=-10,130 world=3716
			var cut := func(at: float, p: Vector3, fwd: Vector3, slant: float) -> void:
				var right := fwd.cross(Vector3.UP).normalized().rotated(fwd, deg_to_rad(slant))
				_blade(at, p + fwd * (_half - 25.0), Vector2(_half, _half), Basis(right, right.cross(fwd), -fwd), fwd * 3e8)
			_toward = Vector3(0, 0, -1)
			_half = float(_args.get("r", 75.0))
			_focus = Vector3(0, 45, 130)
			_dist = 130.0
			_high = 45.0
			cut.call(0.3, Vector3(26.3, 9.6, 90.8), Vector3(0.5, 0, 0.87).normalized(), 0.0)
			cut.call(3.0, Vector3(-4, 38.8, 109), Vector3(-0.1, 0, 0.995).normalized(), 0.0)
			cut.call(5.0, Vector3(8.4, 53.2, 112), Vector3(-0.43, 0, 0.9).normalized(), 24.0)
			cut.call(8.0, Vector3(-38.5, 44.3, 110), Vector3(-0.24, 0, 0.97).normalized(), 24.0)
			var x := [-40.0, -39.0, -21.0, 5.5, 26.0, 42.5, -10.0, -15.0, 15.0, -30.0]
			for i in x.size():
				_do(11.0 + i * 1.6, _strike_down.bind(x[i]), "row at x=%d" % x[i])
			_limit = float(_args.get("seconds", 34.0))
		"slabs": # the author's worst minute: three wide cuts under one hill, it comes down in slabs. world=3716 fresh at=0,120
			_toward = Vector3(1, 0, 0)
			_half = 75.0
			_focus = Vector3(5, 25, 120)
			_dist = 120.0
			_high = 45.0
			var fell := func(at: float, p: Vector3, fwd: Vector3, slant: float) -> void:
				var right := fwd.cross(Vector3.UP).normalized().rotated(fwd, deg_to_rad(slant))
				_blade(at, p + fwd * (_half - 25.0), Vector2(_half, _half), Basis(right, right.cross(fwd), -fwd), fwd * 3e8)
			fell.call(0.3, Vector3(47.9, 7.0, 121.9), Vector3(-1, 0, 0.05).normalized(), 0.0)
			fell.call(2.7, Vector3(49.1, 7.3, 116.9), Vector3(-1, 0, 0.1).normalized(), 0.0)
			fell.call(3.8, Vector3(46.0, 7.2, 114.9), Vector3(-1, 0, 0.1).normalized(), 24.0)
			_limit = float(_args.get("seconds", 45.0))
		"edge": # a hilltop is cut off, then all the ground under it but a ridge 4 m wide, off its middle
			_focus = _hill - Vector3(0, 10, 0)
			_dist = 70.0
			_blade(0.3, _hill - Vector3(0, 12, 0), Vector2(75, 75), Basis())
			for s in [-1.0, 1.0]: _box(2.5, _hill + Vector3(5.0 + s * 42.0, -14.3, 0), Vector3(40, 2, 60))
			_limit = 14.0
		"look": # nothing happens: what the place looks like
			_focus = _hill
			_limit = float(_args.get("seconds", 2.0))
			_strike_end = _limit
		_: printerr("FILM unknown scene ", what)
	if _args.has("snow"): _do(float(_args["snow"]), func():
		current_scene.get_node("VividWeather").set("forced", 2)
		current_scene.get_node("VividWeather").call("set_snow_cover", 1.0), "snow")
	if _args.has("still"): _do(float(_args["still"]), func(): root.get_texture().get_image().save_png(_dir + "still.png"), "still")
	_script.sort_custom(func(a, b): return a[0] < b[0])

func _strike_down(x: float) -> void: # a row of three into the flank of whatever is there, seen from the south
	for k in 3:
		var from := Vector3(x + (k - 1) * 2.8, 47.0, 40.0)
		var hit := root.world_3d.direct_space_state.intersect_ray(PhysicsRayQueryParameters3D.create(from, from + Vector3(0, 0, 160), 32 | 2))
		if hit: _m.call("deform_sphere", hit["position"], 3.0)

func _hit_biggest(r: float) -> void:
	var best: RigidBody3D = null
	for b in _bodies(): if best == null or b.mass > best.mass: best = b
	if best == null:
		_events.append([_t, "no piece to hit"])
		return
	# where a ray from the camera meets it
	var q := PhysicsRayQueryParameters3D.create(_cams[0].global_position, best.global_position, 32)
	var hit := root.world_3d.direct_space_state.intersect_ray(q)
	_m.call("deform_sphere", hit["position"] if hit else best.global_position, r)

# ===== WHAT IS SEEN AND MEASURED =====

## Solid spans of the columns around the focus, by rays on the real colliders; what of them hangs.
func _hanging() -> Dictionary:
	var space := root.world_3d.direct_space_state
	var n := 27
	var cols := {}
	var ox := floori(_focus.x)
	var oz := floori(_focus.z)
	for x in range(-n, n + 1):
		for z in range(-n, n + 1):
			var spans := []
			var y := _focus.y + 60.0
			var top := INF
			while y > _focus.y - 60.0 and spans.size() < 12:
				var q := PhysicsRayQueryParameters3D.create(Vector3(ox + x + 0.5, y, oz + z + 0.5), Vector3(ox + x + 0.5, _focus.y - 60.0, oz + z + 0.5), 2)
				q.hit_back_faces = true
				var hit := space.intersect_ray(q)
				if hit.is_empty(): break
				if top == INF: top = hit["position"].y
				else:
					spans.append([hit["position"].y, top])
					top = INF
				y = hit["position"].y - 0.02
			if top != INF: spans.append([-INF, top])
			cols[Vector2i(x, z)] = spans
	# distance from ground that stands on bedrock, through touching spans
	var reach := {}
	var open := []
	for c in cols:
		for k in cols[c].size():
			if cols[c][k][0] == -INF:
				reach[[c, k]] = 0
				open.append([c, k])
	var i := 0
	while i < open.size():
		var cur = open[i]
		i += 1
		var a = cols[cur[0]][cur[1]]
		for d in [Vector2i(1, 0), Vector2i(-1, 0), Vector2i(0, 1), Vector2i(0, -1)]:
			var c: Vector2i = cur[0] + d
			if not cols.has(c): continue
			for k in cols[c].size():
				if reach.has([c, k]) or cols[c][k][0] > a[1] or cols[c][k][1] < a[0]: continue
				reach[[c, k]] = reach[cur] + 1
				open.append([c, k])
	var out := {"floating_m3": 0.0, "hanging_m3": 0.0, "reach_m": 0, "thin_reach_m": 0, "thin_m3": 0.0, "volume_m3": 0.0}
	for c in cols:
		for k in cols[c].size():
			var s = cols[c][k]
			out["volume_m3"] += s[1] - maxf(s[0], _focus.y - 40.0)
			if s[0] == -INF: continue
			var thick: float = s[1] - s[0]
			if not reach.has([c, k]):
				if absi(c.x) < n and absi(c.y) < n: out["floating_m3"] += thick
				continue
			out["hanging_m3"] += thick
			var far: int = reach[[c, k]]
			out["reach_m"] = maxi(out["reach_m"], far)
			if thick < 3.0 and far >= 3:
				out["thin_reach_m"] = maxi(out["thin_reach_m"], far)
				out["thin_m3"] += thick
	for k in out: if out[k] is float: out[k] = snappedf(out[k], 0.1)
	return out

func _drawn(b: RigidBody3D) -> Vector3: # where the player sees it
	for c in b.get_children(): if c is MeshInstance3D: return c.global_position
	return b.global_position

## The heaviest mover around a body that was thrown: tonnes and m/s.
func _beside(b: RigidBody3D) -> String:
	var said := "nothing moves beside it"
	var most := 0.0
	for o in _bodies():
		if o == b or not o.visible or _rests(o) or o.mass <= most: continue
		var gap: float = o.global_position.distance_to(b.global_position) - pow(o.mass / 2600.0, 0.333) - pow(b.mass / 2600.0, 0.333)
		if gap > 4.0: continue
		most = o.mass
		said = "beside %d t at %.1f m/s" % [o.mass / 1000.0, _speed(o).length()]
	return said

## Every physics step: a body that gains energy while nobody strikes it has been shot out of another
## body ("pop"); one that changes its shape or is let loose again and again flickers.
func _physics_process(delta: float) -> bool:
	if not _running or _perf: return false # it costs milliseconds itself
	for b in _bodies():
		var at: Array = _v.get(b.get_instance_id(), [b.global_position, Vector3.ZERO])
		if b.visible: _v[b.get_instance_id()] = [b.global_position, (b.global_position - at[0]) / delta]
	_trace_giants()
	var g := 14.7
	for b in _bodies():
		var id: int = b.get_instance_id()
		var on := 0
		for o in b.get_shape_owners(): on = on * 31 + int(not b.is_shape_owner_disabled(o)) + 1
		var e: float = 0.5 * _speed(b).length_squared() + g * b.global_position.y
		var was: Array = _state.get(id, [])
		if not b.visible or not b.can_process():
			_state.erase(id) # shards made ready, not in play yet
			continue
		if not was.is_empty():
			if was[1] != on: _flick["shape"] += 1
			if was[2] and not _rests(b): _flick["woken"] += 1
			if not was[2] and not _rests(b) and _t - was[3] > 0.25:
				var rise: float = _speed(b).y - was[4]
				if _rose.has(id) and _speed(b).y - _rose[id] > 0.7: # it lasted: the game did not hold it back
					rise = _speed(b).y - _rose[id]
					_flick["pops"] += 1
					_flick["worst_pop"] = maxf(_flick["worst_pop"], rise)
					if _pops.size() < 40: _pops.append([snappedf(_t, 0.01), roundf(b.mass / 1000.0), snappedf(rise, 0.1), b.global_position.round(), _beside(b)])
			if _speed(b).length() > 60.0 and was[6] <= 60.0:
				_flick["fast"] = _flick.get("fast", 0) + 1
				_pops.append([snappedf(_t, 0.01), roundf(b.mass / 1000.0), "from %.0f to %.0f m/s" % [was[6], _speed(b).length()], b.global_position.round(), _beside(b)])
			_rose.erase(id)
			if not _rests(b) and _t - was[3] > 0.25 and e - was[0] > 3.0 and _speed(b).y - was[4] > 1.0 and _t - _struck_at > 0.3: _rose[id] = was[4]
			var moved: float = _drawn(b).distance_to(was[5])
			if moved > maxf(1.0, 3.0 * delta * maxf(_speed(b).length(), was[6])):
				_flick["jumps"] += 1
				if _pops.size() < 40: _pops.append([snappedf(_t, 0.01), roundf(b.mass / 1000.0), "jump %.1f m at %.1f m/s" % [moved, _speed(b).length()], b.global_position.round()])
		_state[id] = [e, on, _rests(b), was[3] if not was.is_empty() and was[2] == _rests(b) else _t, _speed(b).y, _drawn(b), _speed(b).length()]
	return false

## Every tenth of a second: where each block of over GIANT tonnes is, how it moves and what touches it.
func _trace_giants() -> void:
	_giant_tick += 1
	for b in _bodies():
		if not b.visible or b.mass < GIANT * 1000.0: continue
		b.max_contacts_reported = 64
		if _giant_tick % 6 != 0: continue
		var s := PhysicsServer3D.body_get_direct_state(b.get_rid())
		var touch := {}
		if s and not _rests(b):
			for i in s.get_contact_count():
				var o = s.get_contact_collider_object(i)
				var who: String = "%dt%s" % [o.mass / 1000.0, "" if _rests(o) else "~"] if o is RigidBody3D else "land"
				var n: Vector3 = s.get_contact_local_normal(i)
				var had: Array = touch.get(who, [0, 0.0, 0.0])
				touch[who] = [had[0] + 1, maxf(had[1], n.y), had[2] + s.get_contact_impulse(i).length() / b.mass]
		var said := ""
		for w in touch: said += " %s:%d,ny%.2f,dv%.2f" % [w, touch[w][0], touch[w][1], touch[w][2]]
		if not _giants.has(b.get_instance_id()): _giants[b.get_instance_id()] = [b.global_position, b.global_basis]
		var first: Array = _giants[b.get_instance_id()]
		var gone: Vector3 = b.global_position - first[0]
		var tilt: float = rad_to_deg((b.global_basis * first[1].inverse()).get_rotation_quaternion().get_angle())
		_giant_log.append("%.2f id%d %dt %s moved(%.2f %.2f %.2f) tilt %.2f v(%.2f %.2f %.2f) w %.3f |%s" % [_t, b.get_instance_id() % 100000, b.mass / 1000.0,
			"rest" if _rests(b) else "move", gone.x, gone.y, gone.z, tilt, _speed(b).x, _speed(b).y, _speed(b).z, b.angular_velocity.length(), said])

func _process(_delta: float) -> bool:
	if not _running: return false
	var now := Time.get_ticks_usec()
	var ms := (now - _last) / 1000.0
	_last = now
	_t += ms / 1000.0
	var label := ""
	while not _script.is_empty() and _script[0][0] <= _t:
		var step: Array = _script.pop_front()
		_struck_at = _t; step[1].call()
		label = step[2]
		_events.append([snappedf(_t, 0.001), step[2]])
	var awake := 0
	var fastest := 0.0
	var mass := 0.0
	var here := {}
	for b in _bodies():
		here[b.get_instance_id()] = [b.mass, b.global_position]
		mass += b.mass / 1000.0
		if not _rests(b) and not b.sleeping: awake += 1
		if not _rests(b): fastest = maxf(fastest, _speed(b).length())
	for id in here: if not _known.has(id): _events.append([snappedf(_t, 0.001), "born %.0f t" % (here[id][0] / 1000.0)])
	for id in _known: if not here.has(id): _events.append([snappedf(_t, 0.001), "gone %.0f t at %s" % [_known[id][0] / 1000.0, _known[id][1].round()]])
	_known = here
	_csv.append("%.4f,%.2f,%d,%d,%.2f,%.1f,%s" % [_t, ms, here.size(), awake, fastest, mass, label])
	if not _perf and _t >= _next_shot:
		_next_shot += STEP
		_shots.append([_t, root.get_texture().get_image(), _view_b.get_texture().get_image()])
	_quiet = _quiet + ms / 1000.0 if awake == 0 and _t > _strike_end + 1.0 else 0.0
	if _t > _limit or _quiet > SETTLE_WAIT:
		_running = false
		_finish(mass)
	return false

func _finish(mass: float) -> void:
	_report["hang_after"] = _hanging()
	_report["seconds"] = _t
	_report["flicker"] = _flick
	_report["pops"] = _pops
	print("FILM flicker ", _flick)
	_report["mass_left_t"] = mass
	_report["events"] = _events
	var ms := []
	for i in range(1, _csv.size()): ms.append(float(_csv[i].split(",")[1]))
	ms.remove_at(0)
	ms.sort()
	_report["frame"] = {"avg": snappedf(ms.reduce(func(a, b): return a + b) / ms.size(), 0.01), "p99": ms[int(ms.size() * 0.99)], "max": ms[-1],
		"over10": ms.filter(func(v): return v > 10.0).size(), "over33": ms.filter(func(v): return v > 33.0).size(), "n": ms.size()}
	FileAccess.open(_dir + "giants.txt", FileAccess.WRITE).store_string("\n".join(_giant_log))
	FileAccess.open(_dir + "frames.csv", FileAccess.WRITE).store_string("\n".join(_csv))
	FileAccess.open(_dir + "report.json", FileAccess.WRITE).store_string(JSON.stringify(_report, "  "))
	for i in _shots.size():
		for k in 2:
			var img: Image = _shots[i][k + 1]
			if img.get_width() > VIEW.x: img.resize(VIEW.x, VIEW.y, Image.INTERPOLATE_BILINEAR)
			img.convert(Image.FORMAT_RGB8)
			img.save_jpg(_dir + "%s_%06d.jpg" % ["ab"[k], int(_shots[i][0] * 1000.0)], 0.88)
	if _args.has("probe"): # probe=0.68,0.1: what is under this point of the first camera's picture
		var p: PackedStringArray = _args["probe"].split(",")
		var on := Vector2(float(p[0]), float(p[1])) * Vector2(root.size)
		var from := _cams[0].project_ray_origin(on)
		var hit := root.world_3d.direct_space_state.intersect_ray(PhysicsRayQueryParameters3D.create(from, from + _cams[0].project_ray_normal(on) * 400.0))
		var what: Object = hit.get("collider")
		print("FILM probe ", hit.get("position"), " ", what, " from ", from)
		if what is RigidBody3D:
			var look: MeshInstance3D = what.get_children().filter(func(c): return c is MeshInstance3D)[0]
			print("FILM probe %.0f t at %s box %s frozen %s asleep %s" % [what.mass / 1000.0, what.global_position, look.get_aabb().size, what.freeze, what.sleeping])
	print("FILM %s hang %s -> %s frame %s" % [_dir.get_base_dir().get_file(), _report["hang_before"], _report["hang_after"], _report["frame"]])
	if not _args.has("world"): _wipe()
	quit()
