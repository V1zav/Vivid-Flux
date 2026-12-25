extends SceneTree
## Taking blows back (VividRewind, docs/tech/REWIND.md), throwaway seed:
##   Godot_console.exe --headless --fixed-fps 60 --path . -s res://tests/rewind_smoke.gd -- settings=user://smoke_settings.cfg [only=block,shatter]
## only=keep, then only=reload: the same after the world was closed and opened again.
## A stone that broke off, one that was shattered, soil that became a heap, a crater: after the rewind the land is
## what it was, sample by sample, and nothing lies about. A blow beside stays. A fall taken back halfway goes on.
## Exit code = failed checks.

const TEST_SEED := 424251
const WAIT := 1500 # ticks; workers take real time, these ticks do not

var _t := 0
var _failed := 0
var _m: Node
var _p: CharacterBody3D
var _home := Vector3.ZERO
var _steps: Array = []
var _step := 0
var _since := 0
var _slow := 0 # ms a tick takes at least
var _only: PackedStringArray = []

func _check(ok: bool, what: String) -> void:
	print("REWIND %s %s" % ["PASS" if ok else "FAIL", what])
	if not ok: _failed += 1

func _initialize() -> void:
	for a in OS.get_cmdline_user_args():
		if a.begins_with("only="): _only = a.trim_prefix("only=").split(",")
	if not OS.get_cmdline_user_args().has("settings=user://smoke_settings.cfg"):
		push_error("run with -- settings=user://smoke_settings.cfg")
		quit(1)
		return
	var dir := "user://saves/worlds/world_%d/" % TEST_SEED
	for sub in ["voxel_deltas/", ""]:
		if _only.has("reload"): break
		if DirAccess.dir_exists_absolute(dir + sub):
			for f in DirAccess.get_files_at(dir + sub):
				if sub != "" or f == "blows.log": DirAccess.remove_absolute(dir + sub + f)
	var scene: Node = load("res://node_3d.tscn").instantiate()
	_m = scene.get_node("VividTerrainManager")
	_p = scene.get_node("VividPlayer")
	_m.set("seed", TEST_SEED)
	scene.get_node("VividWeather").set("forced", 0)
	root.add_child(scene)
	current_scene = scene

func _ground(x: float, z: float) -> float: return _m.call("ground_height", x, z)
func _bodies() -> Array: return _m.get_children().filter(func(n): return n is RigidBody3D and not n.is_queued_for_deletion())
func _near(at: Vector3, r := 14.0) -> Array: return _bodies().filter(func(b): return Vector2(b.global_position.x - at.x, b.global_position.z - at.z).length() < r)

func _material(values: Dictionary) -> void:
	var all := {"merges": false, "softness": 0.0, "shard_size": 0.0, "friction": 0.65, "strength": 4.0, "repose_angle": 90.0}
	all.merge(values, true)
	for m in _m.get("ground_materials"):
		for k in all: m.set(k, all[k])

func _cut_block(at: Vector3, half: float, depth: float) -> void:
	var top := _ground(at.x, at.z) + 6.0
	var low := _ground(at.x, at.z) - depth
	var mid := (top + low) * 0.5 - 1.5
	var tall := (top - low) * 0.5 + 2.5
	for s in [-1.0, 1.0]:
		_m.call("deform_box", Vector3(at.x + s * (half + 2.0), mid, at.z), Vector3(2.0, tall, half + 4.0))
		_m.call("deform_box", Vector3(at.x, mid, at.z + s * (half + 1.0)), Vector3(half + 4.0, tall, 1.0))
	_m.call("deform_box", Vector3(at.x, low, at.z), Vector3(half + 2.0, 1.1, half + 2.0))

## The land around a place: height and what is solid below it.
func _land(at: Vector3, r := 16) -> PackedFloat32Array:
	var out := PackedFloat32Array()
	var y := int(round(at.y))
	for z in range(-r, r + 1, 2):
		for x in range(-r, r + 1, 2):
			out.push_back(_ground(at.x + x, at.z + z))
			for k in range(-12, 8, 2): out.push_back(1.0 if _m.call("solid_at", Vector3(at.x + x, y + k, at.z + z)) else 0.0)
	return out

