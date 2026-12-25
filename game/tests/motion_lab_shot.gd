extends SceneTree
## The workshop of motions under real clicks and keys, and pictures of it.
## SIZE=1600x900 bash tools/play.sh -s res://tests/motion_lab_shot.gd   -> logs/lab/*.png, exit code = failures

var lab: Control
var failed := 0


func _initialize() -> void:
	DirAccess.make_dir_recursive_absolute("res://logs/lab")
	lab = load("res://tools/motion_lab/motion_lab.tscn").instantiate()
	root.add_child(lab)
	await _wait(2.5) # the first picture waits for the shaders
	_check("a motion plays from the start", lab._plays and lab.chain.links.size() == 1)
	await _shot("1_alone")
	_click(await _place_of("vela/uppercut"))
	await _wait(0.2)
	_check("a click shows it", lab.chain.links[0].clip.title == "uppercut" and lab.chain != lab._own)
	for key: String in ["vela/jab", "vela/uppercut", "vela/push_kick", "vela/hook"]:
		_click(await _place_of(key), true)
		await _wait(0.1)
	_check("double clicks make a chain", lab.chain == lab._own and lab._own.links.map(func(l): return l.clip.title) == ["jab", "uppercut", "push_kick", "hook"])
	_check("cut as in a fight", lab._own.links[0].to < lab._own.links[0].clip.length)
	await _shot("2_chain")
	_key(KEY_SPACE)
	await _wait(0.1)
	var t: float = lab._time
	_check("space stops", not lab._plays)
	for i in 3: _key(KEY_RIGHT)
	await _wait(0.1)
	_check("arrows step by a frame", absf(lab._time - (roundf(t * 60.0) + 3) / 60.0) < 0.001)
	var strip: Rect2 = lab._strip.get_global_rect()
	_click(strip.position + strip.size * Vector2(0.45, 0.6))
	await _wait(0.1)
	_check("the strip winds and picks", absf(lab._time / lab.chain.length - 0.45) < 0.01 and lab._chosen == lab.chain.find(lab._time))
	lab._fields.speed.value = 50
	lab._fields.mirrored.button_pressed = true
	_check("numbers reach the motion", lab.chain.links[lab._chosen].speed == 0.5 and lab.chain.links[lab._chosen].mirrored)
	await _shot("3_picked")
	lab._name.text = "_trial"
	lab._save_chain()
	var was: float = lab._own.length
	lab._own.links.clear()
	_click(await _place_of("цепочка/_trial"), true)
	await _wait(0.1)
	_check("saved and opened again", lab.chain == lab._own and lab._own.links.size() == 4 and absf(lab._own.length - was) < 0.001 and lab._name.text == "_trial")
	_click(await _place_of("цепочка/Раз-два-три"), true)
	await _wait(0.1)
	lab._save_chain()
	_check("saved over, the group stays", lab.Chain.saved("_trial").group == "Мои" and lab.Chain.saved("_trial").links.size() == 7)
	_check("a chain after a chain", lab._own.links.size() == 7 and lab._own.links[6].part == "Раз-два-три")
	DirAccess.remove_absolute(lab.Chain.SAVES + "_trial.json")
	_click(await _place_of("цепочка/Танец, всё вместе"))
	await _wait(0.1)
	_check("a click plays a chain of chains", lab._plays and lab.chain != lab._own and lab.chain.links.size() == 19)
	lab._pause(true)
	lab._wind(4.95)
	await _wait(0.1)
	_check("nothing sticks out of the window", lab._row.get_global_rect().end.x <= lab.size.x + 1.0)
	await _shot("5_chain_of_chains")
	if lab.clips.has("записи/dodge_a"):
		lab._show_alone(lab.clips["записи/dodge_a"])
		lab._set_rate(0.5)
		await _wait(0.1)
		var from: float = lab._time
		var clock := Time.get_ticks_usec()
		await _wait(1.0)
		var seen: float = (lab._time - from) / ((Time.get_ticks_usec() - clock) * 1e-6)
		_check("half the speed is half the speed (%.3f)" % seen, absf(seen - 0.5) < 0.03)
		await _shot("4_recording")
	print("[TEST] motion lab window: ", failed, " failed, ", Engine.get_frames_per_second(), " frames a second")
	quit(failed)


func _place_of(key: String) -> Vector2:
	var item: TreeItem = lab._tree.get_root()
	while item and item.get_metadata(0) != key: item = item.get_next_in_tree()
	lab._tree.scroll_to_item(item, true)
	await _wait(0.1)
	var at: Vector2 = lab._tree.get_item_area_rect(item, 0).get_center() # counted from what is scrolled into view
	_check("%s is where the list says" % key, lab._tree.get_item_at_position(at) == item)
	return lab._tree.global_position + at


func _click(at: Vector2, twice := false) -> void:
	for double: bool in [false, true] if twice else [false]:
		for down: bool in [true, false]:
			var e := InputEventMouseButton.new()
			e.button_index = MOUSE_BUTTON_LEFT; e.pressed = down; e.double_click = double and down; e.position = at; e.global_position = at
			e.button_mask = MOUSE_BUTTON_MASK_LEFT if down else 0
			root.push_input(e)


func _key(code: Key) -> void:
	for down: bool in [true, false]:
		var e := InputEventKey.new()
		e.keycode = code; e.physical_keycode = code; e.pressed = down
		root.push_input(e)


func _wait(s: float) -> void: await create_timer(s, true, false, true).timeout


func _shot(n: String) -> void:
	await RenderingServer.frame_post_draw
	root.get_texture().get_image().save_png("res://logs/lab/" + n + ".png")


func _check(what: String, good: bool) -> void:
	if not good: failed += 1
	print("[TEST] motion lab window: ", "ok   " if good else "FAIL ", what)
