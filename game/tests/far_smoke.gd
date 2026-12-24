extends SceneTree
## The far land shows what was done to it (FAR-EDITS): a mountain loses its top, the player leaves, and
## every vertex of the far shell there has to lie on the land as it is now. Then the same after a restart.
##   Godot_console.exe --headless --fixed-fps 60 --path . -s res://tests/far_smoke.gd -- settings=user://smoke_far.cfg [reload] [keep]
## `keep` leaves the world for a later `reload`. Rendered with "shot": logs/far_{before,after,reload}.png.
## Exit code = failed checks.

const TEST_SEED := 424244
const AWAY := 640.0
const PEAK := "user://far_smoke_peak.txt"

var _failed := 0
var _m: Node
var _p: CharacterBody3D
var _args := OS.get_cmdline_user_args()
var _peak := Vector3.ZERO
var _cam: Camera3D
var _streams: Array = []

func _check(ok: bool, what: String) -> void:
	print("FAR %s %s" % ["PASS" if ok else "FAIL", what])
	if not ok: _failed += 1

func _wipe() -> void:
	var dir := "user://saves/worlds/world_%d/voxel_deltas/" % TEST_SEED
	if not DirAccess.dir_exists_absolute(dir): return
	for f in DirAccess.get_files_at(dir): DirAccess.remove_absolute(dir + f)

func _ground(x: float, z: float) -> float:
	return _m.call("ground_height", x, z)

func _stay(at: Vector3, frames: int) -> void:
	for i in frames:
		_p.global_position = at
		_p.velocity = Vector3.ZERO
		await process_frame

## Until it is so, at most that many real seconds: headless frames go by faster than the workers think.
func _until(at: Vector3, seconds: float, done: Callable) -> void:
	var end := Time.get_ticks_msec() + int(seconds * 1000.0)
	while Time.get_ticks_msec() < end and not done.call(): await _stay(at, 10)

func _snap(name: String, from: Vector3) -> void:
	if not _args.has("shot"): return
	_cam.global_position = from
	_cam.look_at(_peak - Vector3(0, 15, 0))
	for i in 3: await process_frame
	await RenderingServer.frame_post_draw
	root.get_texture().get_image().save_png("res://logs/far_%s.png" % name)

## The shell widens channels by half of its step, or a coarse grid would step over them (calculate_height_coarse).
func _by_water(x: float, z: float) -> bool:
	if _streams.is_empty(): _streams = _m.get_node("Water").call("landmarks", _peak).rivers
	for r in _streams:
		if Vector2(r.at.x - x, r.at.z - z).length() < r.width * 0.5 + 40.0: return true
	return false

## [vertices of the shell within r of the peak, the worst distance to the land as it is, how many lie on the land of old]
func _shell(r: float, old: Dictionary) -> Array:
	var shell: MeshInstance3D = _m.get_node_or_null("FarTerrain")
	if shell == null or shell.mesh == null: return [0, 1e9, 0]
	var top := {}
	for v in shell.mesh.surface_get_arrays(0)[Mesh.ARRAY_VERTEX]:
		if Vector2(v.x - _peak.x, v.z - _peak.z).length() > r or _by_water(v.x, v.z): continue
		var k := Vector2(v.x, v.z)
		top[k] = maxf(top.get(k, -1e9), v.y) # skirts hang below
	var worst := 0.0
	var stale := 0
	for k in top:
		var now := _ground(k.x, k.y)
		worst = maxf(worst, absf(top[k] - now))
		if old.has(k) and absf(old[k] - now) > 2.0 and absf(top[k] - old[k]) < 0.5: stale += 1
	return [top.size(), worst, stale]

func _initialize() -> void:
	var reload := _args.has("reload")
	if not reload: _wipe()
	var scene: Node = load("res://node_3d.tscn").instantiate()
	_m = scene.get_node("VividTerrainManager")
	_p = scene.get_node("VividPlayer")
	_m.set("seed", TEST_SEED)
	scene.get_node("VividWeather").set("forced", 0)
	root.add_child(scene)
	current_scene = scene
	for i in 3: await process_frame
	_p.call("set_observer", true)
	if _args.has("shot"):
		for n in scene.find_children("*", "CanvasLayer", true, false): n.visible = false
		for n in scene.find_children("*", "WorldEnvironment", true, false):
			n.environment.fog_enabled = false
			n.environment.volumetric_fog_enabled = false
		_cam = Camera3D.new()
		_cam.far = 2000.0
		_cam.fov = 30.0
		root.add_child(_cam)
		_cam.make_current()
	var before := 0.0
	for ix in range(-20, 21): # where a level cut takes most off
		for iz in range(-20, 21):
			var y := _ground(ix * 30.0, iz * 30.0)
			if y > before:
				before = y
				_peak = Vector3(ix * 30.0, y, iz * 30.0)
	if reload: _peak = str_to_var(FileAccess.get_file_as_string(PEAK))
	else: FileAccess.open(PEAK, FileAccess.WRITE).store_string(var_to_str(_peak))
	var away := _peak + Vector3(AWAY, 60, 0)
	var eye := _peak + Vector3(AWAY - 40.0, 90, 0)
	var old := {}
	for x in range(-160, 161, 4): for z in range(-160, 161, 4):
		var k := Vector2(snappedf(_peak.x, 32.0) + x, snappedf(_peak.z, 32.0) + z)
		if not reload: old[k] = _ground(k.x, k.y)
	if not reload:
		await _stay(away, 240)
		await _snap("before", eye)
		await _stay(_peak + Vector3(0, 30, 0), 420)
		_m.call("deform_blade", _peak - Vector3(0, 25, 0), Vector2(220, 220), Basis(), Vector3(3e8, 0, 0))
		await _until(_peak + Vector3(0, 60, 0), 15.0, func(): return _ground(_peak.x, _peak.z) < before - 15.0)
		await _stay(_peak + Vector3(0, 60, 0), 300)
		_check(_ground(_peak.x, _peak.z) < before - 15.0, "the mountain lost its top: %.0f -> %.0f" % [before, _ground(_peak.x, _peak.z)])
	await _stay(away, 300)
	await _until(away, 15.0, func(): var s := _shell(120.0, old); return s[0] > 60 and s[1] < 0.6)
	var told := _shell(120.0, old)
	_check(told[0] > 60 and told[1] < 0.6 and told[2] == 0, "the far land is as it was left%s: %d vertices, worst %.2f m off, %d of the old mountain" % [" after a restart" if reload else "", told[0], told[1], told[2]])
	await _snap("reload" if reload else "after", eye)
	if not _args.has("keep"): _wipe()
	quit(_failed)
