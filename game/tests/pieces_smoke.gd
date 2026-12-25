extends SceneTree
## What becomes of a piece that broke off (VividDebris, PIECE-VOXELS), throwaway seed:
##   Godot_console.exe --headless --fixed-fps 60 --path . -s res://tests/pieces_smoke.gd -- settings=user://smoke_settings.cfg
## A blade parts it without loss, a blow shatters it, an overhang its ground cannot carry breaks off, soil merges with the land, a boulder presses soft ground
## in, a clean slanted cut holds or slides by friction. Rendered with "shot": logs/pieces_*.png.
## Exit code = failed checks.

const TEST_SEED := 424244

var _failed := 0
var _m: Node
var _p: CharacterBody3D
var _home := Vector3.ZERO
var _at := Vector3.ZERO
var _before := 0.0
var _mass := 0.0
var _seen: Array = []

func _check(ok: bool, what: String) -> void:
	print("PIECES %s %s" % ["PASS" if ok else "FAIL", what])
	if not ok: _failed += 1

func _initialize() -> void:
	_wipe()
	var scene: Node = load("res://node_3d.tscn").instantiate()
	_m = scene.get_node("VividTerrainManager")
	_p = scene.get_node("VividPlayer")
	_m.set("seed", TEST_SEED)
	scene.get_node("VividWeather").set("forced", 0)
	root.add_child(scene)
	current_scene = scene
	await _run()
	_wipe()
	print("PIECES done, %d failed in %d ms" % [_failed, Time.get_ticks_msec()])
	quit(_failed)

func _wipe() -> void:
	var dir := "user://saves/worlds/world_%d/voxel_deltas/" % TEST_SEED
	if not DirAccess.dir_exists_absolute(dir): return
	for f in DirAccess.get_files_at(dir): DirAccess.remove_absolute(dir + f)

func _ground(x: float, z: float) -> float:
	return _m.call("ground_height", x, z)

## Bodies that appeared since _next().
func _new() -> Array:
	return _m.get_children().filter(func(n): return n is RigidBody3D and not n.is_queued_for_deletion() and not _seen.has(n.get_instance_id()))

func _next(offset: Vector3, values: Dictionary) -> void:
	_seen = _m.get_children().filter(func(n): return n is RigidBody3D).map(func(n): return n.get_instance_id())
	_at = _home + offset
	var all := {"merges": false, "softness": 0.0, "shard_size": 0.0, "friction": 0.65, "strength": 4.0, "repose_angle": 90.0}
	all.merge(values, true)
	for m in _m.get("ground_materials"):
		for k in all: m.set(k, all[k])

func _cut_block(at: Vector3, half: float, depth: float, tilt := 0.0) -> void:
	var top := _ground(at.x, at.z) + 6.0
	var low := _ground(at.x, at.z) - depth
	var mid := (top + low) * 0.5 - 1.5
	var tall := (top - low) * 0.5 + 2.5
	for s in [-1.0, 1.0]:
		_m.call("deform_box", Vector3(at.x + s * (half + 2.0), mid, at.z), Vector3(2.0, tall, half + 4.0))
		_m.call("deform_box", Vector3(at.x, mid, at.z + s * (half + 1.0)), Vector3(half + 4.0, tall, 1.0))
	_m.call("deform_box", Vector3(at.x, low, at.z), Vector3(half + 2.0, 1.1, half + 2.0), Basis(Vector3(0, 0, 1), deg_to_rad(tilt)))

## A shelf 12 m long and 4 m thick that holds on by one end only.
func _undercut(at: Vector3) -> void:
	var top := _ground(at.x, at.z)
	_m.call("deform_box", Vector3(at.x + 6, top - 6.0, at.z), Vector3(7, 2, 6))
	_m.call("deform_box", Vector3(at.x + 14, top, at.z), Vector3(1.2, 9, 7))
	for s in [-1.0, 1.0]: _m.call("deform_box", Vector3(at.x + 6, top, at.z + s * 6.0), Vector3(7, 9, 1.2))

func _heaviest() -> RigidBody3D:
	var best: RigidBody3D = null
	for b in _new(): if best == null or b.mass > best.mass: best = b
	return best

