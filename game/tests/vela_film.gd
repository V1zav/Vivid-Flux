extends SceneTree
## Vela in the real scene: pictures of the face, the back, the run, the arms, the camera of the game.
## bash tools/play.sh -s res://tests/vela_film.gd -- [names of the shots]     ->  logs/vela/*.png
var world: Node; var player: CharacterBody3D; var vela: Node3D; var cam: Camera3D; var out := "res://logs/vela/"

func _init() -> void:
	DirAccess.make_dir_recursive_absolute(out)
	world = (load("res://node_3d.tscn") as PackedScene).instantiate()
	root.add_child(world)
	_run()

func wait(s: float) -> void: await create_timer(s).timeout

func shot(name: String) -> void:
	await RenderingServer.frame_post_draw
	root.get_texture().get_image().save_png(out + name + ".png")

## A camera of its own: `from` in the frame of the body (right, up from the sole, forward), looks at `at`.
func look(from: Vector3, at: Vector3, fov := 30.0) -> void:
	var b := vela.global_basis.orthonormalized(); var o := vela.global_position
	var f := func(v: Vector3) -> Vector3: return o + b.x * v.x + b.y * v.y - b.z * v.z
	cam.fov = fov; cam.look_at_from_position(f.call(from), f.call(at), b.y); cam.make_current()

## The game leads her and the camera again.
func let_go() -> void:
	vela.set_process(true); var view: Camera3D = vela.get("_view")
	if view: view.make_current()

