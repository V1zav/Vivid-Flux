extends SceneTree
## Gravity and the ground that lies still (VividDebris, PULL), throwaway seed:
##   Godot_console.exe --headless --fixed-fps 60 --path . -s res://tests/bubble_smoke.gd -- settings=user://smoke_settings.cfg
## A bubble picks up a boulder at rest; when it goes the boulder falls and breaks; a hillock much bigger
## than the bubble stays where it is. Rendered with "shot": logs/bubble_*.png. Exit code = failed checks.

const TEST_SEED := 424247

var _t := 0
var _failed := 0
var _held := 0
var _whole := 0
var _m: Node
var _p: CharacterBody3D
var _home := Vector3.ZERO
var _zone: Node3D
var _from := Vector3.ZERO
var _top := -1e9

func _check(ok: bool, what: String) -> void:
	print("BUBBLE %s %s" % ["PASS" if ok else "FAIL", what])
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

func _new() -> Array:
	return _m.get_children().filter(func(n): return n is RigidBody3D and n.visible and not n.is_queued_for_deletion())

func _rests(b: RigidBody3D) -> bool:
	return b.freeze and b.freeze_mode == RigidBody3D.FREEZE_MODE_STATIC

func _cut_block(at: Vector3, half: float, depth: float) -> void:
	var y: float = _m.call("ground_height", at.x, at.z)
	var mid := y + 1.5 - depth * 0.5
	var tall := (depth + 6.0) * 0.5 + 2.5
	for s in [-1.0, 1.0]:
		_m.call("deform_box", Vector3(at.x + s * (half + 2.0), mid, at.z), Vector3(2.0, tall, half + 4.0))
		_m.call("deform_box", Vector3(at.x, mid, at.z + s * (half + 1.0)), Vector3(half + 4.0, tall, 1.0))
	_m.call("deform_box", Vector3(at.x, y - depth, at.z), Vector3(half + 2.0, 1.1, half + 2.0))

func _bubble(at: Vector3) -> void:
	_zone = ClassDB.instantiate("VividGravityZone")
	_zone.set("pull", Vector3(0, 4, 0))
	_zone.position = at
	current_scene.add_child(_zone)

func _shot(name: String) -> void:
	if OS.get_cmdline_user_args().has("shot"): root.get_texture().get_image().save_png("res://logs/bubble_%s.png" % name)

func _wait_for_rest() -> bool: # workers take real time, these ticks do not
	if (_new().is_empty() or not _new().all(_rests)) and _held < 900:
		_held += 1
		_t -= 1
		return true
	_held = 0
	return false

func _physics_process(_delta: float) -> bool:
	_t += 1
	if _t > 330 and _t < 640 and not _new().is_empty(): _top = maxf(_top, _new()[0].global_position.y)
	if _t > 330 and _t < 640 and _t % 20 == 0 and OS.get_cmdline_user_args().has("trace"):
		for b in _new(): print("PASS trace ", _t, " ", (b.global_position - _from).snappedf(0.01), " v ", b.linear_velocity.snappedf(0.01), " g ", b.get_gravity(), " rests ", _rests(b))
	match _t:
		200:
			_p.call("set_observer", true)
			_home = _p.global_position + Vector3(24, 0, 0) # something stands over the place where the player appears
			_p.global_position += Vector3(0, 14, 22)
			_p.look_at(_home)
			for g in _m.get("ground_materials"):
				var all := {"merges": false, "softness": 0.0, "shard_size": 2.0, "friction": 0.65, "strength": 1.0, "repose_angle": 90.0}
				for k in all: g.set(k, all[k])
			_cut_block(_home, 3.0, 6.0)
		330:
			if _wait_for_rest(): return false
			_check(_new().size() >= 1, "a boulder at rest: %d" % _new().size()) # it may crack when it drops into its cut
			_from = _new()[0].global_position
			_whole = _new().size()
			_shot("rest")
			_bubble(_from + Vector3(0, 5, 0))
		560:
			_check(_top - _from.y > 2.0, "the bubble picks it up: %.1f m" % (_top - _from.y))
			_shot("lifted")
			_zone.queue_free()
		650:
			_check(_new().size() > _whole, "it falls and breaks: %d" % _new().size())
			_shot("broken")
		700:
			if _wait_for_rest(): return false
			_check(_new().all(_rests), "and comes to rest")
			for b in _new(): b.free()
			for g in _m.get("ground_materials"):
				g.shard_size = 0.0
				g.strength = 20.0
			_cut_block(_home + Vector3(-60, 0, 40), 12.0, 14.0)
		830:
			if _wait_for_rest(): return false
			_from = _new()[0].global_position
			_check(_new().size() == 1, "a hillock: %d" % _new().size())
			_bubble(_from + Vector3(12, 8, 0))
		1000:
			_check(_new()[0].global_position.distance_to(_from) < 0.5, "a bubble at its edge does not lift it: %.2f m" % _new()[0].global_position.distance_to(_from))
			_zone.queue_free()
			_m.set("seed", TEST_SEED + 1)
		1010:
			_wipe()
			quit(_failed)
			return true
	return false
