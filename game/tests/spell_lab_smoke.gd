extends SceneTree
## SPELL-OPTICS end to end, in scenes/levels/spell_lab.tscn: conjure a wall of each element, fire
## the Light beam into it, check the path (magic_beam segments) and who was hit. Then filter schemes
## without a wall, the workbench and the input buffer, and an enemy swinging at a wall.
##   Godot_console.exe --headless --fixed-fps 60 --path . -s res://tests/spell_lab_smoke.gd
##   ... -- shot   (rendered, no --headless) also saves logs/lab_<element>.png
## Exit code = number of failed checks.

const LIGHT := 0
const INFERNO := 1
const TIDE := 2
const SQUALL := 3
const MONOLITH := 4
const WARMUP := 60
const PERIOD := 480          # frames per element: the wall (6 s) expires and overload vents
const FIRE_AT := 30          # frames after the wall
const NAMES := ["light", "inferno", "tide", "squall", "monolith"]

var _lab: Node3D
var _player: Node3D
var _frame := 0
var _failed := 0
var _shot := false
var _segments: Array[Dictionary] = []
var _hp := {}

func _initialize() -> void:
	_shot = OS.get_cmdline_user_args().has("shot")
	_lab = load("res://scenes/levels/spell_lab.tscn").instantiate()
	root.add_child(_lab)
	current_scene = _lab # cast_wall adds the wall to the current scene
	_player = _lab.get_node("VividPlayer")
	_player.connect("magic_beam", func(from, to, element, segment, impact):
		_segments.append({from = from, to = to, element = element, segment = segment, impact = impact}))

func _physics_process(_delta: float) -> bool:
	_frame += 1
	var t := _frame - WARMUP
	if t < 0:
		return false
	var element := t / PERIOD
	if element == NAMES.size():
		_filters(t % PERIOD)
		return false
	if element == NAMES.size() + 1:
		_workbench_and_buffer(t % PERIOD)
		return false
	if element == NAMES.size() + 2:
		_enemy_and_wall(t % PERIOD)
		return false
	if element > NAMES.size():
		print("SPELL LAB: %d failed" % _failed)
		quit(_failed)
		return false
	match t % PERIOD:
		0:
			_player.set("cast_element", element)
			_player.call("cast_wall")
		FIRE_AT:
			_segments.clear()
			for d in _lab.find_children("Dummy*", "VividEnemy", false):
				_hp[d.name] = d.get_hp()
			_player.set("cast_element", LIGHT)
			# Aim at the middle of the centre dummy; for the lens, off its centre to the right.
			var cam := _player.find_child("PlayerCamera", true, false) as Camera3D
			cam.look_at(Vector3(6.0 if element == SQUALL else 0.0, 0.9, -12.0), Vector3.UP)
			_player.call("cast_magic")
			_verify(element)
		FIRE_AT + 4:
			if _shot:
				root.get_viewport().get_texture().get_image().save_png("res://logs/lab_%s.png" % NAMES[element])
	return false

# Plain, Shatter, Focus, Shatter + Focus: one shot each, far enough apart to stay under the cap.
func _filters(t: int) -> void:
	if t % 110 != 0 or t / 110 >= 4:
		return
	var i := t / 110
	var shatter: Resource = _player.get("filters")[0]
	var focus: Resource = _player.get("filters")[1]
	var burn: Resource = _player.get("filters")[2]
	_segments.clear()
	for d in _lab.find_children("Dummy*", "VividEnemy", false):
		_hp[d.name] = d.get_hp()
	_player.set("equipped_filters", [[], [shatter], [focus], [shatter, focus]][i])
	(_player.find_child("PlayerCamera", true, false) as Camera3D).look_at(Vector3(0.0, 0.9, -12.0), Vector3.UP)
	_player.call("cast_magic")
	_check(_segments.size() == [1, 3, 1, 3][i] and is_equal_approx(_lost("DummyCentre"), [18.0, 9.0, 32.4, 16.2][i]),
		"scheme %s (segments %d, lost %.1f)" % [_player.call("get_scheme").filter_name, _segments.size(), _lost("DummyCentre")])
	if i == 3:
		_check(not _player.call("equip_filter", burn) and _player.get("equipped_filters").size() == 2, "a full scheme refuses a third part")

