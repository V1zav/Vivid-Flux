extends SceneTree
## Hanging pieces fall (VividDebris), on the main scene with a throwaway seed:
##   Godot_console.exe --headless --fixed-fps 60 --path . -s res://tests/debris_smoke.gd -- settings=user://smoke_settings.cfg
## A pillar is cut under the player's eyes, a hilltop far away; both must leave the terrain, become
## bodies, come down and rest on the ground. A piece of floating material must stay up.
## Rendered (no --headless) with "shot" it saves logs/debris_*.png; "walk=x,z" picks the place.
## Exit code = failed checks.

const TEST_SEED := 424243

var _held := 0
var _t := 0
var _failed := 0
var _m: Node
var _p: CharacterBody3D
var _at := Vector3.ZERO
var _hill := Vector3.ZERO
var _top := -1e9
var _shot := false

func _check(ok: bool, what: String) -> void:
	print("DEBRIS %s %s" % ["PASS" if ok else "FAIL", what])
	if not ok: _failed += 1

func _initialize() -> void:
	_shot = OS.get_cmdline_user_args().has("shot")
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

func _bodies() -> Array:
	return _m.get_children().filter(func(n): return n is RigidBody3D and not n.is_queued_for_deletion())

func _ground(x: float, z: float) -> float:
	return _m.call("ground_height", x, z)

## Cuts a column of rock free: four walls and a floor of cuts around it.
func _cut_block(at: Vector3, half: float, depth: float) -> void:
	var top := _ground(at.x, at.z) + 6.0
	var low := _ground(at.x, at.z) - depth
	var mid := (top + low) * 0.5
	var tall := (top - low) * 0.5 + 1.0
	for s in [-1.0, 1.0]:
		_m.call("deform_box", Vector3(at.x + s * (half + 1.0), mid, at.z), Vector3(1.0, tall, half + 2.0))
		_m.call("deform_box", Vector3(at.x, mid, at.z + s * (half + 1.0)), Vector3(half + 2.0, tall, 1.0))
	_m.call("deform_box", Vector3(at.x, low, at.z), Vector3(half + 2.0, 1.5, half + 2.0))

func _snap(name: String) -> void:
	if _shot: root.get_texture().get_image().save_png("res://logs/debris_%s.png" % name)

## The most prominent hilltop within a kilometre; _hill is where to cut it. Returns its rise.
func _find_hill() -> float:
	var best := 0.0
	for ix in range(-30, 31):
		for iz in range(-30, 31):
			var x := ix * 30.0
			var z := iz * 30.0
			var top := _ground(x, z)
			var rim := -1e9
			for a in 16:
				rim = maxf(rim, _ground(x + cos(a * TAU / 16.0) * 24.0, z + sin(a * TAU / 16.0) * 24.0))
				if top - rim <= best: break
			if top - rim > best:
				best = top - rim
				_hill = Vector3(x, rim + 2.0, z)
	return best

## Saved height files whose border differs from the next chunk's: heights of another world (SAVE-SEED).
func _torn_borders(world: int) -> int:
	var dir := "user://saves/worlds/world_%d/chunks/" % world
	var torn := 0
	for f in DirAccess.get_files_at(dir):
		var at := f.get_basename().split("_")
		var next := dir + "chunk_%d_%s.bin" % [int(at[1]) + 1, at[2]]
		if not FileAccess.file_exists(next): continue
		var a := FileAccess.get_file_as_bytes(dir + f).to_float32_array()
		var b := FileAccess.get_file_as_bytes(next).to_float32_array()
		var side := int(sqrt(a.size()))
		for i in side:
			if absf(a[i * side + side - 1] - b[i * side]) > 0.05:
				torn += 1
				break
	return torn

