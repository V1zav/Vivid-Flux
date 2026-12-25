extends RefCounted
## Motions one after another with the transitions of the game (cpp/src/nodes/character/vivid_inertia.h): the next one plays alone
## from its first frame, what is left of the one before dies away and begins with the speed the body had.
## The pose is a plain function of the time, so it can be played at any speed, stopped, stepped and wound back.

const GONE := 5.83       # as in vivid_inertia.h
const FRAME := 1.0 / 60.0
const DASH_TIME := 0.15   # dash_time of vivid_player.h
const SLIDES_OUT := 10.0  # 1/s, `accel` on the ground there
const CHAINS_FROM := 0.5  # of the recovery, as in vivid_melee.cpp: from here the next blow may begin
const SAVES := "res://resources/motion_chains/"

class Link:
	var clip: RefCounted
	var speed := 1.0
	var from := 0.0
	var to := 0.0
	var times := 1        # of a loop
	var over := 0.16      # seconds in which it comes out of the one before; 0: at once
	var mirrored := false
	var part := ""        # the saved chain it came with
	var begins := 0.0
	var _turns := PackedVector3Array()    # what was left of the motion before, at the beginning, as axis times angle
	var _spins := PackedVector3Array()    # .. and how fast it went
	var _places := PackedVector3Array()
	var _moves := PackedVector3Array()
	func lasts() -> float: return maxf(to - from, FRAME) * times / maxf(speed, 0.01)
	func at(t: float) -> float: # seconds of the clip
		var one := maxf(to - from, FRAME)
		var gone := t * speed
		return from + (fmod(gone, one) if times > 1 and gone < one * times - 1e-6 else minf(gone, one * times) - one * (times - 1))

var figure: RefCounted
var links: Array[Link] = []
var circle := true       # the last goes over into the first
var length := 0.0


func add(clip: RefCounted, where := -1) -> Link:
	var link := Link.new()
	link.clip = clip
	link.to = clip.length
	links.insert(links.size() if where < 0 else where, link)
	return link


## A blow is left as early as the game lets go of it, if something comes after it.
static func let_go(before: Link, clip: RefCounted) -> void:
	if before.clip.marks.size() > 2 and not clip.loops and is_equal_approx(before.to, before.clip.length):
		before.to = lerpf(before.clip.marks[1], before.clip.marks[2], CHAINS_FROM)


## What is saved under this name: {} if there is nothing.
static func saved(name: String) -> Dictionary:
	var data: Variant = JSON.parse_string(FileAccess.get_file_as_string(SAVES + name + ".json")) if FileAccess.file_exists(SAVES + name + ".json") else null
	return data if data is Dictionary and data.get("links") is Array else {}


## Puts a saved chain at the end. A row is a motion {"clip": ..} or another chain {"chain": ..}; a number that is not there is as in
## a fight. Gives back the names nothing was found for.
func take(name: String, clips: Dictionary, within: Array[String] = []) -> Array[String]:
	var data := saved(name)
	if data.is_empty() or name in within: return [name]
	var lost: Array[String] = []
	var own_name: String = "" if data["links"].any(func(row): return row.has("chain")) else name # what joins chains has no name
	for row: Dictionary in data["links"]:
		if row.has("chain"):
			lost.append_array(take(row["chain"], clips, within + ([name] as Array[String])))
			continue
		var clip: RefCounted = clips.get(row["clip"])
		if clip == null:
			lost.append(row["clip"])
			continue
		if not links.is_empty(): let_go(links[-1], clip)
		var link := add(clip)
		link.part = row.get("part", own_name)
		link.speed = row.get("speed", link.speed); link.from = row.get("from", link.from); link.to = minf(row.get("to", link.to), clip.length)
		link.times = int(row.get("times", link.times)); link.over = row.get("over", link.over); link.mirrored = row.get("mirrored", false)
	return lost


## To be called after any change.
func build() -> void:
	length = 0.0
	for link in links:
		link.begins = length
		length += link.lasts()
		link._turns.clear()
	for i in links.size():
		if i > 0: _join(links[i - 1], links[i])
	if circle and not links.is_empty(): _join(links[-1], links[0])