func _run() -> void:
	player = world.get_node("VividPlayer"); vela = player.get_node("Vela")
	await wait(4.0)
	for n in world.find_children("*", "CanvasLayer", true, false): (n as CanvasLayer).visible = false
	cam = Camera3D.new(); cam.near = 0.02; root.add_child(cam)
	var ask := OS.get_cmdline_user_args(); var all := ask.is_empty()
	await wait(1.0)
	vela.set_process(false) # the camera is ours now
	var moves: RefCounted = vela.get("_moves") # vela_moves.gd
	if all or "face" in ask:
		look(Vector3(0, 1.52, 1.1), Vector3(0, 1.5, 0), 22); await wait(.2); await shot("face_front")
		look(Vector3(.75, 1.55, .8), Vector3(0, 1.5, 0), 22); await wait(.2); await shot("face_34")
		look(Vector3(1.1, 1.52, 0.05), Vector3(0, 1.5, 0.03), 22); await wait(.2); await shot("face_side")
		look(Vector3(.45, 1.38, .75), Vector3(0, 1.42, 0), 18); await wait(.2); await shot("neck")
		look(Vector3(-.5, 1.62, -1.0), Vector3(0, 1.45, 0), 28); await wait(.2); await shot("head_back")
	if all or "body" in ask:
		look(Vector3(0, 1.0, 3.6), Vector3(0, .85, 0), 28); await wait(.2); await shot("body_front")
		look(Vector3(1.6, 1.1, -3.0), Vector3(0, .85, 0), 28); await wait(.2); await shot("body_back")
		look(Vector3(.3, .5, 1.5), Vector3(0, .45, 0), 28); await wait(.2); await shot("knees")
	if all or "arms" in ask:
		moves.play(&"idle_stretch_arms", 0.0)
		for t in [1.5, 2.5, 3.5, 5.0]:
			moves.hold(t / 7.0); await wait(.6)
			look(Vector3(.3, 1.4, 1.9), Vector3(0, 1.35, 0), 30); await wait(.05); await shot("arms_%.1f" % t)
	if all or "run" in ask:
		moves.play(&"idle", 0.0); let_go()
		for spot in ["run", "walk"]:
			Input.action_press(&"move_forward", 1.0 if spot == "run" else 0.31)
			await wait(1.5);
			for k in 4:
				await wait(.17)
				look([Vector3(-1.5, 1.3, -1.6), Vector3(1.9, 1.2, .4), Vector3(0, 1.3, -2.3), Vector3(-.9, 1.6, 1.5)][k], Vector3(0, 1.15, 0), 34)
				vela.set_process(false); await process_frame; look([Vector3(-1.5, 1.3, -1.6), Vector3(1.9, 1.2, .4), Vector3(0, 1.3, -2.3), Vector3(-.9, 1.6, 1.5)][k], Vector3(0, 1.15, 0), 34); await shot("%s_%d" % [spot, k]); let_go()
			Input.action_release(&"move_forward"); await wait(.5)
	if all or "view" in ask: # the camera of the game: [name, wheel, shift, turn of the player, look up or down]
		let_go(); await wait(.3); var eye: Camera3D = vela.get("_eye")
		for v in [["start", 3.2, Vector2(.18, .1), 0., 0.], ["left", 3.2, Vector2(-.6, .1), 0., 0.], ["up", 3.2, Vector2(.18, .8), 0., 0.], ["down", 3.2, Vector2(.18, -.6), 0., 0.],
				["face_far", 1.2, Vector2(.18, .1), PI, 0.], ["face_near", .28, Vector2(0, 0), 0., 0.]]:
			player.rotate_y(v[3]); vela.set("_zoom", v[1]); vela.set("shift", v[2]); await wait(.8)
			var view: Camera3D = vela.get("_view"); var from := view.global_position - view.global_basis.z * (eye.global_position - view.global_position).dot(-view.global_basis.z)
			var hit: Dictionary = vela.call("_ray", from, from - view.global_basis.z * 200.0, 58)
			if not hit.is_empty(): print("[FILM] ", v[0], " eye off the crosshair, deg ", snappedf(rad_to_deg((-eye.global_basis.z).angle_to(hit["position"] - eye.global_position)), .01), " at m ", snappedf(eye.global_position.distance_to(hit["position"]), .1))
			await shot("view_" + v[0])
	if all or "trials" in ask: # the clips of the keys 4 .. 8, four moments of each
		vela.set_process(false)
		var when := {"test_arms": [1.5, 3.2, 7.4, 10.7], "test_legs": [1.7, 4.1, 5.7, 9.4], "test_trunk": [1.9, 4.2, 6.3, 9.4], "test_jiggle": [1.15, 1.45, 3.6, 4.4], "test_head": [1.3, 4.1, 5.1, 6.5]}
		for clip: String in when:
			moves.play(clip, 0.0); var at := 0.0; var k := 0
			for t: float in when[clip]:
				moves.hold(maxf(at, t - .3) / moves._length[clip]); at = t; k += 1
				look(Vector3(1.6, 1.2, 2.6) if k % 2 else Vector3(-1.4, 1.3, -2.7), Vector3(0, .95, 0), 38); await wait(.3); await shot("%s_%d" % [clip, k])
		moves.play(&"idle", 0.0)
	if all or "keys" in ask: # the digits reach their clips, a clip ends by itself in the standing loop, a step ends it at once
		let_go(); await wait(.3)
		for action: String in ["test_arms", "test_legs", "test_trunk", "test_jiggle", "test_head", "vela_head"]:
			var key := InputEventKey.new(); key.physical_keycode = (KEY_4 + ["test_arms", "test_legs", "test_trunk", "test_jiggle", "test_head", "vela_head"].find(action)) as Key; key.pressed = true
			var others := InputMap.get_actions().filter(func(x): return x != action and InputMap.event_is_action(key, x))
			print("[FILM] key ", key.as_text_physical_keycode(), " -> ", action, " ", InputMap.event_is_action(key, action), " also on ", others)
		vela.set("_trial", &"test_head"); await wait(.5); var playing: StringName = moves.clip; await wait(8.6); print("[FILM] trial plays ", playing, ", after its end ", moves.clip, " asked ", vela.get("_trial"))
		vela.set("_trial", &"test_legs"); await wait(.5); Input.action_press(&"move_forward"); await wait(.4); print("[FILM] a step ends it: ", moves.clip, " asked [", vela.get("_trial"), "]"); Input.action_release(&"move_forward"); await wait(.8)
	if all or "gaze" in ask: # the look: [name, turn of the mouse aside, up or down, does the head follow]
		let_go(); vela.set("eyes_follow", true)
		for g in [["ahead", 0.0, 0.0, true], ["side", 40.0, 0.0, true], ["side_eyes", 40.0, 0.0, false], ["up", 0.0, 30.0, true], ["down", 0.0, -30.0, true], ["far", 85.0, 0.0, true], ["back", 180.0, 0.0, true]]:
			player.rotation = Vector3.ZERO; vela.set("_facing", -player.global_basis.z); player.rotate_y(deg_to_rad(g[1])); vela.set("head_follows", g[3]); await wait(.2)
			if g[2] != 0.0: vela.set_process(false); vela.get("_gaze").look(vela.global_transform * Vector3(0, 1.5 + 10.0 * tan(deg_to_rad(g[2])), -10), 1.0, true, false) # the player turns the eye itself
			await wait(1.2); vela.set_process(false); var seen: Dictionary = vela.get("_gaze").probe(); look(Vector3(0, 1.5, 1.5), Vector3(0, 1.46, 0), 22); await shot("gaze_" + g[0])
			print("[FILM] gaze ", g[0], ": ", seen); let_go()
	if "life" in ask: # breath, blinks, faces and lean in numbers and pictures (VividBodyLife)
		let_go(); player.set("speed", 5.0); player.rotation = Vector3.ZERO; moves.play(&"idle", 0.0); await wait(1.0); var life: Node = vela.get("_life"); var sk: Skeleton3D = vela.get("_skeleton")
		var ups := []; var airs := []; var blinks := 0; var shut := false; var low := {"air": 9.0}; var high := {"air": -1.0}; var from := Time.get_ticks_msec()
		var side := func(): look(Vector3(1.5, 1.3, .35), Vector3(0, 1.22, .02), 22); cam.force_update_transform()
		while Time.get_ticks_msec() - from < 13000:
			await RenderingServer.frame_pre_draw; side.call(); var p: Dictionary = life.probe(); airs.append(p["air"]); blinks += int(p["shut"] > .8 and not shut); shut = p["shut"] > .8
			ups.append(sk.get_bone_global_pose(sk.find_bone("RightRibs")).origin.z * 1000.0)
			for x in [low, high]:
				if (x == low and p["air"] < low["air"] - .01) or (x == high and p["air"] > high["air"] + .01): x["air"] = p["air"]; await RenderingServer.frame_post_draw; x["pic"] = root.get_texture().get_image(); break
		print("[FILM] standing 13 s: air ", snappedf(airs.min(), .01), " .. ", snappedf(airs.max(), .01), ", ribs move mm ", snappedf(ups.max() - ups.min(), .1), ", blinks ", blinks)
		(low["pic"] as Image).save_png(out + "life_out.png"); (high["pic"] as Image).save_png(out + "life_in.png")
		life.blink(); await wait(.1); vela.set_process(false); look(Vector3(0, 1.52, 1.1), Vector3(0, 1.5, 0), 22); let_go()
		Input.action_press(&"move_forward"); from = Time.get_ticks_msec(); var most := 0.0
		while Time.get_ticks_msec() - from < 14000:
			await process_frame; var t := Time.get_ticks_msec() - from; player.rotate_y(root.get_process_delta_time() * 1.2 * float(t > 1200)); var l: Vector3 = life.probe()["lean"]
			if t < 900: most = maxf(most, l.length())
			elif t < 2500: pass
			elif t > 4000 and not low.has("turn"): low["turn"] = true; print("[FILM] turning 1.2 rad/s at m/s ", snappedf(player.get_real_velocity().length(), .1), ": lean deg ", snappedf(l.length(), .1), ", by the formula ", snappedf(rad_to_deg(atan(1.2 * player.get_real_velocity().length() / 9.81)), .1), " limited to 12; to the middle ", snappedf(l.normalized().dot(-player.global_basis.x), .01)); await RenderingServer.frame_pre_draw; look(Vector3(.2, 1.1, 3.0), Vector3(0, .9, 0), 36); cam.force_update_transform(); await shot("life_turn"); await RenderingServer.frame_pre_draw; look(Vector3(.2, 1.1, -3.0), Vector3(0, .9, 0), 36); cam.force_update_transform(); await shot("life_turn_back")
		print("[FILM] start: lean deg ", snappedf(most, .1)); var p2: Dictionary = life.probe(); print("[FILM] after 14 s of run ", p2)
		Input.action_release(&"move_forward"); await wait(1.0); vela.set("_zoom", 3.2)
		low = {"air": 9.0}; high = {"air": -1.0}; from = Time.get_ticks_msec(); var breaths := 0; var was := 1.0
		while Time.get_ticks_msec() - from < 4000:
			await RenderingServer.frame_pre_draw; side.call(); var p3: Dictionary = life.probe(); breaths += int(p3["phase"] < was); was = p3["phase"]
			for x in [low, high]:
				if (x == low and p3["air"] < low["air"] - .02) or (x == high and p3["air"] > high["air"] + .02): x["air"] = p3["air"]; await RenderingServer.frame_post_draw; x["pic"] = root.get_texture().get_image(); break
		print("[FILM] just after the run: air ", snappedf(low["air"], .01), " .. ", snappedf(high["air"], .01), ", breaths in 4 s ", breaths); (low["pic"] as Image).save_png(out + "life_hard_out.png"); (high["pic"] as Image).save_png(out + "life_hard_in.png")
		look(Vector3(.12, 1.52, 1.1), Vector3(0, 1.49, 0), 20); await wait(.4); look(Vector3(.12, 1.52, 1.1), Vector3(0, 1.49, 0), 20); await shot("life_tired"); print("[FILM] stopped ", life.probe())
		await wait(16.0); let_go(); player.rotate_y(PI); vela.set("_zoom", 1.0); await wait(3.2); print("[FILM] camera before her face ", life.probe()["faces"], " far ", vela.get("distance")); await shot("life_smile_view"); look(Vector3(.12, 1.52, 1.1), Vector3(0, 1.49, 0), 20); cam.force_update_transform(); await shot("life_smile")
		for f: String in ["calm", "anger", "sadness", "surprise", "smile"]: # the faces as strong as the game shows them
			vela.set_process(false); for g: String in ["anger", "sadness", "surprise", "smile"]: life.set_face(g, {"anger": vela.focus, "sadness": vela.strain, "surprise": .7, "smile": vela.warmth}[g] if g == f else 0.0)
			life.set_blinking(0.0); await wait(1.3); look(Vector3(.12, 1.52, 1.1), Vector3(0, 1.49, 0), 20); await shot("life_face_" + f)
		for f: String in ["anger", "sadness", "surprise", "smile"]: life.set_face(f, 0.0)
		await wait(1.0); life.blink(); var strip := []; from = Time.get_ticks_msec()
		while Time.get_ticks_msec() - from < 420: await RenderingServer.frame_post_draw; strip.append([Time.get_ticks_msec() - from, life.probe()["shut"], root.get_texture().get_image().get_region(Rect2i(500, 250, 600, 420))])
		for i in 8: var x: Array = strip[i * (strip.size() - 1) / 7]; print("[FILM] blink ms ", x[0], " shut ", snappedf(x[1], .01)); (x[2] as Image).save_png(out + "life_blink_%d.png" % i)
	if "faces" in ask: # each face at a half and at its end, lids shut looking ahead and aside
		let_go(); moves.play(&"idle", 0.0); await wait(1.5); vela.set_process(false); var life: Node = vela.get("_life"); life.set_blinking(0.0); var gaze: Node = vela.get("_gaze"); gaze.look(vela.global_transform * Vector3(0, 1.5, -10), 1.0, true, false)
		for f: String in ["calm", "anger", "sadness", "surprise", "smile", "tired"]:
			for much: float in [.5, 1.0]:
				for g: String in ["anger", "sadness", "surprise", "smile"]: life.set_face(g, much if g == f else 0.0)
				if f == "tired": life.set_face("sadness", .7 * much); life.set_face("anger", .35 * much)
				await wait(1.2); look(Vector3(.12, 1.52, 1.1), Vector3(0, 1.49, 0), 16); await shot("face_%s_%d" % [f, much * 10])
		for g: String in ["anger", "sadness", "surprise", "smile"]: life.set_face(g, 0.0)
		for aside: float in [0.0, 6.0]:
			gaze.look(vela.global_transform * Vector3(aside, 1.5, -10), 1.0, true, false); await wait(1.2); look(Vector3(.12, 1.52, 1.1), Vector3(0, 1.49, 0), 9); life.blink()
			while life.probe()["shut"] < .93: await process_frame
			await shot("face_shut_%d" % aside)
	if "eyes" in ask: # through the camera of the game: does she look into it? [wheel, turn of the mouse from her face, look up or down, arrows]
		let_go(); vela.set("long_idle_after", 1e9); moves.play(&"idle", 0.0); var gaze: Node = vela.get("_gaze"); var mouse: Node3D = vela.get("_eye"); var from := player.global_basis; var n := 0
		var middle: Vector3 = vela.get("_facing")
		for v in [[.3, 0, 0, Vector2.ZERO], [.3, 0, 0, Vector2(.7, 0)], [.3, 0, 0, Vector2(-.7, 0)], [.3, 0, 0, Vector2(0, .7)], [.3, 0, 0, Vector2(0, -.6)], [.3, 25, 0, Vector2(.5, .1)], [.3, -40, 0, Vector2(-.5, .1)], [.45, 60, 0, Vector2(.18, .1)],
				[.7, 0, -12, Vector2(.7, .1)], [.7, 30, 12, Vector2(-.7, .1)], [.7, -65, 0, Vector2(.18, .1)], [.7, 95, 0, Vector2(.18, .1)], [1.6, 0, 0, Vector2(.8, .1)], [1.6, -50, -15, Vector2(-.8, .3)], [3.2, 0, 0, Vector2(.18, .1)], [3.2, 40, 10, Vector2(-.6, .1)]]:
			player.global_basis = from.rotated(Vector3.UP, PI + deg_to_rad(v[1])); mouse.rotation.x = deg_to_rad(v[2]); vela.set("_zoom", v[0]); vela.set("distance", v[0]); vela.set("shift", v[3]); vela.set("_facing", middle)
			await wait(1.6); var worst := Vector2.ZERO; var sum := Vector2.ZERO
			for k in 60: await process_frame; var off: Vector2 = gaze.probe()["off"]; worst = worst.max(off); sum += off / 60.0
			n += 1; var p: Dictionary = gaze.probe(); print("[FILM] eyes ", n, " ", v, " meets ", vela.get("_met"), " off deg mean ", sum.snappedf(.1), " worst ", worst.snappedf(.1), " chest ", (p["chest"] as Vector2).snappedf(1), " head ", (p["head"] as Vector2).snappedf(1)); await shot("eyes_%02d" % n)
	if "turns" in ask: # the eyes while the head turns: the camera is led round her, then stands elsewhere at once
		let_go(); vela.set("long_idle_after", 1e9); moves.play(&"idle", 0.0); var gaze: Node = vela.get("_gaze"); var from := player.global_basis; var middle: Vector3 = vela.get("_facing")
		for v in [["slow", 60.0, .9], ["quick", 150.0, .4], ["jump", 0.0, 0.0]]: # name, degrees/s of the mouse, seconds
			vela.set("_zoom", .75); vela.set("distance", .75); vela.set("shift", Vector2(0, .1)); vela.set("_facing", middle)
			player.global_basis = from.rotated(Vector3.UP, PI + deg_to_rad(-25.0)); await wait(1.5)
			var t := 0.0; var seen := []; var pics := []; var next := 0.0
			if v[0] == "jump": player.rotate_y(deg_to_rad(50.0))
			while t < 1.6:
				await process_frame; var dt := root.get_process_delta_time(); t += dt
				if t < v[2]: player.rotate_y(deg_to_rad(v[1]) * dt)
				var p: Dictionary = gaze.probe(); seen.append([t, (p["chest"] + p["head"]).x, (p["right"].x + p["left"].x) * .5, maxf(p["off"].x, p["off"].y)])
				if t >= next and pics.size() < 10: next += .11; await RenderingServer.frame_post_draw; pics.append(root.get_texture().get_image())
			var off := 0.0; var on := 0.0; var still := 0.0; var late := 0.0
			for i in range(1, seen.size()):
				var a: Array = seen[i - 1]; var b: Array = seen[i]; var d: float = b[0] - a[0]
				if d <= 0.0: continue
				var turning := absf(b[1] - a[1]) / d; var moved := absf(b[2] - a[2])
				off = maxf(off, b[3]); on = b[0] if b[3] > 1.5 else on; still += d if turning > 15.0 and moved / d < 6.0 and b[3] > 1.5 else 0.0; late += moved if turning < 12.0 else 0.0
			print("[FILM] turns ", v[0], ": off the point at most ", snappedf(off, .1), " deg, until ", snappedf(on, .01), " s, stood off it ", snappedf(still, .01), " s, moved after the head ", snappedf(late, .1), " deg, head at ", snappedf(seen[-1][1], .1), " eyes at ", snappedf(seen[-1][2], .1))
			print("[FILM]   eyes/head ", " ".join(range(0, seen.size(), maxi(1, seen.size() / 16)).map(func(i): return "%.1f/%.0f" % [seen[i][2], seen[i][1]])))
			for i in pics.size(): (pics[i] as Image).save_png(out + "turns_%s_%d.png" % [v[0], i])
	if "swim" in ask: # in the deep of the nearest lake: still, then ahead
		let_go(); vela.set("_zoom", 3.2); var land: Dictionary = world.find_children("*", "VividWater", true, false)[0].call("landmarks", Vector3.ZERO)
		var lakes: Array = land.lakes.filter(func(l): return not l.frozen); lakes.sort_custom(func(a, b): return a.area > b.area)
		player.global_position = lakes[0].at + Vector3(0, 4, 0); await wait(12.0); print("[FILM] swim still: sunk ", snappedf(player.call("get_sunk"), .01), " clip ", moves.clip); await shot("swim_still")
		Input.action_press(&"move_forward"); await wait(1.2); print("[FILM] swim ahead: sunk ", snappedf(player.call("get_sunk"), .01), " clip ", moves.clip); await shot("swim_ahead"); Input.action_release(&"move_forward")
	if "slope" in ask: # at the speed of the scene over the hills: what does the camera do that the mouse did not ask for?
		let_go(); var view: Camera3D = vela.get("_view"); Input.action_press(&"move_forward"); var was := view.global_basis; var turned := 0.0; var away := Vector2(9, 0); var side := Vector2(9, -9); var tilt := 0.0
		for k in 900:
			await process_frame; turned = maxf(turned, rad_to_deg(was.get_rotation_quaternion().angle_to(view.global_basis.get_rotation_quaternion()))); var b: float = vela.get("_back"); away = Vector2(minf(away.x, b), maxf(away.y, b))
			var p := view.unproject_position(vela.global_position + Vector3.UP * 1.38).x / root.size.x; side = Vector2(minf(side.x, p), maxf(side.y, p)); tilt = maxf(tilt, rad_to_deg(player.get_floor_normal().angle_to(Vector3.UP)))
		Input.action_release(&"move_forward"); print("[FILM] slope up to deg ", snappedf(tilt, .1), ": camera turned by itself deg ", snappedf(turned, .01), ", distance m ", away.snappedf(.01), ", her place across the screen ", side.snappedf(.001), ", up ", player.up_direction)
	if "circle" in ask: # a run in a circle to the left and to the right: do the locks cross the face? A strip, and the way of the first locks aside
		let_go(); player.set("speed", 5.0); var strip := {}; var spr: Node = vela.get("_springs")
		for turn: float in [1.2, -1.2, 1.21, -1.21]: # the last two without the life of the body, to compare
			vela.get("_life").set("active", absf(turn) == 1.2)
			moves.play(&"idle", 0.0); await wait(1.0); Input.action_press(&"move_forward"); var from := Time.get_ticks_msec(); var n := 0; var most := {}
			while n < 6:
				await RenderingServer.frame_pre_draw; player.rotate_y(root.get_process_delta_time() * turn); look(Vector3(.1, 1.5, 1.9), Vector3(0, 1.3, 0), 32); cam.force_update_transform()
				for l: Dictionary in spr.probe()["locks"]:
					var tip: Vector3 = (l["at"] as PackedVector3Array)[-1]; var inward := -tip.x if "Right" in l["bone"] else tip.x
					if "Side" in l["bone"]: most[l["bone"]] = maxf(most.get(l["bone"], -9.0), inward)
				if Time.get_ticks_msec() - from < 2000 + 230 * n: continue
				n += 1; await RenderingServer.frame_post_draw; strip["circle_%d_%d" % [roundi(turn * 100), n]] = root.get_texture().get_image()
			Input.action_release(&"move_forward"); print("[FILM] circle ", turn, " tips inward mm ", most.keys().map(func(k): return "%s %d" % [k, most[k] * 1000]))
		for name: String in strip: (strip[name] as Image).save_png(out + name + ".png")
	if "start" in ask: # a start and a stop as a strip of pictures. They are written at the end: a file written in between stops the game for 0.1 s
		let_go(); player.set("speed", 5.0); var strip := {}
		for view in [["side", Vector3(1.5, 1.4, .7)], ["front", Vector3(-.5, 1.5, 1.7)]]:
			moves.play(&"idle", 0.0); await wait(1.5); Input.action_press(&"move_forward"); var from := Time.get_ticks_msec(); var n := 0
			while n < 24:
				await RenderingServer.frame_pre_draw; look(view[1], Vector3(0, 1.32, .1), 26); cam.force_update_transform() # after the camera of the game has had its turn
				if n == 12: Input.action_release(&"move_forward")
				if Time.get_ticks_msec() - from < 90 * n: continue
				n += 1; await RenderingServer.frame_post_draw; strip["start_%s_%02d" % [view[0], n]] = root.get_texture().get_image().get_region(Rect2i(450, 100, 700, 700))
		for name: String in strip: (strip[name] as Image).save_png(out + name + ".png")
	if "trace" in ask: # one start step by step: ends of the first lock in her frame (right, up, back; mm from its root), the bodies touched, the root itself
		let_go(); vela.set("wind_by_weather", PackedFloat32Array([0, 0, 0])); moves.play(&"idle", 0.0); var spr: Node = vela.get("_springs"); player.set("speed", 5.0); await wait(1.5)
		Input.action_press(&"move_forward"); var from := Time.get_ticks_msec(); var n := 0
		while n < 34:
			await process_frame
			if Time.get_ticks_msec() - from < 33 * n: continue
			n += 1; var l: Dictionary = spr.probe()["locks"][0]; var row := []
			for i in [1, 3, 5]: row.append(Vector3i((l["at"] as PackedVector3Array)[i] * 1000.0))
			print("[FILM] ", n * 33, " ", row, " nearest to a body mm ", snappedf(l["gap"] * 1000.0, .1))
		Input.action_release(&"move_forward")
	if "blow" in ask: # no pictures, so no hitches: where the first lock points in her frame (back +, right +), and the speed the hair counts with
		let_go(); vela.set("wind_by_weather", PackedFloat32Array([0, 0, 0])); moves.play(&"idle", 0.0); var spr: Node = vela.get("_springs")
		var tried := 0
		for v in [5.0, 20.0, 5.0, 20.0]:
			player.set("speed", v); await wait(1.5); tried += 1
			for what in ["run", "stop"]:
				if what == "run": Input.action_press(&"move_forward")
				else: Input.action_release(&"move_forward")
				var line := []; var from := Time.get_ticks_msec(); var fastest := 0.0; var slow := 99.0; var long := 0.0; var real := 99.0
				while Time.get_ticks_msec() - from < 1500:
					await process_frame; var seen: Dictionary = spr.probe(); fastest = maxf(fastest, seen["speed"]); slow = minf(slow, seen["speed"]); long = maxf(long, root.get_process_delta_time()); real = minf(real, player.get_real_velocity().length())
					if Time.get_ticks_msec() - from > 150 * (line.size() + 1):
						var way: Vector3 = (seen["locks"][0]["at"] as PackedVector3Array)[5].normalized()
						line.append("%d/%d" % [rad_to_deg(asin(way.z)), rad_to_deg(asin(way.x))]); slow = 99.0; long = 0.0; real = 99.0
				print("[FILM] blow at ", v, " ", what, ": back/right deg ", line, " fastest counted ", snappedf(fastest, .1), " true ", snappedf(player.velocity.length(), .1))
	if "fast" in ask: # at the speed of the author's scene: where the hair is in the frame of the head, how far the soft parts turn
		let_go(); moves.play(&"idle", 0.0); player.set("speed", 20.0)
		var spr: Node = vela.get("_springs")
		for what in ["stand", "run", "turn", "stop"]:
			if what == "run": Input.action_press(&"move_forward"); await wait(.4)
			if what == "stop": Input.action_release(&"move_forward")
			var most := {}; var from := Time.get_ticks_msec(); var pic := 0; var into := 1.0; var inside := 0.0
			while Time.get_ticks_msec() - from < 1500:
				await process_frame
				if what == "turn": player.rotate_y(root.get_process_delta_time() * 3.0)
				var seen: Dictionary = spr.probe(); var now := 1.0
				for n: String in seen["soft"]: most[n] = maxf(most.get(n, 0.0), seen["soft"][n])
				for l: Dictionary in seen["locks"]:
					for a: float in l["lean"]: most[l["bone"]] = maxf(most.get(l["bone"], 0.0), a)
					now = minf(now, l["gap"])
				into = minf(into, now); inside += root.get_process_delta_time() if now < -.01 else 0.0
				if Time.get_ticks_msec() - from > 400 * (pic + 1) and pic < 3:
					var p: Vector3 = [Vector3(1.5, 1.4, .5), Vector3(-.8, 1.6, 1.4), Vector3(.5, 1.6, -1.6)][pic]; pic += 1
					vela.set_process(false); look(p, Vector3(0, 1.38, 0), 24); await shot("fast_%s_%d" % [what, pic]); let_go()
			print("[FILM] ", what, " deg ", most.keys().map(func(n): return "%s %d" % [n.replace("Hair", ""), most[n]]), " nearest to a body mm ", snappedf(into * 1000, .1), ", deeper than 10 mm for ms ", roundi(inside * 1000))
	if all or "hair" in ask: # known answers, as in checks/hair.py of the art folder: a tilted head leaves the locks hanging, wind leans them by atan((v / 4.5) squared), then in a breeze
		vela.set_process(false); moves.play(&"idle", 0.0); await wait(.1); moves.freeze(true); vela.get("_gaze").look(Vector3.ZERO, 0.0, false, false); await wait(.6); var sk: Skeleton3D = vela.get("_skeleton"); var spr: Node = vela.get("_springs"); var head := sk.find_bone("Head"); var straight := sk.get_bone_pose_rotation(head)
		for g in [["still", 0.0, 0.0, Vector3.ZERO], ["tilt_right", 30.0, 0.0, Vector3.ZERO], ["tilt_left", -30.0, 0.0, Vector3.ZERO], ["down", 0.0, 30.0, Vector3.ZERO], ["up", 0.0, -30.0, Vector3.ZERO], ["wind_3", 0.0, 0.0, Vector3(-3, 0, 0)], ["wind_6", 0.0, 0.0, Vector3(-4, 0, 4.5)]]:
			sk.set_bone_pose_rotation(head, straight * Quaternion(Vector3.BACK, deg_to_rad(g[1])) * Quaternion(Vector3.RIGHT, deg_to_rad(g[2]))); spr.wind = vela.global_basis * g[3]; look(Vector3(.25, 1.5, 1.9), Vector3(0, 1.38, 0), 24); await wait(2.5)
			var lean := Array(spr.probe()["locks"][0]["lean"]).map(func(a): return snappedf(a, .1))
			print("[FILM] hair ", g[0], ": lean of the pieces against the modelled lock, deg ", lean); await shot("hair_" + g[0])
		sk.set_bone_pose_rotation(head, straight); moves.freeze(false)
	if all or "keys" in ask or "cost" in ask: # the head has to turn before the hair is hung on it
		print("[FILM] order on the skeleton ", (vela.get("_skeleton") as Node).get_children().filter(func(n): return n is SkeletonModifier3D).map(func(n): return (n.get_script() as Script).resource_path.get_file() if n.get_script() else n.get_class()))
	if "swing" in ask: # chest and seat in the game: the largest turn in each quarter of a second, deg
		let_go(); moves.play(&"idle", 0.0); var spr: Node = vela.get("_springs"); player.set("speed", 5.0); await wait(1.0)
		for what in ["stand", "run", "stop", "jump"]:
			if what == "run": Input.action_press(&"move_forward")
			if what == "stop": Input.action_release(&"move_forward")
			if what == "jump": Input.action_press(&"jump")
			var from := Time.get_ticks_msec(); var line := []; var most := Vector2.ZERO
			while Time.get_ticks_msec() - from < 2000:
				await process_frame; var soft: Dictionary = spr.probe()["soft"]; most = most.max(Vector2(maxf(soft["RightBust"], soft["LeftBust"]), maxf(soft["RightGlute"], soft["LeftGlute"])))
				if Time.get_ticks_msec() - from > 250 * (line.size() + 1): line.append("%.1f/%.1f" % [most.x, most.y]); most = Vector2.ZERO
			if what == "jump": Input.action_release(&"jump")
			print("[FILM] swing ", what, " chest/seat deg ", line)
	if "moves" in ask: # at real speeds: does a foot on the ground stay where it is, how quick are the steps, how does it look
		let_go(); var sk: Skeleton3D = vela.get("_skeleton"); player.rotation = Vector3.ZERO
		for pace: float in [1.3, 2.0, 3.5, 5.0, 6.5, 8.0, 10.0, 12.0, 20.0]:
			player.set("speed", pace); Input.action_press(&"move_forward"); await wait(1.2)
			var was := {}; var slides := []; var steps := 0; var down := {}; var from := Time.get_ticks_usec(); var went := 0.0; var last := player.global_position; var ground := 0; var frames := 0
			while Time.get_ticks_usec() - from < 1500000:
				await process_frame; var dt := root.get_process_delta_time(); frames += 1; went += (player.global_position - last).length(); last = player.global_position
				for side: String in ["Right", "Left"]:
					var i := sk.find_bone(side + "Toes"); var at := sk.global_transform * sk.get_bone_global_pose(i).origin; var high := (vela.global_transform.affine_inverse() * at).y; var on := high < .030
					if on and down.get(side, false) and dt > 0.0: slides.append(Vector2(at.x - was[side].x, at.z - was[side].z).length() / dt)
					if on and not down.get(side, false): steps += 1
					ground += int(on); down[side] = on; was[side] = at
			slides.sort(); var n := slides.size()
			print("[FILM] pace ", pace, " true ", snappedf(went / 1.5, .1), " clip ", moves.clip, " steps/s ", snappedf(steps / 1.5, .1), " each foot down share ", snappedf(ground / 2.0 / frames, .01), " slide m/s middle ", snappedf(slides[n / 2], .01) if n else "-", " worst tenth ", snappedf(slides[n * 9 / 10], .01) if n else "-")
			if pace in [1.3, 5.0, 8.0, 12.0, 20.0]:
				for k in 6: Engine.time_scale = 0.0; vela.set_process(false); look(Vector3(3.0, 1.0, .1), Vector3(0, .88, .1), 40); await shot("moves_%d_%d" % [pace, k]); let_go(); await process_frame; await process_frame; Engine.time_scale = 1.0; await wait([.12, .08, .06, .05, .15][[1.3, 5.0, 8.0, 12.0, 20.0].find(pace)])
			Input.action_release(&"move_forward"); await wait(1.0)
	if "ends" in ask: # start, stop, jumps, landing: a picture every so often
		let_go(); player.set("speed", 6.0); player.rotation = Vector3.ZERO; await wait(1.0)
		for what: Array in [["start", .07], ["stop", .09], ["hop", .11], ["leap", .11]]:
			if what[0] == "leap": Input.action_press(&"move_forward"); await wait(1.0)
			if what[0] == "start": Input.action_press(&"move_forward")
			if what[0] == "stop": await wait(.6); Input.action_release(&"move_forward")
			if what[0] in ["hop", "leap"]: Input.action_press(&"jump")
			var clips := []
			for k in 12:
				await wait(what[1]); Input.action_release(&"jump"); clips.append(moves.clip)
				Engine.time_scale = 0.0; vela.set_process(false); look(Vector3(3.0, 1.0, .1), Vector3(0, .88, .1), 40); await shot("ends_%s_%02d" % [what[0], k]); let_go(); await process_frame; await process_frame; Engine.time_scale = 1.0
			print("[FILM] ", what[0], " ", clips); await wait(1.2)
		Input.action_release(&"move_forward")
	if "strike" in ask: # the straight punch out of ease, stance, walk, run, and a stop in the middle: pictures, speed of the fist, way of the feet on the ground
		let_go(); var sk: Skeleton3D = vela.get("_skeleton"); player.rotation = Vector3.ZERO; vela.set("wind_by_weather", PackedFloat32Array([0, 0, 0]))
		var cases := ["ease", "stance", "walk", "run", "halt", "set_off"]
		if cases.any(func(one): return one in ask): cases = cases.filter(func(one): return one in ask) # strike halt run: only these
		for what: String in cases:
			var pace: float = {"walk": 1.6, "run": 6.0, "halt": 5.0, "set_off": 4.0}.get(what, 0.0); player.set("speed", maxf(pace, 1.0))
			if what != "stance": vela.set("_fists_up", 0.0); moves.play(&"idle", 0.0); await wait(.8)
			if pace > 0.0 and what != "set_off": Input.action_press(&"move_forward"); await wait(1.3)
			for turn in 2: # first in one go, measured; then again, stopped for the pictures
				if turn == 1: await wait(.35 if pace > 0.0 or what == "stance" else 0.0)
				if turn == 1 and what == "ease": vela.set("_fists_up", 0.0); moves.play(&"idle", 0.0); await wait(.8)
				if turn == 1 and what in ["halt", "set_off"]:
					if what == "halt": Input.action_press(&"move_forward")
					else: Input.action_release(&"move_forward")
					await wait(1.3)
				player.call("start_move", &"attack"); var from := Time.get_ticks_usec(); var t := 0.0; var was := {}; var fastest := 0.0; var fast_at := 0.0; var farthest := 0.0; var far_at := 0.0; var slid := {"Right": 0.0, "Left": 0.0}; var n := 0; var turned := 0.0; var hand := Vector3.ZERO; var jerk := 0.0
				while t < .8:
					await process_frame; var dt := root.get_process_delta_time(); t += dt
					if t > .1 and what == "halt": Input.action_release(&"move_forward")
					if t > .1 and what == "set_off": Input.action_press(&"move_forward")
					if turn == 0:
						var inv := vela.global_transform.affine_inverse(); var fist := inv * (sk.global_transform * sk.get_bone_global_pose(sk.find_bone("LeftMiddleProximal")).origin)
						was.get_or_add("way", []).append([fist, dt])
						if was["way"].size() > 3: # over three frames: the pose is a frame behind the clock, one long frame would look like a jump
							var w: Array = was["way"]; var v: float = (fist - w[-4][0]).length() / (w[-3][1] + w[-2][1] + w[-1][1]); if v > fastest: fastest = v; fast_at = t
							if -fist.z > farthest: farthest = -fist.z; far_at = t; hand = fist
						for side: String in slid:
							var at := sk.global_transform * sk.get_bone_global_pose(sk.find_bone(side + "Toes")).origin
							if (inv * at).y < .030 and was.has(side): slid[side] += Vector2(at.x - was[side].x, at.z - was[side].z).length()
							if (inv * at).y < .030: was[side] = at
							else: was.erase(side)
							var turn_of := sk.get_bone_pose_rotation(sk.find_bone(side + "UpperArm")); if was.has(side + "a"): jerk = maxf(jerk, rad_to_deg(turn_of.angle_to(was[side + "a"])) / dt / 1000.0)
							was[side + "a"] = turn_of
					elif t >= .045 * n and n < 14:
						Engine.time_scale = 0.0; vela.set_process(false); look(Vector3(2.6, 1.15, -.1), Vector3(0, .92, .15), 40); await shot("strike_%s_%02d" % [what, n]); look(Vector3(-.9, 1.35, 2.5), Vector3(0, .95, 0), 40); await shot("strike_%s_f%02d" % [what, n]); let_go(); await process_frame; await process_frame; Engine.time_scale = 1.0; n += 1
				if turn == 0: print("[FILM] strike ", what, ": fist m/s ", snappedf(fastest, .1), " at s ", snappedf(fast_at, .01), ", farthest m ", snappedf(farthest, .01), " at s ", snappedf(far_at, .01), " (right, up, back) ", hand.snappedf(.01), ", feet slid on the ground mm right ", roundi(slid["Right"] * 1000), " left ", roundi(slid["Left"] * 1000), ", quickest arm 1000 deg/s ", snappedf(jerk, .1), ", clip ", moves.clip)
			Input.action_release(&"move_forward")
			if what == "stance": await wait(4.6); print("[FILM] after the stance ", moves.clip); await wait(.8); print("[FILM] .. ", moves.clip)
			await wait(.6)
	if "beast" in ask: # the four blows at the dummy of the key L, as the player sees them: out of ease, then on the run
		let_go(); player.rotation = Vector3.ZERO
		for blow in [["jab", &"attack", &"", .1], ["hook", &"attack", &"move_left", .35], ["kick", &"trial_kick", &"", 0.0], ["shove", &"trial_shove", &"", .1], ["run_jab", &"attack", &"move_forward", 0.0], ["run_kick", &"trial_kick", &"move_forward", 0.0]]:
			vela.set("_fists_up", 0.0); player.velocity = Vector3.ZERO; await wait(.5)
			var press := func(action: StringName, down: bool): var e := InputEventAction.new(); e.action = action; e.pressed = down; Input.parse_input_event(e)
			press.call(&"debug_dummy", true); press.call(&"debug_dummy", false); await wait(.8)
			var runs: bool = blow[0].begins_with("run")
			player.global_position += player.global_basis.z * (4.0 if runs else -blow[3]); await wait(.4)
			if runs: player.set("speed", 6.0); press.call(blow[2], true); await wait(.55 if blow[0] == "run_jab" else .4)
			elif blow[2]: press.call(blow[2], true); await process_frame
			press.call(blow[1], true); press.call(blow[1], false); await process_frame
			if blow[2] and not runs: press.call(blow[2], false)
			for n in 16:
				await shot("beast_%s_%02d" % [blow[0], n])
				for i in 2 if n < 10 else 8: await process_frame
			if runs: press.call(blow[2], false); await wait(.5)
	if "cost" in ask: # what she and the smoothing of edges cost: GPU ms, frames a second
		let_go(); vela.set("_zoom", 1.6); vela.set("shift", Vector2(.18, .1)); RenderingServer.viewport_set_measure_render_time(root.get_viewport_rid(), true)
		for m in ["without", "her", "her_smaa", "her_msaa2", "her_msaa4"]:
			vela.set_process(m != "without"); (vela.get("_model") as Node3D).visible = m != "without"; (vela.get("_model") as Node3D).process_mode = Node.PROCESS_MODE_INHERIT if m != "without" else Node.PROCESS_MODE_DISABLED
			root.screen_space_aa = Viewport.SCREEN_SPACE_AA_SMAA if m == "her_smaa" else Viewport.SCREEN_SPACE_AA_DISABLED
			root.msaa_3d = {"her_msaa2": Viewport.MSAA_2X, "her_msaa4": Viewport.MSAA_4X}.get(m, Viewport.MSAA_DISABLED)
			await wait(.6); var gpu := 0.0; var from := Time.get_ticks_usec()
			for i in 300: await process_frame; gpu += RenderingServer.viewport_get_measured_render_time_gpu(root.get_viewport_rid())
			print("[FILM] ", m, " gpu ms ", snappedf(gpu / 300, .01), " frame ms ", snappedf((Time.get_ticks_usec() - from) / 300000.0, .01)); await shot("aa_" + m)
	quit()