func _physics_process(_delta: float) -> bool:
	_t += 1
	if _t > 200 and _t < 420:
		for b in _bodies(): _top = maxf(_top, b.global_position.y)
	match _t:
		200:
			_p.call("set_observer", true) # the ground may go from under the player
			for m in _m.get("ground_materials"):
				m.repose_angle = 90.0 # one block, not a heap of soil
				m.merges = false
			_at = _p.global_position + Vector3(0, 0, -14)
			_cut_block(_at, 3.0, 5.0)
		300:
			var b := _bodies()
			_check(b.size() == 1, "one block breaks off: %d" % b.size())
			if b.size() > 0:
				_check(b[0].mass > 50000.0 and b[0].mass < 2000000.0, "it weighs %.0f t" % (b[0].mass / 1000.0))
		340: # dig under it once it lies still
			set_meta("rest", _bodies()[0].global_position.y)
			_check(_bodies()[0].sleeping or _bodies()[0].freeze, "it comes to rest")
			_m.call("deform_sphere", _bodies()[0].global_position - Vector3(0, 5, 0), 6.0)
		460:
			var sank: float = float(get_meta("rest")) - _bodies()[0].global_position.y
			if sank <= 1.0 and _held < 900: # workers take real time, these ticks do not
				_held += 1
				_t -= 1
				return false
			if _held > 0: print("DEBRIS waited %d ticks more for the ground to go" % _held)
			_check(sank > 1.0, "falls again when dug under: %.2f" % sank)
		339:
			_check(_top - _bodies()[0].global_position.y > 0.8, "it falls: %.2f" % (_top - _bodies()[0].global_position.y))
			for b in _bodies():
				_check(b.global_position.y > _ground(_at.x, _at.z) - 6.0, "and does not sink through the ground")
			_snap("block")
		461: # A hilltop out of collider range.
			var rise := _find_hill()
			_check(rise > 4.0, "a hill to fell, %.1f m" % rise)
			_p.global_position = _hill + Vector3(55, 25, 0)
			_p.look_at(_hill)
		660:
			_snap("hill")
			_m.call("deform_box", _hill, Vector3(30, 1.1, 30), Basis(Vector3(0, 0, 1), deg_to_rad(-12.0)))
		700: _snap("falling")
		940:
			_snap("hill_down")
			var far := _bodies().filter(func(n): return Vector2(n.global_position.x - _hill.x, n.global_position.z - _hill.z).length() < 40.0)
			_check(far.size() >= 1, "the far hilltop breaks off: %d" % far.size())
			var heaviest: float = far.reduce(func(all, n): return all + n.mass, 0.0) # it cracks as it lands
			_check(heaviest > 1.0e6, "a real hill: %.0f t" % (heaviest / 1000.0))
			for b in far:
				_check(b.global_position.y > _ground(b.global_position.x, b.global_position.z) - 3.0, "and lies on far ground")
			_check(_m.get("ground_materials").size() == 6, "six ground materials")
			_check(_m.call("get_ground_material_at", _p.global_position - Vector3(0, 30, 0)) != null, "material under the player")
			for m in _m.get("ground_materials"): m.gravity_scale = 0.0
			_at = _p.global_position + Vector3(14, 0, 0)
			_t = 1000
		1010:
			set_meta("before", _bodies().size())
			_cut_block(_at, 3.0, 5.0)
		1110:
			_check(_bodies().size() == get_meta("before") + 1, "the floating block breaks off")
			set_meta("floating", _bodies()[-1])
			set_meta("y", _bodies()[-1].global_position.y)
		1290:
			var y: float = get_meta("floating").global_position.y - float(get_meta("y"))
			_check(absf(y) < 0.3, "material with no gravity stays up: %.2f" % y)
			_check(get_meta("floating").freeze == false, "and is free to move")
			_snap("float")
			_m.set("seed", TEST_SEED + 1)
		1295:
			_check(_bodies().is_empty(), "pieces go with their world")
			for w in [TEST_SEED, TEST_SEED + 1]:
				_check(_torn_borders(w) == 0, "world %d keeps its own heights: %d torn" % [w, _torn_borders(w)])
			_m.set("seed", TEST_SEED)
			_wipe()
			quit(_failed)
			return true
	return false