func _press(action: String) -> void:
	for down in [true, false]:
		var e := InputEventAction.new()
		e.action = action
		e.pressed = down
		Input.parse_input_event(e)

func _workbench_and_buffer(t: int) -> void:
	var bench := _player.get_node("Workbench") as CanvasLayer
	match t:
		0:
			_player.set("equipped_filters", [])
			_segments.clear()
			_press("workbench")
		5:
			_check(bench.visible, "workbench opens")
			var button: Button = bench.find_children("*", "Button", true, false).filter(func(b): return b.text.begins_with("Shatter"))[0]
			button.button_pressed = true
			_press("cast")
		8:
			if _shot:
				root.get_viewport().get_texture().get_image().save_png("res://logs/lab_workbench.png")
		10:
			_check(_player.call("get_scheme").filter_name == "Shatter" and _segments.is_empty(), "a part goes in, the click is not a cast")
			_press("toggle_mouse")
		15:
			_check(not bench.visible, "workbench closes")
			_player.set("equipped_filters", [])
			_press("cast")
		21: # 0.1 s after the first beam, the cadence is 0.25 s
			_press("cast")
		24:
			_check(_segments.size() == 1, "second cast waits for the cadence (%d)" % _segments.size())
		40:
			_check(_segments.size() == 2, "input buffer fires it once (%d)" % _segments.size())

func _enemy_and_wall(t: int) -> void:
	match t:
		0:
			_hp.player = _player.call("get_hp")
			var wall := ClassDB.instantiate("VividMagicWall") as Node3D
			wall.set("lifetime", 1.5)
			wall.position = Vector3(0, 1.5, -1.2)
			_lab.add_child(wall)
			var enemy := ClassDB.instantiate("VividEnemy") as Node3D
			enemy.set("move_speed", 0.0)
			enemy.position = Vector3(0, 0.05, -2.3)
			_lab.add_child(enemy)
		88:
			_check(_player.call("get_hp") == _hp.player, "enemy cannot hit through a wall")
		160:
			_check(_player.call("get_hp") < _hp.player, "enemy hits once the wall is gone")

func _lost(dummy: String) -> float:
	return _hp[dummy] - _lab.get_node(dummy).get_hp()

func _dir(i: int) -> Vector3:
	return (_segments[i].to - _segments[i].from).normalized() if i < _segments.size() else Vector3.ZERO

func _check(ok: bool, what: String) -> void:
	if not ok:
		_failed += 1
	print("LAB %s %s" % ["PASS" if ok else "FAIL", what])

func _verify(element: int) -> void:
	var n := _segments.size()
	var info := " (segments %d, lost C/L/R %.0f/%.0f/%.0f)" % [n, _lost("DummyCentre"), _lost("DummyLeft"), _lost("DummyRight")]
	if element == LIGHT:
		var p := _player.global_position
		_check(Vector2(p.x, p.z).length() < 0.05, "wall does not shove the caster at the origin %s" % p)
	match element:
		LIGHT:
			_check(n == 1 and _lost("DummyCentre") == 0.0, "light blocks" + info)
		INFERNO:
			_check(n == 2 and _segments[1].element == INFERNO and _lost("DummyCentre") == 27.0, "inferno ignites" + info)
		TIDE:
			_check(n == 4 and _lost("DummyCentre") == 9.0 and _lost("DummyLeft") == 9.0 and _lost("DummyRight") == 9.0, "tide splits" + info)
		SQUALL:
			_check(n == 2 and _dir(1).x > _dir(0).x + 0.2, "squall bends outwards" + info)
		MONOLITH:
			_check(n == 2 and _dir(1).z > 0.9 and _lost("DummyCentre") == 0.0, "monolith reflects" + info)