func find(t: float) -> int:
	for i in range(links.size() - 1, -1, -1):
		if t >= links[i].begins - 1e-6: return i
	return 0


## Metres she has gone by then, to her right and ahead: gaits, steps of blows, dodges.
func way(t: float) -> Vector2:
	var gone := Vector2.ZERO
	for link in links:
		var own := clampf(t - link.begins, 0.0, link.lasts())
		if link.clip.pace > 0.0: gone.y += link.clip.pace * own * link.speed
		if link.clip.travel.y > 0.0:
			var x := clampf(own * link.speed / link.clip.travel.y, 0.0, 1.0)
			gone.y += link.clip.travel.x * x * x * (3.0 - 2.0 * x) # as step_speed of vivid_strike.h
		if link.clip.slide != Vector2.ZERO: # as the dash of vivid_player.cpp: even for 0.15 s, then she slides out
			var s := own * link.speed
			var share := (minf(s, DASH_TIME) + (1.0 - exp(-SLIDES_OUT * maxf(s - DASH_TIME, 0.0))) / SLIDES_OUT) / (DASH_TIME + 1.0 / SLIDES_OUT)
			gone += link.clip.slide * share * Vector2(-1.0 if link.mirrored else 1.0, 1.0)
	return gone


## `first`: the first round, nothing was before.
func pose(t: float, turns: Array[Quaternion], places: PackedVector3Array, first := false) -> PackedVector3Array:
	if links.is_empty(): return places
	var i := find(t)
	return _pose(links[i], t - links[i].begins, turns, places, first and i == 0)


func _pose(link: Link, own: float, turns: Array[Quaternion], places: PackedVector3Array, alone := false) -> PackedVector3Array:
	places = figure.pose(link.clip, link.at(own), link.mirrored, turns, places, link.from)
	if alone or link._turns.is_empty() or own >= link.over: return places
	var y := GONE / link.over
	var e := exp(-y * own)
	for i in figure.count:
		turns[i] = (_to_turn((link._turns[i] + (link._spins[i] + link._turns[i] * y) * own) * e) * turns[i]).normalized()
		places[i] += (link._places[i] + (link._moves[i] + link._places[i] * y) * own) * e
	return places


func _join(before: Link, link: Link) -> void:
	if link.over <= 0.0: return
	var n: int = figure.count
	var dt := FRAME * 0.5
	var p: Array = []
	for k in 4: # the end of the one before and a moment earlier; the beginning of this one and a moment later
		var turns: Array[Quaternion] = []; turns.resize(n)
		var places := PackedVector3Array(); places.resize(n)
		if k < 2: places = _pose(before, maxf(before.lasts() - k * dt, 0.0), turns, places)
		else: places = figure.pose(link.clip, link.at((k - 2) * dt), link.mirrored, turns, places, link.from)
		p.append([turns, places])
	for a in [link._turns, link._spins, link._places, link._moves]: a.resize(n)
	for i in n:
		var end: Quaternion = p[0][0][i]
		var start: Quaternion = p[2][0][i]
		link._turns[i] = _to_vector(end * start.inverse())
		link._spins[i] = (_to_vector(end * (p[1][0][i] as Quaternion).inverse()) - _to_vector((p[3][0][i] as Quaternion) * start.inverse())) / dt
		link._places[i] = p[0][1][i] - p[2][1][i]
		link._moves[i] = ((p[0][1][i] - p[1][1][i]) - (p[3][1][i] - p[2][1][i])) / dt


static func _to_vector(q: Quaternion) -> Vector3:
	var s := -1.0 if q.w < 0.0 else 1.0
	var v := Vector3(q.x, q.y, q.z) * s
	var l := v.length()
	return v * 2.0 if l < 1e-7 else v * (2.0 * atan2(l, q.w * s) / l)


static func _to_turn(v: Vector3) -> Quaternion:
	var a := v.length()
	v *= 0.5 if a < 1e-6 else sin(a * 0.5) / a
	return Quaternion(v.x, v.y, v.z, cos(a * 0.5))
