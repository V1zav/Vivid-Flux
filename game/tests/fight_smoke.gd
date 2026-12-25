extends SceneTree
## Controls of the fists through real presses: button + direction + hold + position, guard, parry, cancels. Exit code = failed checks:
##   Godot_console.exe --headless --fixed-fps 60 --path . -s res://tests/fight_smoke.gd
##   bash tools/play.sh -s res://tests/fight_smoke.gd -- film [block parry heavy duck dodge chain feint uppercut elbow knee push spin backfist string]   -> logs/fight/*.png

const TICK := 1.0 / 60.0

var _failed := 0
var _scene: Node
var _player: CharacterBody3D
var _vela: Node3D
var _began: Array[String] = []
var _loaded: Array[String] = []
var _landed: Array = []
var _met: Array[int] = []

func _initialize() -> void:
	_scene = load("res://scenes/levels/enemy_lab.tscn").instantiate()
	_scene.refill = false
	(_scene.get_node("VividEnemyDirector") as VividEnemyDirector).threat_budget = 0
	_player = _scene.get_node("VividPlayer")
	_vela = Node3D.new()
	_vela.set_script(load("res://characters/vela/vela.gd"))
	_vela.name = "Vela"
	_player.add_child(_vela)
	root.add_child(_scene)
	current_scene = _scene
	_player.speed = 5.0
	_player.strike_started.connect(func(move): _began.append(move.display_name))
	_player.strike_loaded.connect(func(move): _loaded.append(move.display_name))
	_player.strike_landed.connect(func(move, _at, push, _balance): _landed.append([move.display_name, push.length()]))
	_player.blow_met.connect(func(end, _at, _push): _met.append(end))
	await _ticks(40)
	if OS.get_cmdline_user_args().has("film"):
		await _film()
	else:
		await _moves()
		await _positions()
		await _cancels()
		await _reach(1.7)
		await _reach(1.4)
		await _flow()
		await _dodges()
		await _guard()
	print("FIGHT: %d failed" % _failed)
	quit(_failed)

func _check(ok: bool, what: String) -> void:
	print("FIGHT %s %s" % ["PASS" if ok else "FAIL", what])
	if not ok: _failed += 1

func _ticks(n: int) -> void:
	for i in n: await physics_frame

func _key(action: StringName, down: bool) -> void:
	var e := InputEventAction.new()
	e.action = action
	e.pressed = down
	Input.parse_input_event(e)

func _tap(action: StringName) -> void:
	_key(action, true)
	await _ticks(2)
	_key(action, false)

func _rest() -> void:
	for action: StringName in [&"attack", &"kick", &"shove", &"block", &"dash", &"move_left", &"move_right", &"move_forward", &"move_back", &"sprint"]:
		_key(action, false)
	await _ticks(110) # the longest blow and the time a position lasts
	_player.velocity = Vector3.ZERO
	_player.global_position = Vector3(0, 0.95, 10)
	_player.rotation = Vector3.ZERO
	await _ticks(2)
	_began.clear()
	_loaded.clear()
	_landed.clear()
	_met.clear()

func _beast(away: float, attacks := false) -> VividEnemy:
	var e := VividEnemy.new()
	e.data = load("res://resources/enemies/inugami.tres")
	e.enable_attack = attacks
	e.max_hp = 100000.0
	e.position = Vector3(0, 0.05, 10.0 - away)
	e.rotation.y = PI
	_scene.add_child(e)
	return e

## What each press gives (COMBAT 4), with the keys a player has.
func _moves() -> void:
	var rows := [[&"attack", &"", "Jab", "Power straight"], [&"attack", &"move_forward", "Lunge", ""], [&"attack", &"move_back", "Uppercut", ""], [&"attack", &"move_left", "Hook", "Elbow"],
		[&"kick", &"", "Push kick", "Axe kick"], [&"kick", &"move_forward", "Knee", ""], [&"kick", &"move_back", "Sweep", ""], [&"kick", &"move_right", "Roundhouse", "Spinning kick"], [&"shove", &"", "Shove", ""]]
	for row in rows:
		for hold: bool in [false, true]:
			await _rest()
			if row[1]: _key(row[1], true)
			await _ticks(3)
			_key(row[0], true)
			await _ticks(40 if hold else 4)
			_key(row[0], false)
			await _ticks(2)
			var ok: bool = _began.size() > 0 and _began[0] == row[2] and (_loaded == ([row[3]] as Array[String]) if hold and row[3] else _loaded.is_empty())
			_check(ok, "%s %s%s: %s %s" % [row[0], row[1], " held" if hold else "", _began, _loaded])
	# a loaded blow comes later and is heavier
	var got := {}
	for hold: bool in [false, true]:
		await _rest()
		var e := _beast(1.9)
		await _ticks(12)
		_key(&"attack", true)
		var t := 0
		while t < 60 and _landed.is_empty():
			await physics_frame
			t += 1
			if t == 4 and not hold: _key(&"attack", false)
		got[hold] = [t * TICK, _landed[0][1] if _landed else 0.0]
		e.queue_free()
	_check(got[false][0] < 0.21 and got[true][0] - got[false][0] > 0.15 and got[true][1] > 2.5 * got[false][1], "tapped it lands after %.2f s with %.0f N*s, held after %.2f s with %.0f" % [got[false][0], got[false][1], got[true][0], got[true][1]])

