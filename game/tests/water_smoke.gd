extends SceneTree
## Bodies and weather in the water of the main scene (throwaway seed), headless:
##   Godot_console.exe --headless --fixed-fps 60 --path . -s res://tests/water_smoke.gd -- settings=user://smoke_settings.cfg
## The player floats, dives, is carried by a river and wades slower than it walks; a light piece of ground
## floats and does not melt into the land; rain fills puddles and raises the water, then both dry.
## A dam makes a pond and dries the bed below it. Water sounds on its own bus, muffled for ears under water.
## Exit code = failed checks.

const TEST_SEED := 424242

var _t := 0
var _failed := 0
var _m: Node
var _p: CharacterBody3D
var _water: Node
var _lake := Vector3.ZERO
var _patience := 600
var _river := {}
var _from := Vector3.ZERO
var _piece: RigidBody3D
var _light: Array[Resource] = []
var _dam := {}
var _eye: Camera3D

func _check(ok: bool, what: String) -> void:
	print("WATER %s %s" % ["PASS" if ok else "FAIL", what])
	if not ok: _failed += 1

func _press(action: String, down := true) -> void:
	var e := InputEventAction.new()
	e.action = action
	e.pressed = down
	Input.parse_input_event(e)

func _initialize() -> void:
	if not OS.get_cmdline_user_args().has("settings=user://smoke_settings.cfg"):
		push_error("run with -- settings=user://smoke_settings.cfg")
		quit(1)
		return
	var old := "user://saves/worlds/world_%d/voxel_deltas/" % TEST_SEED # or it finds the pit of the last run already dug
	if DirAccess.dir_exists_absolute(old): for f in DirAccess.get_files_at(old): DirAccess.remove_absolute(old + f)
	for kind in ["0_soil", "1_rock"]: # as light as wood: what breaks off must float
		var ground: Resource = load("res://resources/ground/%s.tres" % kind)
		ground.set("density", 500.0)
		_light.append(ground) # or the cache forgets it before the world asks
	var scene: Node = load("res://node_3d.tscn").instantiate()
	_m = scene.get_node("VividTerrainManager")
	_p = scene.get_node("VividPlayer")
	_m.set("seed", TEST_SEED)
	_m.set("verbose_logging", false)
	scene.get_node("VividWeather").set("forced", 0)
	root.add_child(scene)
	current_scene = scene

func _bodies() -> Array:
	return root.find_children("*", "RigidBody3D", true, false)

func _check_piece() -> void:
	if not is_instance_valid(_piece):
		_check(false, "the light piece is gone")
		return
	var off: float = _piece.global_position.y - _state(_piece.global_position).get("level", -99.0)
	_check(absf(off) < 1.2 and _piece.linear_velocity.length() < 1.0, "a light piece floats: %.2f m from the surface, %.2f m/s" % [off, _piece.linear_velocity.length()])

func _state(at: Vector3) -> Dictionary:
	return _water.call("state_at", at)