func _differs(a: PackedFloat32Array, b: PackedFloat32Array) -> int:
	var n := 0
	for i in a.size(): n += int(absf(a[i] - b[i]) > 0.01)
	return n

func _now() -> float: return _m.call("get_world_time")

## The steepest top around.
func _hill() -> Vector3:
	var best := _home
	var most := -1e9
	for z in range(-240, 241, 12):
		for x in range(-240, 241, 12):
			var p := _home + Vector3(x, 0, z)
			var h := _ground(p.x, p.z)
			var over := 1e9
			for d in [Vector2(40, 0), Vector2(-40, 0), Vector2(0, 40), Vector2(0, -40)]: over = minf(over, h - _ground(p.x + d.x, p.z + d.y))
			if over > most: most = over; best = p
	print("REWIND hill %s stands %.1f m over its surroundings" % [best, most])
	return best

## A flat shore of a lake with room for a pit: nothing else wet near it.
func _shore(p_water: Node) -> Dictionary:
	var best := {}
	for l in p_water.call("landmarks", _home).lakes:
		if l.frozen or l.area < 4000.0 or l.at.distance_to(_home) > 600.0: continue
		for k in 24:
			var way := Vector3(1, 0, 0).rotated(Vector3.UP, k * TAU / 24.0)
			for r in range(8, 200):
				var p: Vector3 = l.at + way * r
				if p_water.call("state_at", p).near: continue
				var high := 0.0
				var low := 9.0
				for q in range(3, 16):
					var over: float = _ground(p.x + way.x * q, p.z + way.z * q) - l.at.y
					high = maxf(high, over)
					low = minf(low, over)
				var pit := p + way * 10.0
				if low < 0.3 or range(16).any(func(q): return p_water.call("state_at", pit + Vector3(8, 0, 0).rotated(Vector3.UP, q * TAU / 16.0)).near): break
				if high < best.get("high", 1e9): best = {"high": high, "at": p, "out": way, "level": l.at.y}
				break
	print("REWIND shore ", best)
	return best

## Steps: name, do(), until() (null: at once), then().
func _add(do_: Callable, until: Callable, then: Callable) -> void: _steps.push_back([do_, until, then])
func _wanted(name: String) -> bool: return (_only.is_empty() and name not in ["keep", "reload"]) or _only.has(name)