## Where the last move or step left her decides what the button alone gives (COMBAT 3).
func _positions() -> void:
	var rows := [[&"move_forward", &"attack", "Jab"], [&"move_forward", &"kick", "Knee"], [&"move_back", &"attack", "Lunge"], [&"move_back", &"kick", "Roundhouse"],
		[&"move_left", &"attack", "Hook"], [&"move_right", &"attack", "Jab"], [&"move_right", &"kick", "Roundhouse"], [&"", &"attack", "Uppercut"], [&"", &"kick", "Sweep"]]
	for row in rows:
		await _rest()
		var from := _player.global_position
		if row[0]: _key(row[0], true)
		await _ticks(2)
		_key(&"dash", true) # the direction stays down, as a player's finger does
		await _ticks(10)
		var went := (_player.global_position - from).length()
		await _tap(row[1])
		await _ticks(6)
		_check(_began == ([row[2]] as Array[String]) and (went > 2.0 if row[0] else went < 0.1), "dodge %s, then %s: %s, she went %.1f m" % [row[0], row[1], _began, went])
	# the same key counts again when it is pressed anew ..
	await _rest()
	_key(&"move_forward", true); await _ticks(2); _key(&"dash", true); await _ticks(10); _key(&"dash", false)
	_key(&"move_forward", false); await _ticks(2); _key(&"move_forward", true); await _ticks(2)
	await _tap(&"attack"); await _ticks(4)
	_check(_began == (["Lunge"] as Array[String]), "forward pressed anew after a dodge: %s" % [_began])
	# .. or when the body is back in its stance
	await _rest()
	_key(&"move_forward", true); await _ticks(2); _key(&"dash", true); await _ticks(75)
	await _tap(&"attack"); await _ticks(4)
	_check(_began == (["Lunge"] as Array[String]), "forward held on at a run, a second later: %s" % [_began])
	# after a spin the button alone gives the moves that nothing else gives
	for pair in [[&"attack", "Backfist"], [&"kick", "Back kick"]]:
		await _rest()
		_key(&"move_left", true); await _ticks(2); _key(&"kick", true); await _ticks(35); _key(&"kick", false); _key(&"move_left", false)
		await _ticks(12)
		_key(pair[0], true); await _ticks(4); _key(pair[0], false); await _ticks(20)
		_check(_began.back() == pair[1], "after the spinning kick %s: %s %s" % [pair[0], _began, _loaded])
	# a blow out of the dodge carries its speed
	await _rest()
	for away: float in [3.4, 4.2]:
		await _rest()
		var e := _beast(away)
		await _ticks(12)
		_key(&"move_forward", true); await _ticks(2); _key(&"dash", true); _key(&"attack", true); await _ticks(3); _key(&"attack", false)
		await _ticks(24)
		_check(_landed.size() == 1 and _landed[0][1] > 25.0, "dodge and jab together reach a beast %.1f m away: %s" % [away, _landed])
		e.queue_free()

