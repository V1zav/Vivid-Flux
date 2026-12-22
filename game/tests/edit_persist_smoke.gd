extends SceneTree
## Headless smoke test for terrain edits (EDIT-REV / WORKER-ID / EDIT-PERSIST).
##
## Run twice from the game/ folder:
##   Godot_console.exe --headless --path . -s res://tests/edit_persist_smoke.gd -- carve
##   Godot_console.exe --headless --path . -s res://tests/edit_persist_smoke.gd -- verify
##   Godot_console.exe --headless --path . -s res://tests/edit_persist_smoke.gd -- cleanup
##
## carve:  loads the main scene on a throwaway seed, waits for terrain, fires several brushes in
##         consecutive frames (so later hits land while earlier remeshes are still in flight),
##         then quits. Shutdown must save the cuts.
## verify: reloads the same seed; the cut chunks must report "[EDIT-PERSIST] restored".
## cleanup: deletes the throwaway world folder (no scene is loaded, so nothing re-creates it).
## teleport: terrain regression check (CLAUDE.md §2): jumps the player 300 units back and forth
##          every 60 frames, carving right before each hop, so carved chunks are evicted with
##          meshing workers in flight (must save) and re-streamed on the way back (must restore).
##          Pass = clean exit (no signal 11, no hang) and no [E] lines in the log.
## walk:    F1 baseline route. Moves the player along +X at WALK_SPEED for WALK_SECONDS (crosses
##          ~10 chunk borders), no carving. Read the [PERF] / [SLOW-STREAM] lines.
## quitfar: HM-WORKER regression. Jumps far outside the pregenerated area (every visible chunk
##          needs a worker-computed heightmap) and quits QUIT_DELAY frames later (third
##          argument, default 2) while those tasks are still running. Pass = clean exit.
## farcarve: carves a sphere 3 chunks from the player and checks the chunk's VISIBLE mesh
##          (voxel layer or heightmap) has its lowest vertex near the crater floor. Third arg
##          "hm" lowers depth_aware_distance so that chunk renders as HEIGHTMAP_ONLY. Fourth arg
##          "reload": no carve, the crater must come back from the saved edits.
## shot:    rendered only. Lifts the camera above the player, looks out across the LOD
##          bands and saves logs/shot.png (visual check for cracks). Third arg: camera height.
## elements: the player's element list comes from data (5 spectrum .tres); casts one beam per
##          element so the VFX reads colour/form from each. Fails on a missing/misnamed element.
## A second argument "quiet" turns verbose terrain logging off — use it for any timing run,
## per-chunk log lines cost real main-thread time.
## Results go to logs/vividflux.log (grep EDIT-PERSIST / SMOKE). Exit code 0 = ran to the end.

const TEST_SEED := 424242
const WARMUP_FRAMES := 240
const SETTLE_FRAMES := 120
const WALK_SPEED := 12.0
const WALK_SECONDS := 25.0

var _mode := "carve"
var _frame := 0
var _manager: Node = null
var _player: Node3D = null
var _brushes_left := 0
var _walk_time := 0.0
var _floor_before := INF
var _probe := Vector3.ZERO  # first brush centre; the floor is probed here before and after

# Terrain-layer (2) ray straight down at (x, z).
func _floor_hit(x: float, z: float) -> Dictionary:
	var space := root.get_world_3d().direct_space_state
	var q := PhysicsRayQueryParameters3D.create(Vector3(x, 200.0, z), Vector3(x, -200.0, z), 2)
	if _player:
		q.exclude = [(_player as CollisionObject3D).get_rid()]
	return space.intersect_ray(q)

func _floor_y(x: float, z: float) -> float:
	var hit := _floor_hit(x, z)
	return hit.position.y if hit else NAN

func _initialize() -> void:
	var args := OS.get_cmdline_user_args()
	if args.size() > 0:
		_mode = args[0]
	if _mode == "cleanup":
		var removed := _remove_tree("user://saves/worlds/world_%d" % TEST_SEED)
		print("SMOKE cleanup: removed %d file(s)" % removed)
		quit(0)
		return
	var main_path: String = ProjectSettings.get_setting("application/run/main_scene")
	var scene: Node = load(main_path).instantiate()
	_manager = _find_by_class(scene, "VividTerrainManager")
	if _manager == null:
		push_error("SMOKE: no VividTerrainManager in main scene")
		quit(2)
		return
	_manager.set("seed", TEST_SEED)
	_manager.set("verbose_logging", not args.has("quiet"))
	root.add_child(scene)
	if _mode == "burn":
		current_scene = scene # the player looks the terrain manager up through it, as in the game
	_player = _find_by_class(scene, "VividPlayer") as Node3D

