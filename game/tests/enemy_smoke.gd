extends SceneTree
## Enemies end to end. Headless, exit code = failed checks:
##   Godot_console.exe --headless --fixed-fps 60 --path . -s res://tests/enemy_smoke.gd -- lab
##   ... -- land settings=user://smoke_settings.cfg   on the real relief (throwaway seed)
##   ... -- lab shot    (rendered, no --headless) also saves logs/enemy_*.png
## lab: attack contract, dodge, punish window, ways around walls, attack turns, budget, pool, pull.
## land: far enemies stand on the land without colliders, come near, notice a cut; points of a seed.

const INUGAMI := "res://resources/enemies/inugami.tres"
const TEST_SEED := 424242
const MARGIN := 3 # ticks

var _failed := 0
var _scene: Node
var _player: CharacterBody3D
var _director: VividEnemyDirector
var _shot := false

func _initialize() -> void:
	var args := OS.get_cmdline_user_args()
	_shot = args.has("shot")
	if args.has("land"):
		await _land()
	else:
		await _lab()
	print("ENEMY: %d failed" % _failed)
	quit(_failed)

func _check(ok: bool, what: String) -> void:
	print("ENEMY %s %s" % ["PASS" if ok else "FAIL", what])
	if not ok:
		_failed += 1

func _ticks(n: int) -> void:
	for i in n:
		await physics_frame

func _picture(file: String) -> void:
	if _shot:
		await RenderingServer.frame_post_draw
		root.get_texture().get_image().save_png("res://logs/enemy_%s.png" % file)

func _load(path: String) -> void:
	_scene = load(path).instantiate()
	_player = _scene.get_node("VividPlayer")

func _enter() -> void:
	root.add_child(_scene)
	current_scene = _scene

func _lone(at: Vector3) -> VividEnemy:
	var e := VividEnemy.new()
	e.data = load(INUGAMI)
	e.position = at
	_scene.add_child(e)
	return e

func _put_player(at: Vector3) -> void:
	_player.global_position = at
	_player.velocity = Vector3.ZERO

# ---------------------------------------------------------------------------

func _lab() -> void:
	_load("res://scenes/levels/enemy_lab.tscn")
	_scene.refill = false
	_director = _scene.get_node("VividEnemyDirector")
	_director.threat_budget = 0 # nobody until the budget test
	_enter()
	await _ticks(20)
	await _contract()
	await _dodge()
	await _around_walls()
	await _pull()
	await _budget()

func _contract() -> void:
	var e := _lone(Vector3(0, 0, -14))
	var kind := e.data
	var seen: Array = [] # [state, tick]
	var tick := [0]
	e.state_changed.connect(func(s, _d): seen.append([s, tick[0]]))
	var hp: float = _player.get_hp()
	var hit_in := -1
	while tick[0] < 600 and (seen.is_empty() or seen[-1][0] != VividEnemy.STATE_RECOVERY):
		await physics_frame
		tick[0] += 1
		if hit_in < 0 and _player.get_hp() < hp:
			hit_in = e.get_state()
		if _shot and seen.size() > 0 and seen[-1][0] == VividEnemy.STATE_TELEGRAPH and tick[0] == seen[-1][1] + 24:
			await _picture("telegraph")
	var order := seen.map(func(s): return s[0])
	_check(order == [VividEnemy.STATE_ALERT, VividEnemy.STATE_CHASE, VividEnemy.STATE_TELEGRAPH,
			VividEnemy.STATE_ATTACK, VividEnemy.STATE_RECOVERY], "notice, chase, telegraph, lunge, recovery %s" % [order])
	if order.size() != 5:
		e.queue_free()
		return
	var warned: int = seen[3][1] - seen[2][1]
	_check(absi(warned - roundi(kind.telegraph_time * 60)) <= MARGIN, "the warning lasts %d ticks" % warned)
	_check(hit_in == VividEnemy.STATE_ATTACK or hit_in == VividEnemy.STATE_RECOVERY, "damage lands in the lunge, not before (%d)" % hit_in)
	_check(is_equal_approx(hp - _player.get_hp(), kind.attack_damage), "one lunge, one hit: %.1f" % (hp - _player.get_hp()))
	var stood := e.global_position
	await _ticks(20)
	stood = e.global_position
	var before := e.get_hp()
	e.take_damage(10.0, _player)
	_check(is_equal_approx(before - e.get_hp(), 10.0 * kind.punish_scale), "the punish window hurts more: %.1f" % (before - e.get_hp()))
	await _ticks(30)
	_check(e.get_state() == VividEnemy.STATE_RECOVERY and e.global_position.distance_to(stood) < 0.1, "it stands still in the window")
	await _picture("recovery")
	var died := [0]
	e.died.connect(func(): died[0] += 1)
	e.take_damage(1000.0, _player)
	e.take_damage(1000.0, _player)
	await _ticks(60)
	_check(died[0] == 1 and not is_instance_valid(e), "it dies once and is gone")