func _cancels() -> void:
	# wind-up -> guard: nobody is hit
	await _rest()
	var e := _beast(1.9)
	await _ticks(12)
	_key(&"attack", true); await _ticks(4); _key(&"attack", false); _key(&"block", true); await _ticks(2)
	_check(_player.is_guarding() and _player.get_attack_phase() == 0, "the wind-up turns into the guard at once")
	await _ticks(30)
	_check(_landed.is_empty(), ".. and the blow never comes")
	# the blow itself does not stop, the guard comes right after it
	await _rest()
	e.global_position = Vector3(0, 0.05, 8.1)
	_key(&"attack", true); await _ticks(2); _key(&"attack", false)
	while _player.get_attack_phase() != 2: await physics_frame
	_key(&"block", true); await _ticks(1)
	var during: bool = _player.is_guarding()
	var t := 0
	while not _player.is_guarding() and t < 30:
		await physics_frame
		t += 1
	_check(not during and _landed.size() == 1 and t < 9, "a block pressed in the blow waits for its end (%d ticks), the blow lands: %d" % [t, _landed.size()])
	# held through the next blow it comes back by itself
	await _tap(&"attack")
	await _ticks(20)
	_check(_began.size() == 2 and _player.is_guarding(), "a blow out of the guard, then the guard again")
	e.queue_free()
	# feint: another button in the wind-up
	await _rest()
	_key(&"move_left", true); await _ticks(1)
	_key(&"kick", true); await _ticks(5); _key(&"kick", false); _key(&"attack", true); await _ticks(3); _key(&"attack", false)
	_check(_began == (["Roundhouse", "Hook"] as Array[String]), "feint: %s" % [_began])
	# recovery -> the next blow, half way back; recovery -> dodge, at once
	await _rest()
	_key(&"attack", true); await _ticks(2); _key(&"attack", false)
	t = 2
	while _began.size() < 2 and t < 60:
		if t % 4 == 0: _key(&"attack", true)
		elif t % 4 == 2: _key(&"attack", false)
		await physics_frame
		t += 1
	_check(t * TICK > 0.28 and t * TICK < 0.38, "the next jab begins %.2f s after the first, a whole one lasts 0.47" % (t * TICK))
	await _rest()
	_key(&"move_left", true); await _ticks(1); await _tap(&"kick")
	while _player.get_attack_phase() != 3: await physics_frame
	var from := _player.global_position
	_key(&"dash", true); await _ticks(10)
	_check(_player.global_position.distance_to(from) > 2.0 and _player.get_attack_phase() == 0, "a dodge out of the recovery of a kick: %.1f m" % _player.global_position.distance_to(from))

## A beast that stands before her is within reach of every blow, the short ones step up to it. The direction is let go at once, as in a tap.
func _reach(away: float) -> void:
	for row: Array in [[&"attack", &"", false, "Jab"], [&"attack", &"", true, "Power straight"], [&"attack", &"move_back", false, "Uppercut"], [&"attack", &"move_left", false, "Hook"], [&"attack", &"move_left", true, "Elbow"],
			[&"kick", &"", false, "Push kick"], [&"kick", &"move_forward", false, "Knee"], [&"kick", &"move_right", false, "Roundhouse"], [&"kick", &"move_right", true, "Spinning kick"]]:
		await _rest()
		var e := _beast(away)
		await _ticks(12)
		if row[1]: _key(row[1], true); await _ticks(1)
		_key(row[0], true); await _ticks(3)
		if row[1]: _key(row[1], false)
		if row[2]: await _ticks(14)
		_key(row[0], false)
		await _ticks(40)
		_check(_landed.size() == 1 and _landed[0][0] == row[3], "%s reaches a beast %.1f m away: %s" % [row[3], away, _landed])
		e.queue_free()

## One blow goes over into the next: no hand and no foot may be thrown from one place to another. Against where its speed would have
## brought it, a limb is off by 12 cm in a frame at most, when a kick is drawn back; a leg that must come down for a dodge by 20.
## A cut without VividBodyInertia is off by half a metre.
func _flow() -> void:
	var skeleton := _vela.find_children("*", "Skeleton3D", true, false)[0] as Skeleton3D
	var watched: Array = ["RightHand", "LeftHand", "RightFoot", "LeftFoot", "Head"].map(func(n): return skeleton.find_bone(n))
	var seen: Array = []
	var look := func(): seen.append(watched.map(func(b): return skeleton.get_bone_global_pose(b).origin))
	for chain: Array in [[&"attack", &"", &"kick", &""], [&"attack", &"move_left", &"attack", &"move_back"], [&"kick", &"move_forward", &"attack", &"move_left"], [&"kick", &"", &"attack", &""], [&"attack", &"", &"block", &""], [&"kick", &"move_left", &"dash", &""]]:
		await _rest()
		_vela.set("_fists_up", 4.0)
		await _ticks(30)
		seen.clear()
		skeleton.skeleton_updated.connect(look)
		for i in [0, 2]:
			if chain[i + 1]: _key(chain[i + 1], true); await _ticks(1)
			_key(chain[i], true); await _ticks(2); _key(chain[i], false)
			if chain[i + 1]: _key(chain[i + 1], false)
			await _ticks(22)
		skeleton.skeleton_updated.disconnect(look)
		var worst := 0.0
		var where := ""
		for k in range(2, seen.size()):
			for j in watched.size():
				var off: float = (seen[k][j] - 2.0 * seen[k - 1][j] + seen[k - 2][j]).length()
				if off > worst: worst = off; where = "%s, frame %d" % [skeleton.get_bone_name(watched[j]), k]
		if OS.get_cmdline_user_args().has("track"): print(range(2, seen.size()).map(func(k): return "%d:%s" % [k, range(5).map(func(j): return "%.3f" % (seen[k][j] - 2.0 * seen[k - 1][j] + seen[k - 2][j]).length())]))
		_check(seen.size() > 40 and worst < (0.2 if chain[2] == &"dash" else 0.13), "%s flows: worst %.3f m (%s) of %d frames" % [chain, worst, where, seen.size()])

