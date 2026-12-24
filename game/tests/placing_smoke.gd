extends SceneTree
## Placing a wall and the crosshair, in scenes/levels/spell_lab.tscn: the ghost stands where the
## look meets the ground, the wall stands where the ghost was, a tap repeats the last place, RMB
## cancels, a wall stands along the body's up. All through input actions.
##   Godot_console.exe --headless --fixed-fps 60 --path . -s res://tests/placing_smoke.gd -- settings=user://smoke_settings.cfg
##   ... -- shot   (rendered, no --headless) also saves logs/placing.png
## Exit code = number of failed checks.

var _player: CharacterBody3D
var _cam: Camera3D
var _failed := 0
var _beams := 0

func _initialize() -> void:
	var lab: Node3D = load("res://scenes/levels/spell_lab.tscn").instantiate()
	root.add_child(lab)
	current_scene = lab
	_player = lab.get_node("VividPlayer")
	_player.connect("magic_beam", func(_a, _b, _c, _d, _e): _beams += 1)
	_run()

func _run() -> void:
	_cam = await _ready_camera()
	var cross: Control = _player.get_node("Minimap/Crosshair")
	_check(not cross.is_on_target(), "crosshair: nobody at the look")
	for i in 20:
		if cross.is_on_target():
			break
		await _look("look_down", 1)
		await _ticks(4)
	_check(cross.is_on_target(), "crosshair: ringed over a target")
	_key("cast")
	await _ticks(2)
	_check(_beams == 1 and not cross.is_ready_to_cast(), "crosshair: faint between casts")
	await _ticks(60)

	# Hold: the ghost follows the look, the wheel turns it.
	_beams = 0
	_press("cast_wall", true)
	await _look("look_down", 5)
	await _ticks(15)
	var ghost: Node3D = _player.get_node_or_null("WallGhost")
	_check(ghost != null and ghost.visible and _walls().is_empty(), "hold: a ghost and no wall yet")
	if ghost == null:
		return _done()
	_check(_flat(ghost.global_position - _seen()).length() < 0.15, "hold: it stands where the look meets the ground (%s / %s)" % [ghost.global_position, _seen()])
	_key("place_up")
	_key("place_up")
	await _ticks(3)
	_check(absf(absf(_turn(ghost)) - 30.0) < 0.5, "wheel: two steps are 30 degrees (%.1f)" % _turn(ghost))
	if OS.get_cmdline_user_args().has("shot"):
		root.get_viewport().get_texture().get_image().save_png("res://logs/placing.png")
	var shown := ghost.global_transform
	var away := _flat(ghost.global_position - _player.global_position).length()
	_press("cast_wall", false)
	await _ticks(2)
	_check(_walls().size() == 1 and _walls()[0].global_transform.is_equal_approx(shown), "release: the wall is where the ghost was")
	_check(not ghost.visible, "release: the ghost is gone")
	await _ticks(400) # the wall expires, the overload vents

	# Tap: the same distance and turn, wherever the look is now.
	await _look("look_up", 8)
	await _look("look_right", 10)
	await _ticks(3)
	_key("cast_wall")
	await _ticks(2)
	_check(_walls().size() == 1, "tap: a wall at once")
	if _walls().size() == 1:
		var wall := _walls()[0]
		_check(absf(_flat(wall.global_position - _player.global_position).length() - away) < 0.05 and absf(absf(_turn(wall)) - 30.0) < 0.5,
			"tap: distance and turn of the last wall")
	await _ticks(400)

	# Shift + wheel: nearer than the look. Then cancel.
	_press("cast_wall", true)
	await _ticks(15)
	var before := _flat(ghost.global_position - _player.global_position).length()
	Input.action_press("sprint")
	for i in 4:
		_key("place_down")
	await _ticks(3)
	Input.action_release("sprint")
	_check(absf(before - _flat(ghost.global_position - _player.global_position).length() - 2.0) < 0.1, "shift + wheel: four steps are 2 m nearer")
	_beams = 0
	_key("cast")
	await _ticks(2)
	_press("cast_wall", false)
	await _ticks(20)
	_check(_walls().is_empty() and _beams == 0 and not ghost.visible, "cancel: no wall, no beam, no ghost")

	# A menu drops what was being placed.
	_press("cast_wall", true)
	await _ticks(15)
	_key("toggle_mouse")
	await _ticks(3)
	_check(not ghost.visible and not cross.visible, "menu: the ghost and the crosshair are gone")
	_press("cast_wall", false)
	_key("toggle_mouse")
	await _ticks(20)
	_check(_walls().is_empty() and cross.visible, "menu: nothing is cast after it")

	# Under a slanted pull the wall stands along the body, not along world Y.
	var up := Vector3(0.3, 1.0, 0.0).normalized()
	_player.up_direction = up
	_player.call("cast_wall")
	_player.up_direction = Vector3.UP
	_check(_walls().size() == 1 and _walls()[0].global_transform.basis.y.is_equal_approx(up), "slanted pull: the wall stands along the body's up")
	_done()

func _done() -> void:
	print("PLACING: %d failed" % _failed)
	quit(_failed)

func _ready_camera() -> Camera3D:
	await _ticks(60)
	Input.mouse_mode = Input.MOUSE_MODE_CAPTURED
	return _player.find_child("PlayerCamera", true, false)

# Where the middle of the screen meets the floor of the lab.
func _seen() -> Vector3:
	var q := PhysicsRayQueryParameters3D.create(_cam.global_position, _cam.global_position - _cam.global_basis.z * 60.0, 2)
	return _player.get_world_3d().direct_space_state.intersect_ray(q).get("position", Vector3.INF)

func _turn(wall: Node3D) -> float:
	return rad_to_deg(_flat(-_cam.global_basis.z).signed_angle_to(-wall.global_basis.z, Vector3.UP))

func _walls() -> Array[Node]:
	return current_scene.find_children("*", "VividMagicWall", true, false)

func _flat(v: Vector3) -> Vector3:
	return Vector3(v.x, 0, v.z)

func _press(action: String, down: bool) -> void:
	var e := InputEventAction.new()
	e.action = action
	e.pressed = down
	Input.parse_input_event(e)

func _key(action: String) -> void:
	_press(action, true)
	_press(action, false)

func _look(action: String, ticks: int) -> void:
	Input.action_press(action)
	await _ticks(ticks)
	Input.action_release(action)

func _ticks(n: int) -> void:
	for i in n:
		await physics_frame

func _check(ok: bool, what: String) -> void:
	if not ok:
		_failed += 1
	print("PLACING %s %s" % ["PASS" if ok else "FAIL", what])
