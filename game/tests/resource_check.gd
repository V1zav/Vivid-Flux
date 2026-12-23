extends SceneTree
## Loads every .tscn / .tres / .res under res:// (and instantiates every scene) to catch broken
## UIDs, missing ext_resources and scripts that fail to attach — the damage a hand-edited
## .tscn/.tres does. Instances are freed without entering the tree (no _ready side effects).
##   Godot_console.exe --headless --path . -s res://tests/resource_check.gd
## Exit code = number of failures. One "RESCHECK" line per failure plus a summary.

var _fail := 0
var _ok := 0

func _initialize() -> void:
	_scan("res://")
	print("RESCHECK done: %d ok, %d failed" % [_ok, _fail])
	quit(_fail)

func _scan(dir_path: String) -> void:
	var dir := DirAccess.open(dir_path)
	if dir == null:
		return
	for d in dir.get_directories():
		if d.begins_with(".") or d in ["logs", "bin", "addons"]:
			continue
		_scan(dir_path.path_join(d))
	for f in dir.get_files():
		var ext := f.get_extension()
		if ext in ["tscn", "tres", "res"]:
			_check(dir_path.path_join(f), ext == "tscn")

func _check(path: String, is_scene: bool) -> void:
	var res := ResourceLoader.load(path, "", ResourceLoader.CACHE_MODE_IGNORE)
	if res == null:
		_fail += 1
		print("RESCHECK FAIL load ", path)
		return
	if is_scene:
		var inst: Node = (res as PackedScene).instantiate()
		if inst == null:
			_fail += 1
			print("RESCHECK FAIL instantiate ", path)
			return
		inst.free()
		for i in 4: # the freed memory gets used again: a teardown that touches the dead falls here (FREE-UNSEEN)
			(res as PackedScene).instantiate().free()
	_ok += 1