func _plan() -> void:
	var s := {} # what a scene remembers
	if _wanted("block"):
		var at := _home
		_add(func(): _material({}); s.was = _land(at); s.t = _now(); _cut_block(at, 4.0, 6.0),
			func(): return _near(at).size() == 1 and _near(at)[0].freeze and _near(at)[0].global_position.y < at.y - 0.2 and _since > 30,
			func(): _check(_differs(s.was, _land(at)) > 50, "a block broke off and came to rest"))
		_add(func(): _check(_m.call("rewind_to", at, 6.0, s.t), "there is something to take back"),
			func(): return not _m.call("is_rewinding") and _near(at).is_empty(),
			func(): _check(_differs(s.was, _land(at)) == 0, "the land is what it was: %d of %d differ" % [_differs(s.was, _land(at)), s.was.size()]))
		_add(func(): pass, func(): return _since > 60,
			func(): _check(_near(at).is_empty() and _m.call("count_seam_faults") == 0 and (_m.call("rewind_moments", at, 6.0) as PackedFloat64Array).is_empty(), "nothing lies about, no seams, nothing left to take back"))
	if _wanted("half"): # a fall over a pit, taken back to the middle of it
		var at := _home + Vector3(-34, 0, 0)
		_add(func():
				_material({})
				_m.call("deform_box", Vector3(at.x, _ground(at.x, at.z) - 13.0, at.z), Vector3(7, 9.0, 7))
				_cut_block(at, 3.0, 3.0),
			func(): return _near(at).size() > 0 and _near(at).any(func(b): return b.linear_velocity.y < -6.0),
			func(): s.y = _near(at)[0].global_position.y; s.t = _now(); s.v = _near(at)[0].linear_velocity.y)
		_add(func(): pass, func(): return _since > 90, func(): s.low = _near(at)[0].global_position.y; _check(s.low < s.y - 1.0, "it fell on: %.1f under %.1f" % [s.low, s.y]))
		_add(func(): _m.call("rewind_to", at, 20.0, s.t), func(): return not _m.call("is_rewinding"),
			func(): _check(_near(at).size() > 0 and absf(_near(at)[0].global_position.y - s.y) < 0.6, "back in the middle of the fall: %.2f, was %.2f" % [_near(at)[0].global_position.y if _near(at).size() > 0 else 0.0, s.y]))
		_add(func(): pass, func(): return _since > 60 and _near(at).any(func(b): return b.freeze and b.global_position.y < s.y - 1.0),
			func(): _check(absf(_near(at)[0].global_position.y - s.low) < 1.5, "and it falls once more: %.1f" % _near(at)[0].global_position.y))
	if _wanted("shatter"):
		var at := _home + Vector3(34, 0, 0)
		_add(func(): _material({"shard_size": 2.0}); s.was = _land(at); s.t0 = _now(); _cut_block(at, 4.0, 6.0),
			func(): return _near(at).size() == 1 and _near(at)[0].freeze and _since > 90,
			func(): s.t = _now(); s.block = _land(at); s.xf = _near(at)[0].global_transform; s.mass = _near(at)[0].mass; _m.call("deform_sphere", _near(at)[0].global_position + Vector3(0, 2, 0), 2.0))
		_add(func(): pass, func(): return _near(at).size() >= 4 and _since > 240, func(): _check(true, "shattered: %d" % _near(at).size()))
		_add(func(): _m.call("rewind_to", at, 6.0, s.t), func(): return not _m.call("is_rewinding") and _near(at).size() == 1,
			func():
				var b: RigidBody3D = _near(at)[0]
				_check(b.global_position.distance_to(s.xf.origin) < 0.3 and absf(b.mass - s.mass) < 1.0, "whole again where it lay: off by %.2f m" % b.global_position.distance_to(s.xf.origin))
				_check(_differs(s.block, _land(at)) == 0, "and the land under it: %d differ" % _differs(s.block, _land(at))))
		_add(func(): pass, func(): return _since > 90 and _near(at).size() == 1 and _near(at)[0].freeze, func(): _check(_near(at)[0].global_position.distance_to(s.xf.origin) < 0.5, "it lies there quietly"))
		_add(func(): _m.call("rewind_to", at, 6.0, s.t0), func(): return not _m.call("is_rewinding") and _near(at).is_empty(),
			func(): _check(_differs(s.was, _land(at)) == 0, "further back it is the land: %d differ" % _differs(s.was, _land(at))))
	if _wanted("heap"):
		var at := _home + Vector3(0, 0, 34)
		_add(func(): _material({"merges": true, "repose_angle": 38.0, "strength": 0.05}); s.was = _land(at, 20); s.t = _now(); _cut_block(at, 4.0, 6.0),
			func(): return _since > 240 and _near(at).size() < 3 and _near(at).all(func(b): return b.freeze), # one that lies on another stone stays a stone
			func(): _check(_differs(s.was, _land(at, 20)) > 50, "soil fell and is a heap"))
		_add(func(): _m.call("rewind_to", at, 6.0, s.t), func(): return not _m.call("is_rewinding") and _near(at).is_empty() and _since > 30,
			func(): _check(_differs(s.was, _land(at, 20)) == 0, "the heap is the bank again: %d differ" % _differs(s.was, _land(at, 20))))
	if _wanted("hill"): # a hilltop comes off, breaks up, buries what is below: everything at once, the big solver too
		var at := _hill()
		var top := _ground(at.x, at.z)
		s.hill = Vector3(at.x, top, at.z)
		_add(func():
				_p.global_position = s.hill + Vector3(0, 40, 70)
				_material({"shard_size": 6.0, "strength": 2.0})
				_slow = 9, # the workers have much to do and work in real time
			func(): return _since > 240, func(): pass)
		_add(func():
				s.was = _land(s.hill, 60)
				s.t = _now()
				s.others = _bodies() # a stone of an earlier scene may lie far from here: it is not of this blow
				_m.call("deform_blade", s.hill + Vector3(0, -9, 0), Vector2(90, 90), Basis(Vector3(0, 0, 1), deg_to_rad(24.0)), Vector3(-3e8, 0, 0)),
			func(): return _since > 500,
			func(): _check(_bodies().size() > 0 and _differs(s.was, _land(s.hill, 60)) > 100, "the hilltop is off: %d pieces, %d differ, %s" % [_bodies().size(), _differs(s.was, _land(s.hill, 60)), _m.call("past_stats")]))
		_add(func(): _m.call("rewind_to", s.hill, 30.0, s.t), func(): return not _m.call("is_rewinding") and _bodies().all(func(b): return b in s.others),
			func(): _check(_differs(s.was, _land(s.hill, 60)) == 0 and _m.call("count_seam_faults") == 0, "the hill stands again: %d of %d differ, %d seam faults" % [_differs(s.was, _land(s.hill, 60)), s.was.size(), _m.call("count_seam_faults")]))
		_add(func(): pass, func(): return _since > 120, func(): _check(_bodies().all(func(b): return b in s.others), "and stays"); _slow = 0)
	if _wanted("water"): # a river is dammed up: the pond goes, the water below comes back
		var water: Node = _m.get_node("Water")
		var land: Dictionary = water.call("landmarks", Vector3.ZERO)
		var rivers: Array = land.rivers.filter(func(r): return not r.frozen and r.depth > 0.8 and r.rough > 0.02 and r.rough < 0.7 and maxf(absf(r.at.x), absf(r.at.z)) < 400.0)
		var dam: Dictionary = rivers[rivers.size() / 2]
		var way: Vector3 = Vector3(dam.way.x, 0, dam.way.z).normalized()
		var look := func():
			var out := PackedFloat32Array()
			for k in range(-40, 41, 4):
				var there: Dictionary = water.call("state_at", dam.at + way * k)
				out.push_back(there.get("level", -99.0) if there.get("near", false) else -99.0)
			return out
		_add(func():
				_slow = 4
				s.level = look.call()
				s.was = _land(dam.at, 40)
				s.t = _now()
				_m.call("heap_up", dam.at, Vector2(4, 40) if absf(way.x) > absf(way.z) else Vector2(40, 4), dam.at.y + 2.5),
			func(): return _since > 600 and _differs(s.level, look.call()) > 2,
			func(): _check(_differs(s.was, _land(dam.at, 40)) > 50, "a dam stands in the river, the water at %d of %d places is another" % [_differs(s.level, look.call()), s.level.size()]))
		_add(func(): _m.call("rewind_to", dam.at, 60.0, s.t), func(): return not _m.call("is_rewinding"),
			func(): _check(_differs(s.was, _land(dam.at, 40)) == 0 and _differs(s.level, look.call()) == 0, "the dam is gone, the river at once as before: land %d, water %d differ" % [_differs(s.was, _land(dam.at, 40)), _differs(s.level, look.call())]))
		_add(func(): pass, func(): return _since > 600, func(): _check(_differs(s.level, look.call()) == 0, "and still is when it was worked out anew: %d differ" % _differs(s.level, look.call())); _slow = 0)
	if _wanted("pit") or _wanted("keep") or _wanted("reload"): # a pit by a lake (OPEN-WAY): dry, let in, shut again, taken back
		var water: Node = _m.get_node("Water")
		var spot := {}
		if not _wanted("reload"): spot = _shore(water)
		var state := func() -> Dictionary: return water.call("state_at", s.pit)
		if _wanted("pit") or _wanted("keep"):
			_add(func():
					_slow = 4
					_material({"strength": 50.0})
					var out: Vector3 = spot.out
					s.turn = Basis(Vector3.UP, atan2(-out.z, out.x))
					var pit: Vector3 = spot.at + out * 10.0
					s.pit = pit + Vector3(0, -2.5, 0)
					_m.call("deform_box", pit + Vector3(0, 1, 0), Vector3(2.8, 4.0, 2.8), s.turn),
				func(): return _since > 500,
				func():
					_check(_ground(s.pit.x, s.pit.z) < s.pit.y and not state.call().get("in", true), "a pit 3 m under the level of a lake 7 m off is dry")
					s.t = _now()
					s.was = _land(s.pit))
			_add(func(): _m.call("deform_box", spot.at + spot.out * 3.5 + Vector3(0, 1, 0), Vector3(5.5, 2.2, 1.3), s.turn),
				func(): return state.call().get("in", false) and absf(state.call().level - water.call("state_at", spot.at - spot.out * 4.0).get("level", -99.0)) < 0.02,
				func(): _check(true, "through a channel it fills up to the level of the lake: %.2f" % state.call().level))
			_add(func(): _m.call("heap_up", spot.at + spot.out * 2.5, Vector2(2.4, 2.4), spot.level + 0.8),
				func(): return _since > 500,
				func():
					s.level = state.call().get("level", -99.0)
					_check(absf(s.level - spot.level) < 0.4, "shut off again it keeps its water: %.2f by %.2f" % [s.level, spot.level])
					if _wanted("keep"): FileAccess.open("user://rewind_pit.bin", FileAccess.WRITE).store_var([s.t, s.pit, s.was, s.level]))
		if _wanted("reload"):
			var file := FileAccess.open("user://rewind_pit.bin", FileAccess.READ)
			var kept: Array = file.get_var() if file else [0.0, _home, _land(_home), 0.0]
			s.t = kept[0]; s.pit = kept[1]; s.was = kept[2]; s.level = kept[3]
			_add(func(): _slow = 4, func(): return _since > 400,
				func(): _check(absf(state.call().get("level", -99.0) - s.level) < 0.05, "a pit shut off with its water has it after a reload: %.2f, was %.2f" % [state.call().get("level", -99.0), s.level]))
		if _wanted("pit") or _wanted("reload"):
			_add(func(): _m.call("rewind_to", s.pit, 40.0, s.t), func(): return not _m.call("is_rewinding") and _since > 500,
				func():
					_check(_differs(s.was, _land(s.pit)) == 0 and not state.call().get("in", true), "taken back to before the channel it is dry: land %d differ, %s" % [_differs(s.was, _land(s.pit)), state.call()])
					_slow = 0)
	if _wanted("beam"): # something that carves every tick
		var at := _home + Vector3(34, 0, 34)
		s.n = 0
		_add(func(): _material({}); s.was = _land(at, 24); s.t = _now(); _slow = 5,
			func():
				if s.n < 600:
					var a: float = s.n * 0.021
					_m.call("deform_sphere", Vector3(at.x + cos(a) * 9.0, at.y - s.n * 0.004, at.z + sin(a) * 9.0), 1.6)
					s.n += 1
				return _since > 900,
			func(): _check(_differs(s.was, _land(at, 24)) > 50 and (_m.call("rewind_moments", at, 12.0) as PackedFloat64Array).size() < 4, "a beam dug a trench, %d moments, %s" % [(_m.call("rewind_moments", at, 12.0) as PackedFloat64Array).size(), _m.call("past_stats")]))
		_add(func(): _m.call("rewind_to", at, 12.0, s.t), func(): return not _m.call("is_rewinding"),
			func(): _check(_differs(s.was, _land(at, 24)) == 0, "the trench is gone: %d differ" % _differs(s.was, _land(at, 24))); _slow = 0)
	if _wanted("keep"):
		var at := _home
		_add(func(): _material({"merges": true, "repose_angle": 38.0, "strength": 0.05}); s.was = _land(at, 20); s.t = _now(); _cut_block(at, 4.0, 6.0),
			func(): return _since > 300 and _near(at).size() < 3 and _near(at).all(func(b): return b.freeze),
			func():
				_check(_differs(s.was, _land(at, 20)) > 50, "soil fell and is a heap")
				FileAccess.open("user://rewind_keep.bin", FileAccess.WRITE).store_var([s.t, at, s.was]))
	if _wanted("reload"):
		var file := FileAccess.open("user://rewind_keep.bin", FileAccess.READ)
		var kept: Array = file.get_var() if file else [0.0, _home, _land(_home, 20)] # nothing kept: the checks below fail
		_add(func(): pass, func(): return _since > 60,
			func():
				var moments: PackedFloat64Array = _m.call("rewind_moments", kept[1], 6.0)
				_check(moments.size() > 0 and moments.size() < 4 and absf(moments[-1] - kept[0]) < 0.1 and _now() > kept[0], "the moment is remembered, %d in all" % moments.size())
				_check(_differs(kept[2], _land(kept[1], 20)) > 50, "and the heap is there"))
		_add(func(): _m.call("rewind_to", kept[1], 6.0, kept[0]), func(): return not _m.call("is_rewinding") and _since > 30,
			func(): _check(_differs(kept[2], _land(kept[1], 20)) == 0 and _near(kept[1]).is_empty(), "the land is what it was: %d differ" % _differs(kept[2], _land(kept[1], 20))))
	if _wanted("beside"):
		var at := _home + Vector3(0, 0, -34)
		_add(func(): _material({}); s.was = _land(at, 14); _m.call("deform_sphere", at + Vector3(-5, 0, 0), 4.0), func(): return _since > 20, func(): s.one = _land(at, 14); s.t = _now())
		_add(func(): _m.call("deform_sphere", at + Vector3(1, 0, 0), 4.0), func(): return _since > 20, func(): pass)
		_add(func(): _m.call("deform_sphere", at + Vector3(12, 0, 0), 3.0), func(): return _since > 20, func(): s.far = _ground(at.x + 12, at.z))
		_add(func():
				var moments: PackedFloat64Array = _m.call("rewind_moments", at + Vector3(2, 0, 0), 1.5)
				_check(moments.size() == 1 and moments[0] > s.t - 0.1, "one blow reached there: %d" % moments.size())
				_m.call("rewind_to", at + Vector3(2, 0, 0), 1.5, moments[0]),
			func(): return not _m.call("is_rewinding"),
			func():
				_check(absf(_ground(at.x + 12, at.z) - s.far) < 0.01, "the crater beside it stays")
				_check(absf(_ground(at.x - 5, at.z) - s.one[((14 / 2) * 15 + 4) * 11]) < 0.5, "and so does the one it overlapped"))
		_add(func(): _m.call("rewind_to", at, 30.0, s.t - 1000.0), func(): return not _m.call("is_rewinding"), func(): _check(_differs(s.was, _land(at, 14)) == 0, "all of them: %d differ" % _differs(s.was, _land(at, 14))))

func _physics_process(_delta: float) -> bool:
	_t += 1
	if _t < 200: return false
	if _t == 200:
		_p.call("set_observer", true)
		_home = _p.global_position
		_home.y = _ground(_home.x, _home.z)
		_p.global_position += Vector3(0, 30, 0)
		_plan()
		_since = 0
		if not _steps.is_empty(): _steps[0][0].call()
		return false
	if _step >= _steps.size():
		print("REWIND past ", _m.call("past_stats"))
		print("REWIND done, %d failed" % _failed)
		quit(_failed)
		return true
	_since += 1
	if _slow > 0: OS.delay_msec(_slow)
	var step: Array = _steps[_step]
	var reached: bool = step[1].call()
	if not reached and _since < WAIT: return false
	if not reached: _check(false, "step %d took too long: %s" % [_step, _bodies().map(func(b): return "%s freeze %s v %s" % [b.global_position, b.freeze, b.linear_velocity])])
	else: step[2].call()
	_step += 1
	_since = 0
	if _step < _steps.size(): _steps[_step][0].call()
	return false
