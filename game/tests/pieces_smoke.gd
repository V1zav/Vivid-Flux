extends SceneTree
## What becomes of a piece that broke off (VividDebris, PIECE-VOXELS), throwaway seed:
##   Godot_console.exe --headless --fixed-fps 60 --path . -s res://tests/pieces_smoke.gd -- settings=user://smoke_settings.cfg
## A blade parts it without loss, a blow shatters it, an overhang its ground cannot carry breaks off, soil merges with the land, a boulder presses soft ground
## in, a clean slanted cut holds or slides by friction. Rendered with "shot": logs/pieces_*.png.
## Exit code = failed checks.

const TEST_SEED := 424244

var _t := 0
var _failed := 0
var _m: Node
var _p: CharacterBody3D
var _home := Vector3.ZERO
var _at := Vector3.ZERO
var _before := 0.0
var _block: RigidBody3D
var _held := 0
var _from: Vector3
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

func _physics_process(_delta: float) -> bool:
	_t += 1
	match _t:
		200:
			_p.call("set_observer", true)
			_home = _p.global_position
			_p.global_position += Vector3(0, 14, 16)
			_p.look_at(_home)
			_next(Vector3(0, 0, 0), {})
			_cut_block(_at, 4.0, 6.0)
		320:
			if _held == 0: _check(_new().size() == 1, "a block breaks off: %d" % _new().size())
			if not _new()[0].freeze and _held < 900: # workers take real time, these ticks do not
				_held += 1
				_t -= 1
				return false
			_check(_new()[0].freeze, "and rests")
			_mass = _new()[0].mass
			_shot("block")
			_m.call("deform_blade", _new()[0].global_position, Vector2(12, 12), Basis(Vector3.UP, Vector3.RIGHT, Vector3.BACK))
		380:
			var sum := 0.0
			for b in _new(): sum += b.mass
			_check(_new().size() == 2 and sum > 0.97 * _mass and sum < 1.03 * _mass, "a blade halves it and takes nothing: %d, %.0f%% of the mass" % [_new().size(), 100.0 * sum / _mass])
			_shot("halved")
			_next(Vector3(22, 0, 0), {"shard_size": 2.0})
			_cut_block(_at, 4.0, 6.0)
		500:
			_check(_new().size() == 1, "another block: %d" % _new().size())
			_m.call("deform_sphere", _new()[0].global_position + Vector3(0, 2, 0), 2.0)
		520: _shot("struck")
		600:
			_check(_new().size() >= 4, "a blow shatters it: %d" % _new().size())
			_shot("shards")
			_next(Vector3(-22, 0, 0), {"merges": true})
			_cut_block(_at, 4.0, 6.0)
		660:
			_check(_new().size() == 1, "a block of soil: %d" % _new().size())
			_shot("soil")
		800:
			_check(_new().is_empty(), "it merges with the land: %d left" % _new().size())
			_check(_ground(_at.x, _at.z) > _ground(_at.x + 7.0, _at.z) - 1.0, "as a heap in the pit: %.1f over %.1f" % [_ground(_at.x, _at.z), _ground(_at.x + 7.0, _at.z)])
			_shot("merged")
			_next(Vector3(0, 0, -24), {})
			_cut_block(_at, 3.0, 5.0)
		920:
			_check(_new().size() == 1, "a boulder: %d" % _new().size())
			_m.call("deform_sphere", _new()[0].global_position + Vector3(0, -4, 0), 4.0) # takes the ground from under it: it falls, awake
			for g in _m.get("ground_materials"): g.softness = 1.0 # the boulder itself stays hard
			_at += Vector3(14, 0, 0)
			_before = _ground(_at.x, _at.z)


		930:
			var b: RigidBody3D = _new()[0]
			b.global_position = Vector3(_at.x, _before + 12.0, _at.z)
			b.linear_velocity = Vector3(0, -8, 0)
		1040:
			_check(_ground(_at.x, _at.z) < _before - 0.3, "it presses the ground in: %.2f" % (_before - _ground(_at.x, _at.z)))
			_shot("print")
			_next(Vector3(26, 0, -26), {"friction": 0.7})
			_cut_block(_at, 4.0, 6.0, 20.0)
		1160:
			_check(_new().size() == 1, "a slanted cut: %d" % _new().size())
			var off: Vector3 = _new()[0].global_position - _at
			_check(Vector2(off.x, off.z).length() < 1.3, "it stays where friction holds: %.2f" % Vector2(off.x, off.z).length())
			_next(Vector3(-26, 0, -26), {"friction": 0.03})
			_cut_block(_at, 4.0, 6.0, 20.0)
		1280:
			_check(_new().size() == 1, "a slanted cut in ice: %d" % _new().size())
			var off: Vector3 = _new()[0].global_position - _at
			_check(Vector2(off.x, off.z).length() > 1.6, "it slides off: %.2f" % Vector2(off.x, off.z).length())
			_shot("slid")
			_next(Vector3(0, 0, 30), {"strength": 20.0})
			_undercut(_at)
		1360:
			_check(_new().is_empty(), "strong ground hangs out 12 m: %d" % _new().size())
			for m in _m.get("ground_materials"): m.strength = 0.3
			_m.call("deform_box", Vector3(_at.x + 11, _ground(_at.x, _at.z), _at.z), Vector3(0.6, 0.6, 0.6))
		1480:
			_check(_new().size() >= 1 and _new()[0].mass > 100000.0, "weak ground breaks off: %d" % _new().size())
			_shot("overhang")
			_next(Vector3(-60, 0, 40), {"strength": 1.0, "friction": 0.65})
			_cut_block(_at, 11.0, 14.0) # BLOCKS: big enough to be moved by our own solver
		1600:
			_check(_new().size() == 1, "a big block: %d" % _new().size())
			_block = _new()[0]
			_from = _block.global_position
			# stones on it and beside it, then the ground under it but a ridge 2 m wide
			for k in 3: _m.call("deform_sphere", _from + Vector3(0, 7, 0), 2.0)
		1700:
			_block = _heaviest()
			_from = _block.global_position
			for s in [-1.0, 1.0]: _m.call("deform_box", Vector3(_at.x + 3.0 + s * 21.0, _ground(_at.x, _at.z) - 1.0, _at.z), Vector3(20, 1.5, 20))
		1710: _from = _heaviest().global_position
		2000:
			_block = _heaviest()
			_check(_from.y - _block.global_position.y > 1.0, "a ridge does not bear it: down by %.2f" % (_from.y - _block.global_position.y))
			_check(_block.freeze_mode == RigidBody3D.FREEZE_MODE_STATIC, "it comes to rest")
			_shot("ridge")
			_m.set("seed", TEST_SEED + 1)
		2010:
			_check(_new().is_empty(), "pieces go with their world")
			_wipe()
			quit(_failed)
			return true
	return false