func _process(delta: float) -> bool:
	_frame += 1
	if _mode == "carve":
		if _frame == WARMUP_FRAMES:
			_brushes_left = 4
			_probe = _player.global_position + Vector3(0.0, -1.0, 0.0)
			_floor_before = _floor_y(_probe.x, _probe.z)
		if _brushes_left > 0:
			var at := _player.global_position if _player else Vector3.ZERO
			at += Vector3(1.5 * (4 - _brushes_left), -1.0, 0.0)
			_manager.call("deform_sphere", at, 3.0)
			_brushes_left -= 1
		if _frame == WARMUP_FRAMES + SETTLE_FRAMES:
			# Collider must follow the cut: the floor under the first brush is now lower.
			# Sphere r=3 centred at _probe: the floor straight below the centre must end up near
			# _probe.y - 3 (allow 1 unit for Surface Nets placement), and lower than before.
			var after := _floor_y(_probe.x, _probe.z)
			var expect := _probe.y - 3.0
			var ok := not is_nan(after) and absf(after - expect) < 1.0 and (is_nan(_floor_before) or after < _floor_before)
			print("SMOKE colcheck %s floor %.2f -> %.2f (expected ~%.2f)" % ["PASS" if ok else "FAIL", _floor_before, after, expect])
			if not ok:
				var hit := _floor_hit(_probe.x, _probe.z)
				if hit:
					print("SMOKE colcheck hit %s shape=%d" % [hit.collider, hit.shape])
			quit(0 if ok else 3)
	elif _mode == "teleport":
		# 60-frame dwell: let chunks stream in, carve a burst, carve once more on the very frame
		# before the hop (that remesh is still in flight when its chunk is evicted), then hop.
		var t := _frame - WARMUP_FRAMES
		if t >= 0 and _player:
			var phase := t % 60
			if (phase >= 40 and phase <= 43) or phase == 59:
				_manager.call("deform_sphere", _player.global_position + Vector3(phase - 41, -1, 0), 2.5)
			if phase == 59:
				var hop := 300.0 if (t / 60) % 2 == 0 else -300.0
				_player.global_position += Vector3(hop, 0.0, hop * 0.5)
		if t == 600:
			quit(0)
	elif _mode == "quitfar":
		var delay := int(args_get(2, "2"))
		if _frame == WARMUP_FRAMES and _player:
			_player.global_position = Vector3(5000.0, 60.0, 5000.0)
		if _frame == WARMUP_FRAMES + 1 + delay:
			quit(0)
	elif _mode == "farcarve":
		if _frame == 2 and args_get(2, "") == "hm":
			_manager.set("depth_aware_distance", 1.5)
		var cs: int = _manager.get("chunk_size")
		if _frame == WARMUP_FRAMES and _player:
			var x := _player.global_position.x + 3.5 * cs
			var z := _player.global_position.z + 0.5 * cs # chunk centre: border skirts hang below the crater
			var biome = _manager.call("get_biome_data")
			var h := float(biome.call("get_terrain_info", x, z)["height"])
			_probe = Vector3(x, h, z)
			if args_get(3, "") != "reload":  # reload: only check the crater restored from disk
				_manager.call("deform_sphere", _probe, 5.0)
		if _frame == WARMUP_FRAMES + SETTLE_FRAMES:
			var low := _lowest_visible_vertex(_probe, 1.5)
			var expect := _probe.y - 5.0
			var ok := not is_nan(low) and absf(low - expect) < 1.5
			print("SMOKE farcarve %s lowest %.2f (surface %.2f, expected ~%.2f)" % ["PASS" if ok else "FAIL", low, _probe.y, expect])
			quit(0 if ok else 3)
	elif _mode == "shot":
		if _frame >= WARMUP_FRAMES + SETTLE_FRAMES:  # every frame: the player rig re-poses it
			var cam := get_root().get_viewport().get_camera_3d()
			if cam and _player:
				var hgt := float(args_get(2, "30"))
				var from := _player.global_position + Vector3(0, hgt, 0)
				cam.global_position = from
				cam.look_at(_player.global_position + Vector3(float(args_get(3, "90")), 0, float(args_get(4, "40"))), Vector3.UP)
		if _frame == WARMUP_FRAMES + SETTLE_FRAMES + 30:
			var img := get_root().get_viewport().get_texture().get_image()
			img.save_png("res://logs/shot.png")
			print("SMOKE shot saved")
			quit(0)
	elif _mode == "elements":
		if _frame >= WARMUP_FRAMES and _frame < WARMUP_FRAMES + 5 * 20 and _player and (_frame - WARMUP_FRAMES) % 20 == 0:
			var i := (_frame - WARMUP_FRAMES) / 20
			_player.set("cast_element", i)
			_player.call("cast_magic")
		if _frame == WARMUP_FRAMES + 5 * 20 + 10:
			var names := []
			for e in _player.get("elements"):
				names.append(e.element_name)
			var ok: bool = names == ["Light", "Inferno", "Tide", "Squall", "Monolith"] \
				and _player.call("get_element_data", 6).element_name == "Inferno"
			print("SMOKE elements %s %s" % ["PASS" if ok else "FAIL", str(names)])
			quit(0 if ok else 3)
	elif _mode == "burn":
		# Burn-through filter: a beam into the ground must carve it (mesh and collider follow).
		if _frame == WARMUP_FRAMES and _player:
			_player.set("equipped_filters", [load("res://resources/filters/3_burn.tres")])
			var cam := _player.get_node("PlayerCamera") as Camera3D
			cam.look_at(cam.global_position + Vector3(0, -1, -1), Vector3.UP)
			_player.connect("magic_beam", func(_from, to, _e, _s, impact): _probe = to if impact else Vector3.ZERO)
			_player.call("cast_magic")
			_floor_before = _floor_y(_probe.x, _probe.z)
		if _frame == WARMUP_FRAMES + SETTLE_FRAMES:
			var after := _floor_y(_probe.x, _probe.z)
			var ok := _probe != Vector3.ZERO and absf(after - (_probe.y - 2.5)) < 1.0
			print("SMOKE burn %s floor %.2f -> %.2f" % ["PASS" if ok else "FAIL", _floor_before, after])
			quit(0 if ok else 3)
	elif _mode == "walk":
		if _frame >= WARMUP_FRAMES and _player:
			_walk_time += delta
			# Ride the surface: set XZ and put the feet on the analytic height, so the run is
			# the same every time regardless of colliders (this is a streaming route, not a
			# physics test).
			var p := _player.global_position + Vector3(WALK_SPEED * delta, 0.0, 0.0)
			var biome = _manager.call("get_biome_data")
			if biome:
				p.y = float(biome.call("get_terrain_info", p.x, p.z)["height"]) + 1.0
			_player.global_position = p
			_player.set("velocity", Vector3.ZERO)
			if _frame % 600 == 0:
				print("SMOKE walk t=%.1f pos=%s" % [_walk_time, p])
			if _walk_time >= WALK_SECONDS:
				# A collider must exist under the player at the end of the route.
				var f := _floor_y(p.x, p.z)
				var ok := not is_nan(f) and absf(f - (p.y - 1.0)) < 3.0
				print("SMOKE walk floor %s %.2f (surface %.2f)" % ["PASS" if ok else "FAIL", f, p.y - 1.0])
				quit(0 if ok else 3)
	elif _frame == WARMUP_FRAMES:
		quit(0)
	return false