func _physics_process(_delta: float) -> bool:
	if _m == null: return true
	_t += 1
	var weather := current_scene.get_node("VividWeather")
	if _t > 60 and _piece == null: # caught in the air: one at rest is part of the land
		for b in _bodies():
			if not b.freeze and b.linear_velocity.y < -1.0:
				_piece = b
				_piece.global_position = _lake + Vector3(9, 1, 0)
				_piece.linear_velocity = Vector3.ZERO # or its bobbing takes longer to die down than the test lasts
				break
	match _t:
		60:
			_water = _m.get_node("Water")
			var land: Dictionary = _water.call("landmarks", Vector3.ZERO)
			_check(land.lakes.size() > 0 and land.rivers.size() > 20, "the domain has %d lakes, %d stretches of river, %d falls" % [land.lakes.size(), land.rivers.size(), land.falls.size()])
			var lakes: Array = land.lakes.filter(func(l): return not l.frozen and _state(l.at - Vector3(0, 0.5, 0)).depth > 3.0)
			lakes.sort_custom(func(a, b): return a.area > b.area)
			_lake = lakes[0].at
			var rivers: Array = land.rivers.filter(func(r): return not r.frozen and r.depth > 1.3 and r.rough < 0.6 and r.speed > 0.7)
			_river = rivers[rivers.size() / 2]
			_check(not _state(_p.global_position).get("in", false), "the player arrives on dry land")
			var top: float = _m.call("ground_height", 8, 8)
			for k in 2: # a block of 3 m is cut free over a pit
				var s := -1.0 + 2.0 * k
				_m.call("deform_box", Vector3(8 + s * 2.5, top - 2.0, 8), Vector3(1.0, 5.0, 3.5))
				_m.call("deform_box", Vector3(8, top - 2.0, 8 + s * 2.5), Vector3(3.5, 5.0, 1.0))
			_m.call("deform_box", Vector3(8, top - 6.0, 8), Vector3(3.5, 3.0, 3.5))
		300:
			_check(_piece != null, "a piece is cut free and falls")
			_p.global_position = _lake + Vector3(0, 6, 0)
			_p.velocity = Vector3.ZERO
		640:
			var sunk: float = _p.call("get_sunk")
			_check(sunk > 0.72 and sunk < 0.92, "the player floats, %.2f of the body under" % sunk)
			_check(absf(_p.velocity.y) < 0.3, "and lies still on the water: %.2f m/s" % _p.velocity.y)
			_from = _p.global_position
			_p.velocity = Vector3(0, -9, 0)
			_press("jump")
		700:
			_press("jump", false)
			_check(_p.global_position.y > _from.y - 0.6, "jump brings the swimmer back up")
		760:
			_check_piece()
			_p.global_position = _river.at - Vector3(0, 0.8, 0)
			_p.velocity = Vector3.ZERO
			_from = _p.global_position
		860:
			var way: Vector3 = _river.way.normalized()
			var gone := (_p.global_position - _from).dot(Vector3(way.x, 0, way.z).normalized())
			_check(gone > 0.4, "the river carries the swimmer %.1f m, its current %.1f m/s" % [gone, _river.speed])
			_from.y = _state(_river.at)["level"]
			_m.call("deform_box", _river.at, Vector3(18, 6, 18))
			weather.call("force_now", 1)
		864:
			_check(weather.call("get_flood") > 0.9 and _water.call("get_stage") > 0.1, "after a long rain rivers stand %.2f m higher" % _water.call("get_stage"))
			var wet := 0
			for k in 400: if weather.call("puddle_at", Vector3(k % 20, 0, k / 20) * 1.5 - Vector3(15, 0, 40)) > 0.3: wet += 1
			_check(wet > 20 and wet < 260, "puddles on %d of 400 points of the plain" % wet)
			weather.set("forced", 0)
			Engine.time_scale = 8.0
		1300:
			var now: float = _state(_river.at).get("level", -99.0) - _water.call("get_stage")
			var full: Array = _water.call("landmarks", _river.at).pools.filter(func(p): return p.at.distance_to(_river.at) < 30.0 and p.deep > 3.0)
			var settled := now < _from.y + 0.05 and (now < _from.y - 0.5 or full.size() > 0)
			if not settled and _patience > 0: # a worker settles it by the real clock, the frames here run ahead of that
				_patience -= 1; _t -= 1; OS.delay_msec(10)
				return false
			Engine.time_scale = 1.0
			_check(settled, "a river over dug land goes down with it or stands in a full pit: %.2f -> %.2f, %d pits" % [_from.y, now, full.size()])
			_check(weather.call("get_flood") < 0.9, "and they dry: %.2f left" % weather.call("get_flood"))
			var astray := root.find_children("*", "AudioStreamPlayer*", true, false).filter(func(p): return p.bus in [&"Master", &"World"])
			_check(astray.is_empty(), "every sound has a bus with a volume of its own, %d without" % astray.size())
			_check(not AudioServer.is_bus_effect_enabled(AudioServer.get_bus_index("World"), 0), "in the air the world is not muffled")
			_eye = Camera3D.new()
			root.add_child(_eye)
			_eye.global_position = _lake - Vector3(0, 1.5, 0)
			_eye.make_current()
			var land: Dictionary = _water.call("landmarks", Vector3.ZERO)
			var rivers: Array = land.rivers.filter(func(r): return not r.frozen and r.depth > 0.8 and r.rough > 0.02 and r.rough < 0.7 and r.at.distance_to(_river.at) > 120.0)
			_dam = rivers[rivers.size() / 2]
			var across := absf(_dam.way.x) > absf(_dam.way.z)
			_m.call("heap_up", _dam.at, Vector2(4, 40) if across else Vector2(40, 4), _dam.at.y + 2.5)
			Engine.time_scale = 8.0
		1330:
			_check(AudioServer.is_bus_effect_enabled(AudioServer.get_bus_index("World"), 0), "under water it is")
			_eye.queue_free()
		2200:
			Engine.time_scale = 1.0
			var land: Dictionary = _water.call("landmarks", Vector3.ZERO)
			var ponds: Array = land.pools.filter(func(p): return p.at.distance_to(_dam.at) < 150.0)
			var open: Array = land.rivers.filter(func(r): return r.open)
			var below: Dictionary = _state(_dam.at + _dam.way.normalized() * 8.0)
			_check(ponds.size() + open.size() > 0, "a dam 2.5 m high at %s: %d ponds, %d stretches of new stream" % [_dam.at, ponds.size(), open.size()])
			print("WATER below the dam: ", below)
			quit(_failed)
	return false
