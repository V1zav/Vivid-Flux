extends SceneTree
## Headless smoke test for terrain edits (EDIT-REV / WORKER-ID / EDIT-PERSIST).
##
## Run twice from the game/ folder:
##   Godot_console.exe --headless --path . -s res://tests/edit_persist_smoke.gd -- carve
##   Godot_console.exe --headless --path . -s res://tests/edit_persist_smoke.gd -- verify
##   Godot_console.exe --headless --path . -s res://tests/edit_persist_smoke.gd -- cleanup
##
## carve:  loads the main scene on a throwaway seed, waits for terrain, fires several brushes in
##         consecutive frames (so later hits land while earlier remeshes are still in flight),
##         then quits. Shutdown must save the cuts.
## verify: reloads the same seed; the cut chunks must report "[EDIT-PERSIST] restored".
## cleanup: deletes the throwaway world folder (no scene is loaded, so nothing re-creates it).
## teleport: terrain regression check (CLAUDE.md §2): jumps the player 300 units back and forth
##          every 60 frames, carving right before each hop, so carved chunks are evicted with
##          meshing workers in flight (must save) and re-streamed on the way back (must restore).
##          Pass = clean exit (no signal 11, no hang) and no [E] lines in the log.
## Results go to logs/vividflux.log (grep EDIT-PERSIST / SMOKE). Exit code 0 = ran to the end.

const TEST_SEED := 424242
const WARMUP_FRAMES := 240
const SETTLE_FRAMES := 120

var _mode := "carve"
var _frame := 0
var _manager: Node = null
var _player: Node3D = null
var _brushes_left := 0

func _initialize() -> void:
	var args := OS.get_cmdline_user_args()
	if args.size() > 0:
		_mode = args[0]
	if _mode == "cleanup":
		var removed := _remove_tree("user://saves/worlds/world_%d" % TEST_SEED)
		print("SMOKE cleanup: removed %d file(s)" % removed)
		quit(0)
		return
	var main_path: String = ProjectSettings.get_setting("application/run/main_scene")
	var scene: Node = load(main_path).instantiate()
	_manager = _find_by_class(scene, "VividTerrainManager")
	if _manager == null:
		push_error("SMOKE: no VividTerrainManager in main scene")
		quit(2)
		return
	_manager.set("seed", TEST_SEED)
	_manager.set("verbose_logging", true)
	root.add_child(scene)
	_player = _find_by_class(scene, "VividPlayer") as Node3D

func _process(_delta: float) -> bool:
	_frame += 1
	if _mode == "carve":
		if _frame == WARMUP_FRAMES:
			_brushes_left = 4
		if _brushes_left > 0:
			var at := _player.global_position if _player else Vector3.ZERO
			at += Vector3(1.5 * (4 - _brushes_left), -1.0, 0.0)
			_manager.call("deform_sphere", at, 3.0)
			_brushes_left -= 1
		if _frame == WARMUP_FRAMES + SETTLE_FRAMES:
			quit(0)
	elif _mode == "teleport":
		# 60-frame dwell: let chunks stream in, carve a burst, carve once more on the very frame
		# before the hop (that remesh is still in flight when its chunk is evicted), then hop.
		var t := _frame - WARMUP_FRAMES
		if t >= 0 and _player:
			var phase := t % 60
			if (phase >= 40 and phase <= 43) or phase == 59:
				_manager.call("deform_sphere", _player.global_position + Vector3(phase - 41, -1, 0), 2.5)
			if phase == 59:
				var hop := 300.0 if (t / 60) % 2 == 0 else -300.0
				_player.global_position += Vector3(hop, 0.0, hop * 0.5)
		if t == 600:
			quit(0)
	elif _frame == WARMUP_FRAMES:
		quit(0)
	return false

func _remove_tree(path: String) -> int:
	var removed := 0
	var dir := DirAccess.open(path)
	if dir == null:
		return 0
	for f in dir.get_files():
		if dir.remove(f) == OK:
			removed += 1
	for d in dir.get_directories():
		removed += _remove_tree(path.path_join(d))
	DirAccess.remove_absolute(path)
	return removed

func _find_by_class(node: Node, cls: String) -> Node:
	if node.get_class() == cls or node.is_class(cls):
		return node
	for c in node.get_children():
		var hit := _find_by_class(c, cls)
		if hit:
			return hit
	return null