# Lowest vertex Y, within p_radius (XZ) of p_at, over every VISIBLE MeshInstance3D under the
# terrain manager (heightmap meshes and voxel layers alike).
func _lowest_visible_vertex(p_at: Vector3, p_radius: float) -> float:
	var low := INF
	var stack: Array[Node] = [_manager]
	while not stack.is_empty():
		var n: Node = stack.pop_back()
		stack.append_array(n.get_children())
		var mi := n as MeshInstance3D
		if mi == null or mi.mesh == null or not mi.is_visible_in_tree():
			continue
		var xf := mi.global_transform
		if mi.name == "FarTerrain": continue # its tiles under loaded chunks are hidden in the shader
		for si in mi.mesh.get_surface_count():
			var verts: PackedVector3Array = mi.mesh.surface_get_arrays(si)[Mesh.ARRAY_VERTEX]
			for v in verts:
				var w := xf * v
				if Vector2(w.x - p_at.x, w.z - p_at.z).length() <= p_radius:
					low = minf(low, w.y)
	return low if low != INF else NAN

func args_get(i: int, fallback: String) -> String:
	var a := OS.get_cmdline_user_args()
	return a[i] if a.size() > i else fallback

func _remove_tree(path: String) -> int:
	var removed := 0
	var dir := DirAccess.open(path)
	if dir == null:
		return 0
	for f in dir.get_files():
		if dir.remove(f) == OK:
			removed += 1
	for d in dir.get_directories():
		removed += _remove_tree(path.path_join(d))
	DirAccess.remove_absolute(path)
	return removed

func _find_by_class(node: Node, cls: String) -> Node:
	if node.get_class() == cls or node.is_class(cls):
		return node
	for c in node.get_children():
		var hit := _find_by_class(c, cls)
		if hit:
			return hit
	return null