func _shot(name: String) -> void:
	if OS.get_cmdline_user_args().has("shot"): root.get_texture().get_image().save_png("res://logs/pieces_%s.png" % name)

## Workers take real time and the ticks here run ahead of it: an event is waited for, never counted to.
## Then a moment more, for whatever should not have followed it.
func _until(happened: Callable, seconds := 15.0, after := 10) -> void:
	var end := Time.get_ticks_msec() + int(seconds * 1000.0)
	while Time.get_ticks_msec() < end:
		for b in _new(): if not _still(b): b.set_meta("let_go", true)
		if happened.call(): break
		await physics_frame
	await _ticks(after)

func _ticks(n: int) -> void:
	for i in n: await physics_frame

func _still(b) -> bool: return b.freeze and b.freeze_mode == RigidBody3D.FREEZE_MODE_STATIC
## A piece is born still and is let go only when the ground around it has its new mesh: that is not rest yet.
func _rests(b) -> bool: return is_instance_valid(b) and _still(b) and b.has_meta("let_go")
func _all_rest() -> bool: return not _new().is_empty() and _new().all(_rests)
func _aside() -> float:
	if _new().is_empty(): return -1.0
	var off: Vector3 = _new()[0].global_position - _at
	return Vector2(off.x, off.z).length()

