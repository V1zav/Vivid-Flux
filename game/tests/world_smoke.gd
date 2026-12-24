extends SceneTree
## World physics and reactions on the main scene (throwaway seed), headless:
##   Godot_console.exe --headless --fixed-fps 60 --path . -s res://tests/world_smoke.gd -- settings=user://smoke_settings.cfg
## Jump and double jump, gravity zones (lift, sideways pull), observer flight, footsteps and the
## marks they leave, weather accumulation, far terrain, settings menu, HUD modes.
## The settings argument is required: the test changes settings and must not touch the player's.
## Exit code = failed checks.

const TEST_SEED := 424242
const SETTINGS := "user://smoke_settings.cfg"

var _t := 0
var _failed := 0
var _m: Node
var _p: CharacterBody3D
var _steps: Array[Vector3] = []
var _y0 := 0.0
var _top := 0.0
var _zone: Node3D
var _mark := Vector3.ZERO

func _check(ok: bool, what: String) -> void:
	print("WORLD %s %s" % ["PASS" if ok else "FAIL", what])
	if not ok: _failed += 1

func _press(action: String, down := true) -> void:
	var e := InputEventAction.new()
	e.action = action
	e.pressed = down
	Input.parse_input_event(e)

func _initialize() -> void:
	if not OS.get_cmdline_user_args().has("settings=" + SETTINGS):
		push_error("run with -- settings=" + SETTINGS)
		quit(1)
		return
	DirAccess.remove_absolute(SETTINGS)
	var scene: Node = load("res://node_3d.tscn").instantiate()
	_m = scene.get_node("VividTerrainManager")
	_p = scene.get_node("VividPlayer")
	_m.set("seed", TEST_SEED)
	_m.set("verbose_logging", false)
	scene.get_node("VividWeather").set("forced", 0)
	root.add_child(scene)
	current_scene = scene
	_p.connect("footstep", func(at, _dir, _side): _steps.append(at))

func _add_zone(pull: Vector3, radius: float) -> void:
	_zone = ClassDB.instantiate("VividGravityZone")
	_zone.set("pull", pull)
	_zone.set("radius", radius)
	_zone.position = _p.global_position
	current_scene.add_child(_zone)

func _physics_process(_delta: float) -> bool:
	if _m == null: return true
	_t += 1
	_top = maxf(_top, _p.global_position.y)
	var weather := current_scene.get_node("VividWeather")
	var traces := current_scene.get_node("VividGroundTraces")
	var menu := _p.get_node("SettingsMenu") as CanvasLayer
	match _t:
		200:
			_check(_p.is_on_floor(), "player stands on the ground")
			_y0 = _p.global_position.y; _top = _y0
			_press("jump")
		202: _press("jump", false)
		290:
			_check(_p.is_on_floor() and _top - _y0 > 1.6 and _top - _y0 < 2.4, "jump height %.2f" % (_top - _y0))
			_top = _y0
			_press("jump")
		292: _press("jump", false)
		320: _press("jump")
		322: _press("jump", false)
		340: _press("jump") # third press in the air must do nothing
		342: _press("jump", false)
		450:
			_check(_p.is_on_floor() and _top - _y0 > 2.6 and _top - _y0 < 4.4, "double jump height %.2f" % (_top - _y0))
			_steps.clear()
			_press("move_forward")
		510:
			_press("move_forward", false)
			_check(_steps.size() >= 3, "footsteps while running: %d" % _steps.size())
			if _steps.size() > 0:
				_mark = _steps[-1]
				_check(traces.call("sample", _mark) > 0.5, "a footstep leaves a mark")
				_check(traces.call("sample", _mark + Vector3(3, 0, 3)) == 0.0, "untouched ground has none")
		560:
			_steps.clear()
			_y0 = _p.global_position.y
			_add_zone(Vector3(0, 2.0, 0), 30.0)
		680:
			_check(_p.global_position.y - _y0 > 2.0, "lifting zone lifts: %.2f" % (_p.global_position.y - _y0))
			_check(_p.up_direction.y > 0.99, "a gentle lift does not turn the view")
			_check(_steps.is_empty(), "floating leaves no footsteps")
			_zone.free()
			_add_zone(Vector3(9.8, 0, 0), 60.0)
		760:
			_check(_p.up_direction.x < -0.98 and _p.global_basis.y.x < -0.98, "body turns to a sideways pull %s" % _p.up_direction)
			_zone.free()
		860:
			_check(_p.up_direction.y > 0.99 and _p.global_basis.y.y > 0.99, "and back to the world's %s" % _p.up_direction)
			_p.call("set_observer", true)
			_check(_p.call("cast_magic") and _p.call("get_overload") > 30.0, "a cast heats the observer up")
			_y0 = _p.global_position.y
			_press("fly_down")
		920:
			_press("fly_down", false)
			_check(_p.global_position.y < _y0 - 20.0, "observer flies through the ground")
			_check(_p.call("get_overload") < 15.0, "and it cools down in flight")
			_press("debug_fly")
			_press("debug_unstuck")
		930:
			_check(not _p.call("is_observer"), "observer off by key")
			weather.set("forced", 2)
			Engine.time_scale = 8.0
		1100:
			Engine.time_scale = 1.0
			_check(weather.call("get_snow_cover") > 0.1, "snow piles up: %.2f" % weather.call("get_snow_cover"))
			weather.set("forced", 0)
			_press("toggle_mouse")
		1105:
			_check(menu.visible, "Esc opens settings")
			var slider: HSlider = menu.find_children("*", "HSlider", true, false)[0]
			slider.value = 0.55
			_check(is_equal_approx(_p.get("sensitivity"), 0.55), "sensitivity applies at once")
			_y0 = _p.global_position.y; _top = _y0
			_press("jump")
		1112:
			_press("jump", false)
			_check(_top - _y0 < 0.1, "menu holds the input")
			_press("toggle_mouse")
		1117:
			_check(not menu.visible, "Esc closes settings")
			_p.call("set_hud_mode", 2)
		1130:
			_check(not (_p.get_node("FPSLabel/Display") as Label).visible, "HUD hides")
			_p.call("set_hud_mode", 0)
		1140:
			_check((_p.get_node("FPSLabel/Display") as Label).visible, "HUD returns")
			DirAccess.remove_absolute(SETTINGS)
			# last: a worker builds it in real time, and frames here run ahead of the clock
			var far := _m.get_node_or_null("FarTerrain") as MeshInstance3D
			_check(far != null and far.mesh != null and far.mesh.get_aabb().size.x > 1500.0, "far terrain covers the horizon")
			quit(_failed)
	return false
