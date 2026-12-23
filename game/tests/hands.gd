extends RefCounted
## A rendered test opens in the background (tools/play.sh). Whoever clicks on its window gets the
## character: from then on the test must not move it, see `taken`.

var taken := false

func _init(p_root: Window, p_player: Node, p_on_taken := Callable()) -> void:
	p_root.window_input.connect(func(e: InputEvent):
		if taken or not (e is InputEventMouseButton and e.pressed): return
		taken = true
		p_root.unfocusable = false
		p_root.grab_focus()
		p_player.set_process_input(true)
		Input.mouse_mode = Input.MOUSE_MODE_CAPTURED
		if p_on_taken.is_valid(): p_on_taken.call())