func _run() -> void:
	await _ticks(200)
	_p.call("set_observer", true)
	_home = _p.global_position
	_p.global_position += Vector3(0, 14, 16)
	_p.look_at(_home)
	await _until(func(): return _m.call("solid_at", _home - Vector3(0, 4, 0)) and _m.call("get_ground_material_at", _home) != null)

	_next(Vector3(0, 0, 0), {})
	_cut_block(_at, 4.0, 6.0)
	await _until(_all_rest)
	_check(_new().size() == 1, "a block breaks off: %d" % _new().size())
	if _new().is_empty(): return # counted already
	_check(_all_rest(), "and rests")
	_mass = _new()[0].mass
	_shot("block")
	_m.call("deform_blade", _new()[0].global_position, Vector2(12, 12), Basis(Vector3.UP, Vector3.RIGHT, Vector3.BACK))
	await _until(func(): return _new().size() >= 2)
	var sum := 0.0
	for b in _new(): sum += b.mass
	_check(_new().size() == 2 and sum > 0.97 * _mass and sum < 1.03 * _mass, "a blade halves it and takes nothing: %d, %.0f%% of the mass" % [_new().size(), 100.0 * sum / _mass])
	_shot("halved")

	_next(Vector3(22, 0, 0), {"shard_size": 2.0})
	_cut_block(_at, 4.0, 6.0)
	await _until(_all_rest)
	_check(_new().size() == 1, "another block: %d" % _new().size())
	if _new().is_empty(): return # counted already
	_m.call("deform_sphere", _new()[0].global_position + Vector3(0, 2, 0), 2.0)
	await _until(func(): return _new().size() >= 4)
	_check(_new().size() >= 4, "a blow shatters it: %d" % _new().size())
	_shot("shards")

	_next(Vector3(-22, 0, 0), {"merges": true})
	_cut_block(_at, 4.0, 6.0)
	await _until(func(): return not _new().is_empty(), 15.0, 0)
	_check(_new().size() == 1, "a block of soil: %d" % _new().size())
	_shot("soil")
	await _until(func(): return _new().is_empty() and _ground(_at.x, _at.z) > _ground(_at.x + 7.0, _at.z) - 1.0)
	_check(_new().is_empty(), "it merges with the land: %d left" % _new().size())
	_check(_ground(_at.x, _at.z) > _ground(_at.x + 7.0, _at.z) - 1.0, "as a heap in the pit: %.1f over %.1f" % [_ground(_at.x, _at.z), _ground(_at.x + 7.0, _at.z)])
	_shot("merged")

	_next(Vector3(0, 0, -24), {})
	_cut_block(_at, 3.0, 5.0)
	await _until(_all_rest)
	_check(_new().size() == 1, "a boulder: %d" % _new().size())
	if _new().is_empty(): return # counted already
	var boulder: RigidBody3D = _new()[0]
	_m.call("deform_sphere", boulder.global_position + Vector3(0, -4, 0), 4.0) # takes the ground from under it: it falls, awake
	for g in _m.get("ground_materials"): g.softness = 1.0 # the boulder itself stays hard
	_at += Vector3(14, 0, 0)
	_before = _ground(_at.x, _at.z)
	await _until(func(): return not is_instance_valid(boulder) or not boulder.freeze, 15.0, 0)
	_check(is_instance_valid(boulder) and not boulder.freeze, "it falls when the ground under it is gone")
	if not is_instance_valid(boulder): return
	boulder.global_position = Vector3(_at.x, _before + 12.0, _at.z)
	boulder.linear_velocity = Vector3(0, -8, 0)
	await _until(func(): return _ground(_at.x, _at.z) < _before - 0.3)
	_check(_ground(_at.x, _at.z) < _before - 0.3, "it presses the ground in: %.2f" % (_before - _ground(_at.x, _at.z)))
	_shot("print")

	_next(Vector3(26, 0, -26), {"friction": 0.7})
	_cut_block(_at, 4.0, 6.0, 20.0)
	await _until(_all_rest)
	_check(_new().size() == 1, "a slanted cut: %d" % _new().size())
	_check(_aside() >= 0.0 and _aside() < 1.3, "it stays where friction holds: %.2f" % _aside())
	_next(Vector3(-26, 0, -26), {"friction": 0.03})
	_cut_block(_at, 4.0, 6.0, 20.0)
	await _until(func(): return _aside() > 1.6)
	_check(_new().size() == 1, "a slanted cut in ice: %d" % _new().size())
	_check(_aside() > 1.6, "it slides off: %.2f" % _aside())
	_shot("slid")

	_next(Vector3(0, 0, 30), {"strength": 20.0})
	_undercut(_at)
	await _until(func(): return not _new().is_empty(), 2.0) # nothing should happen: time enough for the workers to say otherwise
	_check(_new().is_empty(), "strong ground hangs out 12 m: %d" % _new().size())
	for m in _m.get("ground_materials"): m.strength = 0.3
	_m.call("deform_box", Vector3(_at.x + 11, _ground(_at.x, _at.z), _at.z), Vector3(0.6, 0.6, 0.6))
	await _until(func(): return _heaviest() != null and _heaviest().mass > 100000.0)
	_check(_heaviest() != null and _heaviest().mass > 100000.0, "weak ground breaks off: %d" % _new().size())
	_shot("overhang")

	_next(Vector3(-60, 0, 40), {"strength": 1.0, "friction": 0.65})
	_cut_block(_at, 11.0, 14.0) # BLOCKS: big enough to be moved by our own solver
	await _until(_all_rest)
	_check(_new().size() == 1, "a big block: %d" % _new().size())
	if _new().is_empty(): return # counted already
	var mass := _heaviest().mass
	# stones on it and beside it, then the ground under it but a ridge 2 m wide
	for k in 3: _m.call("deform_sphere", _heaviest().global_position + Vector3(0, 7, 0), 2.0)
	await _until(func(): return _heaviest().mass < mass and _rests(_heaviest()))
	var from := _heaviest().global_position
	for s in [-1.0, 1.0]: _m.call("deform_box", Vector3(_at.x + 3.0 + s * 21.0, _ground(_at.x, _at.z) - 1.0, _at.z), Vector3(20, 1.5, 20))
	await _until(func(): return from.y - _heaviest().global_position.y > 1.0 and _rests(_heaviest()), 25.0)
	_check(from.y - _heaviest().global_position.y > 1.0, "a ridge does not bear it: down by %.2f" % (from.y - _heaviest().global_position.y))
	_check(_rests(_heaviest()), "it comes to rest")
	_shot("ridge")
	_seen.clear()
	_m.set("seed", TEST_SEED + 1)
	await _until(func(): return _new().is_empty(), 5.0)
	_check(_new().is_empty(), "pieces go with their world")
