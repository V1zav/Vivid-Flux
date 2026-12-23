extends Node3D
## Enemy laboratory (F6): a pack, a guard in a walled pocket, an ambush, a second pack that waits
## for room in the threat budget. When everybody is dead, all of them come back after a pause.

const PAUSE := 5.0

@export var refill := true
var _quiet := 0.0

func _physics_process(delta: float) -> void:
	var director := $VividEnemyDirector as VividEnemyDirector
	var left := 0
	for p in director.describe_points():
		left += p.left
	_quiet = _quiet + delta if left == 0 else 0.0
	if refill and _quiet > PAUSE:
		_quiet = 0.0
		director.reset()