## A dodge is a leap of its own: she looks where she looked, is never laid over like a board, and ends in the stance.
func _dodges() -> void:
	var skeleton := _vela.find_children("*", "Skeleton3D", true, false)[0] as Skeleton3D
	var place := func(bone: String) -> Vector3: return skeleton.global_transform * skeleton.get_bone_global_pose(skeleton.find_bone(bone)).origin
	for row: Array in [[&"move_left", &"dodge_left"], [&"move_right", &"dodge_right"], [&"move_back", &"dodge_back"], [&"move_forward", &"dodge_front"]]:
		for fists: float in [4.0, 0.0]:
			await _rest()
			_vela.set("_fists_up", fists)
			await _ticks(30)
			var looks: Vector3 = -_vela.global_basis.z
			_key(row[0], true); await _ticks(1)
			_key(&"dash", true); await _ticks(4)
			var clip: StringName = _vela.get("_moves").clip
			_key(&"dash", false); _key(row[0], false)
			var laid := 0.0
			var wide := 0.0
			for i in 50:
				await _ticks(1)
				laid = maxf(laid, rad_to_deg(((place.call("Neck") - place.call("Hips")) as Vector3).angle_to(Vector3.UP)))
				wide = maxf(wide, (place.call("LeftFoot") - place.call("RightFoot")).length())
			var up: bool = place.call("LeftHand").y > place.call("UpperChest").y - 0.05 and place.call("RightHand").y > place.call("UpperChest").y - 0.05
			_check(clip == row[1] and laid < 30.0 and wide > 0.55 and up and looks.dot(-_vela.global_basis.z) > 0.95,
				"%s, fists %s: clip %s, trunk %.0f degrees at most, feet %.2f m apart, fists up after it %s" % [row[0], "up" if fists > 0.0 else "down", clip, laid, wide, up])

## The inugami jumps; the key goes down so many ticks before it touches her.
func _guard() -> void:
	var hurt := {}
	for way: String in ["nothing", "block", "parry", "hasty", "behind", "dodge"]:
		await _rest()
		var e := _beast(3.4, true)
		if way == "behind": _player.rotation.y = PI
		if way == "block": _key(&"block", true)
		var hp: float = _player.get_hp()
		var t := 0
		while e.get_state() != VividEnemy.STATE_ATTACK and t < 400:
			await physics_frame
			t += 1
			if way == "hasty" and e.get_state() == VividEnemy.STATE_TELEGRAPH: _key(&"block", t % 8 < 4) # hammers the key
		if way == "parry" or way == "behind": _key(&"block", true)
		if way == "dodge": _key(&"move_right", true); _key(&"dash", true)
		if way == "hasty": _key(&"block", false); await _ticks(1); _key(&"block", true)
		var stood := _player.global_position
		var was := e.global_position
		while _met.is_empty() and t < 460:
			await physics_frame
			t += 1
		was = e.global_position
		await _ticks(3)
		var state := e.get_state()
		await _ticks(35)
		var aside := absf(e.global_position.x - was.x)
		var back := _player.global_position.z - stood.z
		hurt[way] = hp - _player.get_hp()
		var end: int = _met[0] if _met else -1
		var what := "%s: ends %d, %.1f hp, beast in state %d goes %.2f m aside, she goes %.2f m back" % [way, end, hurt[way], state, aside, back]
		match way:
			"nothing": _check(end == VividPlayer.BLOW_HIT and hurt[way] == 14.0, what)
			"behind": _check(end == VividPlayer.BLOW_HIT and hurt[way] == 14.0, what)
			"block": _check(end == VividPlayer.BLOW_BLOCKED and hurt[way] == 3.5 and absf(back - 1.4) < 0.15 and state == VividEnemy.STATE_RECOVERY, what)
			"parry": _check(end == VividPlayer.BLOW_PARRIED and hurt[way] == 0.0 and back < 0.05 and state == VividEnemy.STATE_STAGGER and absf(aside - 0.61) < 0.12, what)
			"hasty": _check(end == VividPlayer.BLOW_BLOCKED, what)
			"dodge": _check(end == VividPlayer.BLOW_DODGED or (end == -1 and hurt[way] == 0.0), what)
		e.queue_free()