func _dodge() -> void:
	_put_player(Vector3(0, 1, 0))
	var e := _lone(Vector3(0, 0, -6))
	var hp: float = _player.get_hp()
	for i in 400:
		await physics_frame
		if e.get_state() == VividEnemy.STATE_ATTACK:
			break
		if e.get_state() == VividEnemy.STATE_TELEGRAPH:
			# Leave the strip once the direction is locked, about the length of a dash.
			await _ticks(roundi((e.data.telegraph_time - e.data.lock_time) * 60) + 2)
			_put_player(_player.global_position + e.global_basis.x * 3.3)
	await _ticks(30)
	_check(e.get_state() == VividEnemy.STATE_RECOVERY and _player.get_hp() == hp, "a step aside after the lock saves the player")
	e.free()

# From inside the walled pocket: the straight line leads into the wall.
func _around_walls() -> void:
	_put_player(Vector3(20, 1, -5))
	var e := _lone(Vector3(20, 0, -18))
	e.take_damage(1.0, _player)
	var tick := 0
	while tick < 900 and e.get_state() != VividEnemy.STATE_TELEGRAPH:
		await physics_frame
		tick += 1
		if tick == 90:
			await _picture("wall")
	_check(tick < 600, "finds the way out of a pocket in %.1f s" % (tick / 60.0))
	e.free()
	# A step 1 m high across the way: over it or around, but not stuck.
	_put_player(Vector3(-10, 1, -2))
	e = _lone(Vector3(-10, 0, -13))
	e.take_damage(1.0, _player) # the step hides the player from it
	tick = 0
	while tick < 600 and e.get_state() != VividEnemy.STATE_TELEGRAPH:
		await physics_frame
		tick += 1
	_check(tick < 400, "passes a low step in %.1f s" % (tick / 60.0))
	e.free()

func _pull() -> void:
	_put_player(Vector3(-50, 1, 50))
	var e := _lone(Vector3(50, 0, 50))
	var zone := ClassDB.instantiate("VividGravityZone") as Node3D
	zone.set("pull", Vector3(6, -6, 0))
	zone.set("radius", 6.0)
	zone.position = e.position
	_scene.add_child(zone)
	await _ticks(40)
	_check(e.up_direction.dot(Vector3(-1, 1, 0).normalized()) > 0.98, "it stands against a slanted pull %s" % e.up_direction)
	zone.free()
	e.free()

func _budget() -> void:
	_put_player(Vector3(0, 1, -12))
	_director.threat_budget = 5
	_director.max_attackers = 2
	var most_threat := 0
	var most_alive := 0
	var most_attackers := 0
	var most_pool := 0
	var killed := 0
	var attacks := {}
	var watched := {}
	var total := 9
	for tick in 60 * 50:
		await physics_frame
		most_threat = maxi(most_threat, _director.get_threat())
		most_alive = maxi(most_alive, _director.get_alive())
		most_attackers = maxi(most_attackers, _director.get_attackers())
		most_pool = maxi(most_pool, _director.get_pool_size())
		for e in _director.get_children():
			if not watched.has(e):
				watched[e] = true
				e.state_changed.connect(func(s, _d):
					if s == VividEnemy.STATE_TELEGRAPH: attacks[e] = attacks.get(e, 0) + 1)
			# First let them fight for a while, then cut one down every second and a half.
		if tick > 60 * 14 and tick % 90 == 0:
			for e in _director.get_children():
				if e.get_state() != VividEnemy.STATE_ASLEEP and e.get_hp() > 0.0:
					e.take_damage(1000.0, _player)
					killed += 1
					break
		if tick == 60 * 10:
			await _picture("pack")
		if killed == total:
			break
	await _ticks(60)
	_check(most_threat == 5 and most_alive == 5, "awake within the budget: threat %d, alive %d of 5" % [most_threat, most_alive])
	_check(most_attackers == 2, "attack in turns: %d at once of 2" % most_attackers)
	_check(attacks.size() >= 3, "everybody gets a turn: %d attacked, %d times" % [attacks.size(), attacks.values().reduce(func(a, b): return a + b, 0)])
	_check(killed == total and _director.get_alive() == 0, "the second pack comes when there is room: %d of %d" % [killed, total])
	# 5 awake plus those still falling apart
	_check(_director.get_child_count() <= 7 and _director.get_pool_size() == _director.get_child_count(), "nodes are used again: %d for %d enemies" % [_director.get_child_count(), total])
	await _ticks(60)
	_check(_director.get_alive() == 0, "the dead stay dead")