func _film() -> void:
	DirAccess.make_dir_recursive_absolute("res://logs/fight/")
	var ask := OS.get_cmdline_user_args()
	for n in root.find_children("*", "CanvasLayer", true, false): (n as CanvasLayer).visible = false
	var cam := Camera3D.new(); cam.fov = 45; root.add_child(cam)
	var all := ["block", "parry", "heavy", "duck", "dodge", "chain", "feint", "walk", "uppercut", "elbow", "knee", "push", "spin", "backfist", "string"]
	for what: String in all:
		if all.any(func(m): return m in ask) and not what in ask: continue
		await _rest()
		_vela.set("_fists_up", 4.0)
		cam.look_at_from_position(Vector3(3.9, 1.5, 9.9), Vector3(0, 0.85, 9.1)); cam.make_current()
		if what == "parry": cam.look_at_from_position(Vector3(1.6, 2.6, 6.6), Vector3(0, 0.8, 9.6))
		if what in ["dodge", "block"]: cam.look_at_from_position(Vector3(5.6, 1.6, 10.6), Vector3(0, 0.85, 10.4))
		var e: VividEnemy = null
		if what in ["block", "parry"]:
			e = _beast(3.4, true)
			if what == "block": _key(&"block", true)
			while e.get_state() != VividEnemy.STATE_ATTACK: await physics_frame
			_key(&"block", true)
		elif what == "walk":
			_key(&"block", true); _key(&"move_forward", true); await _ticks(30)
		else:
			e = _beast(1.5 if what in ["uppercut", "elbow", "knee"] else 1.9)
			await _ticks(12)
		for n in 40 if what in ["backfist", "string"] else 24:
			match [what, n]:
				["heavy", 0]: _key(&"attack", true)
				["duck", 0]: _key(&"dash", true)
				["dodge", 0]: _key(&"move_back", true); _key(&"dash", true)
				["dodge", 2]: _key(&"dash", false); _key(&"move_back", false)
				["chain", 0], ["chain", 8], ["chain", 16]: _key(&"attack", true)
				["chain", 1], ["chain", 9], ["chain", 17]: _key(&"attack", false)
				["feint", 0]: _key(&"move_left", true); _key(&"kick", true)
				["feint", 3]: _key(&"kick", false); _key(&"attack", true)
				["uppercut", 0]: _key(&"move_back", true); _key(&"attack", true)
				["uppercut", 1]: _key(&"attack", false); _key(&"move_back", false)
				["elbow", 0]: _key(&"move_left", true); _key(&"attack", true)
				["knee", 0]: _key(&"move_forward", true); _key(&"kick", true)
				["knee", 1]: _key(&"kick", false); _key(&"move_forward", false)
				["push", 0]: _key(&"kick", true)
				["push", 1]: _key(&"kick", false)
				["spin", 0], ["backfist", 0]: _key(&"move_left", true); _key(&"kick", true)
				["elbow", 5], ["spin", 5], ["backfist", 5]: _key(&"move_left", false)
				["elbow", 7]: _key(&"attack", false)
				["spin", 7], ["backfist", 7]: _key(&"kick", false)
				["backfist", 26]: _key(&"attack", true)
				["backfist", 27]: _key(&"attack", false)
				["string", 0], ["string", 20]: _key(&"attack", true)
				["string", 1], ["string", 21]: _key(&"attack", false); _key(&"move_left", false)
				["string", 6]: _key(&"move_back", true); _key(&"attack", true)
				["string", 7]: _key(&"attack", false); _key(&"move_back", false)
				["string", 12]: _key(&"kick", true)
				["string", 13]: _key(&"kick", false); _key(&"move_left", true)
				["feint", 4]: _key(&"attack", false); _key(&"move_left", false)
			await RenderingServer.frame_post_draw
			root.get_texture().get_image().save_png("res://logs/fight/%s_%02d.png" % [what, n])
			for i in 2 if n < 16 or what in ["backfist", "string"] else 5: await process_frame
		if e: e.queue_free()