# ---------------------------------------------------------------------------

func _off_ground(land: Node, e: Node3D) -> float:
	return absf(e.global_position.y - land.call("ground_height", e.global_position.x, e.global_position.z))

func _land() -> void:
	_load("res://node_3d.tscn")
	var land := _scene.get_node("VividTerrainManager")
	land.set("seed", TEST_SEED)
	land.set("verbose_logging", false)
	_scene.get_node("VividEnemy").free()
	_director = VividEnemyDirector.new()
	_director.kinds = [load(INUGAMI)] as Array[VividEnemyData]
	_director.threat_budget = 12
	_enter()
	await _ticks(240)
	var here := _player.global_position

	# A ring of enemies where there is no collider, all of them running.
	var far: Array[VividEnemy] = []
	var stubborn := (load(INUGAMI) as VividEnemyData).duplicate() as VividEnemyData
	stubborn.leash_range = 300.0
	for i in 12:
		var a := TAU * i / 12
		var at := here + Vector3(cos(a), 0, sin(a)) * 110.0
		at.y = land.call("ground_height", at.x, at.z)
		var e := _lone(at)
		e.data = stubborn
		far.append(e)
	await _ticks(30)
	for e in far:
		e.take_damage(1.0, _player) # wakes the hunt
	var worst := 0.0
	var sunk := 0
	for i in 60 * 16:
		await physics_frame
		for e in far:
			if e.is_far():
				worst = maxf(worst, _off_ground(land, e))
			elif e.global_position.y < land.call("ground_height", e.global_position.x, e.global_position.z) - 6.0:
				sunk += 1
	_check(worst < 1.5, "far enemies keep to the land: at most %.2f m off" % worst)
	_check(sunk == 0, "nobody falls through")
	var near := far.filter(func(e): return not e.is_far() and e.is_on_floor())
	_check(near.size() >= 6, "they arrive and stand on colliders: %d of 12" % near.size())
	for e in far:
		e.free()

	# The land is cut away under a far one.
	var at := here + Vector3(100, 0, 0)
	at.y = land.call("ground_height", at.x, at.z)
	var e := _lone(at)
	await _ticks(30)
	land.call("deform_sphere", at, 6.0)
	await _ticks(60)
	_check(at.y - e.global_position.y > 3.0 and _off_ground(land, e) < 0.6, "a cut under a far one lowers it: %.1f m" % (at.y - e.global_position.y))
	e.free()

	# Points of the seed: the same twice, within the budget, never next to the player.
	_scene.add_child(_director)
	await _ticks(60)
	var first := _director.describe_points()
	var closest := INF
	for c in _director.get_children():
		closest = minf(closest, c.global_position.distance_to(_player.global_position))
	_check(first.size() > 3 and _director.get_alive() > 0, "the seed gives points: %d, awake %d" % [first.size(), _director.get_alive()])
	_check(_director.get_threat() <= 12 and closest > 20.0, "threat %d of 12, nearest at %.0f m" % [_director.get_threat(), closest])
	_director.reset()
	await _ticks(60)
	var again := _director.describe_points()
	_check(again.map(func(p): return p.at) == first.map(func(p): return p.at), "the same seed gives the same points")
	var pool: int = _director.get_child_count()
	_put_player(here + Vector3(600, 60, 0))
	await _ticks(120)
	_check(_director.get_child_count() <= maxi(pool, 12), "those left behind go to sleep: %d nodes" % _director.get_child_count())
