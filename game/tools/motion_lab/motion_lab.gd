extends Control
## The workshop of motions: any clip on any character, at any speed, frame by frame, one after another with the transitions of the game.
## Started by tools/motion_lab.cmd, or F6 on motion_lab.tscn. What it shows: docs/tech/MOTION_LAB.md
##
## It reads the model files themselves and looks every second whether one has changed, so a new export appears without the editor.

const Clip := preload("res://tools/motion_lab/motion_clip.gd")
const Figure := preload("res://tools/motion_lab/motion_figure.gd")
const Chain := preload("res://tools/motion_lab/motion_chain.gd")
const Timeline := preload("res://tools/motion_lab/motion_timeline.gd")
const CHARACTERS := "res://characters/"
const SAVED := "цепочка/"     # so begin the keys of saved chains in the list
const MEMORY := "user://motion_lab.cfg"
const FRAME := 1.0 / 60.0
const KINDS: Array[String] = ["glb", "gltf", "fbx", "npz"]
const VIEWS := {"Сбоку": [PI / 2, 0.08], "Спереди": [PI, 0.08], "Три четверти": [PI * 0.8, 0.15], "Сзади": [0.0, 0.2], "Сверху": [PI / 2, 1.2]}

var folders: Array[String] = []
var clips := {}                # "file name/clip": Clip
var _names: Dictionary = JSON.parse_string(FileAccess.get_file_as_string("res://tools/motion_lab/clip_names.json"))
var chain: RefCounted = Chain.new()      # what plays
var _own: RefCounted = chain             # the chain that is being made
var _figure: RefCounted
var _character := ""
var _model: Node3D
var _springs: Node
var _seen := {}                # path: when it was changed
var _time := 0.0
var _first := true
var _plays := true
var _rate := 1.0
var _chosen := -1
var _turns: Array[Quaternion] = []
var _places := PackedVector3Array()
var _turn := Vector2(PI / 2, 0.08) # of the camera
var _far := 4.2
var _at := Vector3(0, 0.9, 0)
var _filling := false
var _since_look := 0.0

var _world: Node3D
var _camera: Camera3D
var _ground: ShaderMaterial
var _environment: Environment
var _tree: Tree
var _search: LineEdit
var _who: OptionButton
var _strip: Control
var _play: Button
var _rate_box: SpinBox
var _rate_bar: HSlider
var _clock: Label
var _says: Label
var _as_fight: CheckBox
var _circle: CheckBox
var _solo_note: Label
var _row: HFlowContainer
var _fields := {}
var _saved := {}               # name: when the file was changed
var _name: LineEdit


func _ready() -> void:
	get_window().title = "Мастерская движений — Vivid Flux"
	get_window().min_size = Vector2i(1100, 640)
	Engine.max_fps = 0
	_build_window()
	_build_world()
	var memory := ConfigFile.new()
	memory.load(MEMORY)
	for folder: String in memory.get_value("lab", "folders", []): folders.append(folder)
	var recordings := ProjectSettings.globalize_path("res://").path_join("../../art/characters/vela/mocap").simplify_path()
	if DirAccess.dir_exists_absolute(recordings) and not recordings in folders: folders.append(recordings)
	for one in DirAccess.get_directories_at(CHARACTERS):
		if _model_of(one) != "": _who.add_item(one)
	if _who.item_count == 0:
		_say("Нет ни одного персонажа с моделью в " + CHARACTERS)
		return
	_look_for_files()
	_look_for_chains()
	_wear(_who.get_item_text(0))
	get_window().files_dropped.connect(_on_files_dropped)
	if not clips.is_empty(): _show_alone(clips.get(_character + "/fight", clips.values()[0]))


func _process(delta: float) -> void:
	_since_look += delta / maxf(Engine.time_scale, 0.01)
	if _since_look > 1.0:
		_since_look = 0.0
		if _look_for_files(): _refill()
		if _look_for_chains(): _fill_tree()
	if _figure == null or chain.links.is_empty(): return
	if _plays:
		_time += delta # the engine counts it at our speed already: hair and soft parts go as slowly as the body
		if _time >= chain.length:
			if chain.circle:
				_time = fmod(_time, maxf(chain.length, FRAME))
				_first = false
			else:
				_time = chain.length
				_pause(true)
	_draw_pose()


func _draw_pose() -> void:
	_places = chain.pose(_time, _turns, _places, _first)
	_figure.show_pose(_turns, _places)
	_ground.set_shader_parameter(&"gone", chain.way(_time))
	_strip.time = _time
	_strip.queue_redraw()
	var i: int = chain.find(_time)
	var link: RefCounted = chain.links[i]
	var own: float = link.at(_time - link.begins)
	var touch: float = own - link.clip.marks[1] if link.clip.marks.size() > 1 else -1.0
	_clock.text = "%s    кадр %d из %d    %.3f с        всего %.2f из %.2f с%s" % [_name_of(link.clip), roundi(own * 60.0), roundi(link.clip.length * 60.0), own, _time, chain.length,
		"        КАСАНИЕ" if touch >= -0.5 * FRAME and touch < 3.5 * FRAME else ""]


# ---- files

func _model_of(who: String) -> String:
	for kind: String in ["glb", "fbx"]:
		var path := CHARACTERS + who + "/" + who + "." + kind
		if FileAccess.file_exists(path): return path
	return ""


func _data_beside(path: String) -> Dictionary:
	var beside := path.get_basename() + ".json"
	if not FileAccess.file_exists(beside): return {}
	var data: Variant = JSON.parse_string(FileAccess.get_file_as_string(beside))
	return data if data is Dictionary else {}


## Reads what is new or changed. True if something was.
func _look_for_files() -> bool:
	var there: Array[String] = []
	for one in DirAccess.get_directories_at(CHARACTERS):
		for file in DirAccess.get_files_at(CHARACTERS + one):
			if file.get_extension().to_lower() in KINDS: there.append(CHARACTERS + one + "/" + file)
	for folder in folders:
		if folder.get_extension().to_lower() in KINDS: there.append(folder) # a single file
		elif DirAccess.dir_exists_absolute(folder):
			for file in DirAccess.get_files_at(folder):
				if file.get_extension().to_lower() in KINDS: there.append(folder.path_join(file))
	var changed: Array[String] = []
	for path in there:
		var stamp := FileAccess.get_modified_time(path)
		if _seen.get(path, 0) == stamp: continue
		if Time.get_unix_time_from_system() - stamp < 1.0: continue # it is still being written
		_seen[path] = stamp
		changed.append(path)
	for path: String in _seen.keys():
		if not path in there:
			_seen.erase(path)
			_forget_file(path)
			changed.append(path)
	for path in changed:
		if not _seen.has(path): continue
		_forget_file(path)
		var group := path.get_base_dir().get_file() if path.begins_with(CHARACTERS) and path.get_file().get_basename() == path.get_base_dir().get_file() else path.get_file().get_basename()
		if path.get_extension().to_lower() == "npz":
			var one: RefCounted = Clip.from_recording(path)
			if one: clips["записи/" + one.title] = one
			else: _say("Не прочиталось: " + path.get_file())
		else:
			var made: Array = Clip.from_model(path, _data_beside(path))
			for one: RefCounted in made: clips[group + "/" + one.title] = one
			if made.is_empty() and not path.begins_with(CHARACTERS): _say("Нет движений в " + path.get_file())
		if _character != "" and path == _model_of(_character): _wear.call_deferred(_character)
	return not changed.is_empty()


func _forget_file(path: String) -> void:
	for key: String in clips.keys():
		if clips[key].file == path: clips.erase(key)


## After files have changed: the list anew, and every link takes the new clip of its name.
func _refill() -> void:
	_fill_tree()
	if _figure: _figure.forget()
	for c: RefCounted in [chain, _own]:
		for link: RefCounted in c.links:
			for key: String in clips:
				if clips[key].file == link.clip.file and clips[key].title == link.clip.title and clips[key] != link.clip:
					if is_equal_approx(link.to, link.clip.length): link.to = clips[key].length
					link.clip = clips[key]
					link.to = minf(link.to, link.clip.length)
		c.build()
	_say("Файлы обновились")


func _on_files_dropped(files: PackedStringArray) -> void:
	for file in files: _add_folder(file)


func _add_folder(path: String) -> void:
	if not path in folders: folders.append(path)
	var memory := ConfigFile.new()
	memory.set_value("lab", "folders", folders)
	memory.save(MEMORY)
	if _look_for_files(): _refill()


# ---- the character

func _wear(who: String) -> void:
	var path := _model_of(who)
	var scene: Node = Clip.load_scene(path)
	if scene == null: return _say("Модель не прочиталась: " + path)
	if _model: _model.queue_free()
	_character = who
	_model = scene
	_world.add_child(_model)
	for player: AnimationPlayer in _model.find_children("*", "AnimationPlayer", true, false): player.active = false
	var data := _data_beside(path)
	var look := CHARACTERS + who + "/" + who + "_look.gd"
	if ResourceLoader.exists(look) and not data.is_empty(): load(look).dress(_model, data, _environment)
	var skeleton: Skeleton3D = _model.find_children("*", "Skeleton3D", true, false)[0]
	_figure = Figure.new(skeleton)
	_turns.resize(_figure.count)
	_places.resize(_figure.count)
	if data.has("springs"):
		_springs = VividBodySprings.new()
		skeleton.add_child(_springs)
		_springs.setup(data["springs"])
	if clips.has(who + "/fight"): _figure.lend_hands(clips[who + "/fight"])
	for c: RefCounted in [chain, _own]:
		c.figure = _figure
		c.build()
	_fill_tree()


# ---- playing

func _pause(still: bool) -> void:
	_plays = not still
	_play.text = "▶" if still else "❚❚"
	Engine.time_scale = 1.0 if still else _rate # at rest the hair may hang out


func _set_rate(rate: float) -> void:
	_rate = clampf(rate, 0.02, 4.0)
	if _plays: Engine.time_scale = _rate
	_rate_box.set_value_no_signal(_rate * 100.0)
	_rate_bar.set_value_no_signal(log(_rate) / log(2.0))


func _wind(t: float) -> void:
	_time = clampf(t, 0.0, maxf(chain.length - 1e-4, 0.0))
	_first = false


func _step(frames: int) -> void:
	_pause(true)
	var t := (roundf(_time / FRAME) + frames) * FRAME
	_wind(fposmod(t, chain.length) if chain.circle and chain.length > FRAME else t)


func _show(key: String) -> void:
	if key.begins_with(SAVED): _show_saved(key.trim_prefix(SAVED))
	else: _show_alone(clips[key])


## One motion by itself, round and round.
func _show_alone(clip: RefCounted) -> void:
	var alone: RefCounted = Chain.new()
	alone.figure = _figure
	alone.circle = _circle.button_pressed
	alone.add(clip).over = 0.0 if clip.loops else 0.2
	_play_chain(alone)
	_solo_note.text = "Смотришь одно движение: " + _name_of(clip)
	_pause(false)


func _play_chain(which: RefCounted) -> void:
	chain = which
	chain.circle = _circle.button_pressed
	chain.build()
	_strip.chain = chain
	_time = 0.0
	_first = true
	_choose(-1)
	if which == _own: _solo_note.text = "Цепочка: %d" % _own.links.size() if not _own.links.is_empty() else "Цепочка пустая: выбери движения слева и нажми «В цепочку»"


func _show_saved(name: String) -> void:
	var one: RefCounted = Chain.new()
	one.figure = _figure
	var lost: Array[String] = one.take(name, clips)
	if one.links.is_empty(): return _say("Не прочиталась цепочка " + name)
	_play_chain(one)
	_solo_note.text = "Смотришь цепочку: " + name
	_pause(false)
	_say(Chain.saved(name).get("note", "") if lost.is_empty() else "Нет движений: " + ", ".join(lost))


## Single motions and whole saved chains, one after another.
func _to_chain(keys: Array) -> void:
	for key: String in keys:
		var more: RefCounted = Chain.new()
		if key.begins_with(SAVED):
			var name := key.trim_prefix(SAVED)
			if _own.links.is_empty(): _name.text = name
			var lost: Array[String] = more.take(name, clips)
			if not lost.is_empty(): _say("Нет движений: " + ", ".join(lost))
		else: more.add(clips[key])
		for link: RefCounted in more.links:
			var where: int = _chosen + 1 if chain == _own and _chosen >= 0 else _own.links.size()
			if link == more.links[0] and _as_fight.button_pressed and where > 0: Chain.let_go(_own.links[where - 1], link.clip)
			_own.links.insert(where, link)
			if chain == _own and _chosen >= 0: _chosen = where
	var at := _chosen
	_own.figure = _figure
	_play_chain(_own)
	_choose(at)
	_pause(false)


## After a change of a number: it goes on from the same motion.
func _rebuild() -> void:
	chain.build()
	_time = clampf(_time, 0.0, maxf(chain.length - 1e-4, 0.0))


# ---- the window

func _build_window() -> void:
	set_anchors_preset(Control.PRESET_FULL_RECT)
	var all := HSplitContainer.new()
	all.set_anchors_preset(Control.PRESET_FULL_RECT)
	all.split_offset = 0
	add_child(all)
	var left := VBoxContainer.new()
	left.custom_minimum_size.x = 340
	all.add_child(left)
	_who = OptionButton.new()
	_who.item_selected.connect(func(i): _wear(_who.get_item_text(i)))
	left.add_child(_titled("Персонаж", _who))
	_search = LineEdit.new()
	_search.placeholder_text = "Найти движение…"
	_search.clear_button_enabled = true
	_search.text_changed.connect(func(_t): _fill_tree())
	left.add_child(_search)
	_tree = Tree.new()
	_tree.hide_root = true
	_tree.select_mode = Tree.SELECT_MULTI
	_tree.size_flags_vertical = Control.SIZE_EXPAND_FILL
	_tree.tooltip_text = "Щелчок — посмотреть. Двойной щелчок — в цепочку. Ctrl и Shift — выбрать несколько."
	_tree.multi_selected.connect(func(item, _c, on): if on and item.get_metadata(0) and _tree.get_next_selected(_tree.get_next_selected(null)) == null: _show(item.get_metadata(0)))
	_tree.item_activated.connect(func(): _to_chain(_selected()))
	left.add_child(_tree)
	left.add_child(_button("В цепочку", func(): _to_chain(_selected()), "Все выбранные, по порядку списка: движения и целые цепочки"))
	left.add_child(_button("Добавить файлы…", _ask_files, "Модель с движениями (.glb, .fbx) или запись Kimodo (.npz). Можно просто бросить файл или папку в окно"))

	var right := VBoxContainer.new()
	all.add_child(right)
	var box := SubViewportContainer.new()
	box.stretch = true
	box.size_flags_vertical = Control.SIZE_EXPAND_FILL
	box.gui_input.connect(_on_view_input)
	right.add_child(box)
	var view := SubViewport.new()
	view.own_world_3d = true
	view.msaa_3d = Viewport.MSAA_4X
	view.handle_input_locally = false
	box.add_child(view)
	_world = Node3D.new()
	view.add_child(_world)
	var eyes := HBoxContainer.new()
	eyes.position = Vector2(8, 8)
	for name: String in VIEWS: eyes.add_child(_button(name, func(): _turn = Vector2(VIEWS[name][0], VIEWS[name][1]); _at = Vector3(0, 0.9, 0); _far = 4.2; _aim()))
	box.add_child(eyes)

	_clock = Label.new()
	right.add_child(_clock)
	_strip = Timeline.new()
	_strip.chain = chain
	_strip.name_of = _name_of
	_strip.wound.connect(func(t): _pause(true); _wind(t))
	_strip.picked.connect(_choose)
	right.add_child(_strip)

	var keys := HFlowContainer.new()
	right.add_child(keys)
	keys.add_child(_button("⏮", func(): _wind(0.0), "В начало (Home)"))
	keys.add_child(_button("◀ кадр", func(): _step(-1), "На кадр назад (стрелка влево)"))
	_play = _button("❚❚", func(): _pause(_plays), "Пуск и пауза (пробел)")
	_play.custom_minimum_size.x = 56
	keys.add_child(_play)
	keys.add_child(_button("кадр ▶", func(): _step(1), "На кадр вперёд (стрелка вправо)"))
	keys.add_child(_label("   Скорость"))
	for percent: int in [10, 25, 50, 100, 200]: keys.add_child(_button("%d%%" % percent, func(): _set_rate(percent / 100.0)))
	_rate_bar = HSlider.new()
	_rate_bar.min_value = -5.6; _rate_bar.max_value = 2.0; _rate_bar.step = 0.01
	_rate_bar.custom_minimum_size.x = 160
	_rate_bar.size_flags_vertical = Control.SIZE_SHRINK_CENTER
	_rate_bar.focus_mode = Control.FOCUS_NONE
	_rate_bar.value_changed.connect(func(v): _set_rate(pow(2.0, v)))
	keys.add_child(_rate_bar)
	_rate_box = _number(2, 400, 1, 100, func(v): _set_rate(v / 100.0))
	_rate_box.suffix = "%"
	keys.add_child(_rate_box)
	_circle = CheckBox.new()
	_circle.text = "По кругу"
	_circle.button_pressed = true
	_circle.focus_mode = Control.FOCUS_NONE
	_circle.toggled.connect(func(on): chain.circle = on; _rebuild())
	keys.add_child(_circle)

	var made := HFlowContainer.new()
	right.add_child(made)
	_solo_note = Label.new()
	_solo_note.size_flags_horizontal = Control.SIZE_EXPAND_FILL
	_solo_note.clip_text = true
	_solo_note.custom_minimum_size.x = 260
	made.add_child(_solo_note)
	made.add_child(_button("Показать цепочку", func(): _play_chain(_own); _pause(false)))
	made.add_child(_button("Очистить", func(): _own.links.clear(); _play_chain(_own)))
	_as_fight = CheckBox.new()
	_as_fight.text = "Сцеплять как в бою"
	_as_fight.tooltip_text = "Новый удар обрывает прошлый там, где это разрешает игра: на середине возврата. Иначе каждый доигрывает до конца"
	_as_fight.button_pressed = true
	_as_fight.focus_mode = Control.FOCUS_NONE
	made.add_child(_as_fight)
	_name = LineEdit.new()
	_name.placeholder_text = "имя цепочки"
	_name.custom_minimum_size.x = 150
	_name.text_submitted.connect(func(_t): _save_chain())
	made.add_child(_name)
	made.add_child(_button("Сохранить", _save_chain))

	_row = HFlowContainer.new() # goes over into a second line in a narrow window
	right.add_child(_row)
	_row.add_child(_button("◀", func(): _shift(-1), "Поменять местами с предыдущим"))
	_row.add_child(_button("▶", func(): _shift(1), "Поменять местами со следующим"))
	for f: Array in [["speed", "Скорость, %", 5, 400, 1], ["from", "С кадра", 0, 9999, 1], ["to", "По кадр", 1, 9999, 1], ["times", "Повторов", 1, 50, 1], ["over", "Переход, с", 0, 1.5, 0.01]]:
		_row.add_child(_label(" " + f[1]))
		var number := _number(f[2], f[3], f[4], 1, _on_field.bind(f[0]))
		_fields[f[0]] = number
		_row.add_child(number)
	var mirrored := CheckBox.new()
	mirrored.text = "Другая стойка"
	mirrored.tooltip_text = "Отразить: левая рука и нога вместо правой"
	mirrored.focus_mode = Control.FOCUS_NONE
	mirrored.toggled.connect(func(on): _on_field(on, "mirrored"))
	_fields["mirrored"] = mirrored
	_row.add_child(mirrored)
	_row.add_child(_button("Ещё раз", _double, "Поставить следом такое же"))
	_row.add_child(_button("Убрать", _drop, "Delete"))

	_says = Label.new()
	_says.text = "Пробел — пуск и пауза, стрелки — по кадру. В картинке: левая кнопка крутит, средняя двигает, колесо приближает."
	_says.modulate = Color(1, 1, 1, 0.6)
	right.add_child(_says)
	_choose(-1)


func _build_world() -> void:
	_environment = Environment.new()
	_environment.background_mode = Environment.BG_COLOR
	_environment.background_color = Color(0.10, 0.11, 0.14)
	_environment.ambient_light_source = Environment.AMBIENT_SOURCE_COLOR
	_environment.ambient_light_color = Color(0.45, 0.5, 0.65)
	var sky := WorldEnvironment.new()
	sky.environment = _environment
	_world.add_child(sky)
	var sun := DirectionalLight3D.new()
	sun.rotation_degrees = Vector3(-48, 35, 0)
	sun.shadow_enabled = true
	_world.add_child(sun)
	var plane := PlaneMesh.new()
	plane.size = Vector2(40, 40)
	_ground = ShaderMaterial.new()
	_ground.shader = Shader.new()
	_ground.shader.code = "shader_type spatial;
uniform vec2 gone; // metres she has gone to her right and ahead: the ground runs back under her
varying vec2 at;
void vertex() { at = VERTEX.xz; }
void fragment() {
	vec2 p = vec2(at.x + gone.x, at.y - gone.y) * 2.0; // a line every half a metre, every second metre a strong one
	vec2 w = fwidth(p) * 1.2;
	vec2 l = smoothstep(w, vec2(0.0), abs(fract(p - 0.5) - 0.5));
	vec2 m = smoothstep(w * 0.4, vec2(0.0), abs(fract(p * 0.25 - 0.5) - 0.5));
	float far = 1.0 - smoothstep(6.0, 18.0, length(at));
	ALBEDO = vec3(0.17, 0.175, 0.2) + (max(l.x, l.y) * 0.05 + max(m.x, m.y) * 0.1) * far;
	ROUGHNESS = 1.0;
}"
	var floor_mesh := MeshInstance3D.new()
	floor_mesh.mesh = plane
	floor_mesh.material_override = _ground
	_world.add_child(floor_mesh)
	_camera = Camera3D.new()
	_camera.fov = 32
	_world.add_child(_camera)
	_aim()


func _aim() -> void:
	var from := Vector3(sin(_turn.x) * cos(_turn.y), sin(_turn.y), cos(_turn.x) * cos(_turn.y))
	_camera.look_at_from_position(_at + from * _far, _at)


func _on_view_input(event: InputEvent) -> void:
	if event is InputEventMouseMotion:
		if event.button_mask & (MOUSE_BUTTON_MASK_MIDDLE | MOUSE_BUTTON_MASK_RIGHT):
			_at += (-_camera.basis.x * event.relative.x + _camera.basis.y * event.relative.y) * _far * 0.001
		elif event.button_mask & MOUSE_BUTTON_MASK_LEFT:
			_turn.x -= event.relative.x * 0.008
			_turn.y = clampf(_turn.y + event.relative.y * 0.008, -0.3, 1.5)
		_aim()
	elif event is InputEventMouseButton and event.pressed:
		get_viewport().gui_release_focus()
		if event.button_index == MOUSE_BUTTON_WHEEL_UP: _far = maxf(_far * 0.9, 0.5)
		elif event.button_index == MOUSE_BUTTON_WHEEL_DOWN: _far = minf(_far * 1.1, 14.0)
		_aim()


## Before the list gets them: it would walk with the arrows. A field that is being written in keeps its keys.
func _input(event: InputEvent) -> void:
	if not event is InputEventKey or not event.pressed or get_viewport().gui_get_focus_owner() is LineEdit: return
	match event.keycode:
		KEY_SPACE: if not event.echo: _pause(_plays)
		KEY_LEFT: _step(-10 if event.shift_pressed else -1)
		KEY_RIGHT: _step(10 if event.shift_pressed else 1)
		KEY_HOME: _wind(0.0)
		KEY_DELETE: _drop()
		KEY_UP: _set_rate(_rate * 1.25)
		KEY_DOWN: _set_rate(_rate / 1.25)
		_: return
	get_viewport().set_input_as_handled()


func _fill_tree() -> void:
	_tree.clear()
	var root := _tree.create_item()
	var made := {}
	for name: String in _saved:
		if _search.text != "" and not name.containsn(_search.text): continue
		var one: RefCounted = Chain.new()
		one.take(name, clips)
		var lasts := 0.0
		for link: RefCounted in one.links: lasts += link.lasts()
		if not made.has(""): made[""] = _head(root, "Цепочки", false)
		var group: String = "/" + str(Chain.saved(name).get("group", "Мои"))
		if not made.has(group): made[group] = _head(made[""], group.substr(1), false)
		var item := _tree.create_item(made[group])
		item.set_text(0, "%s   %d · %.1f с" % [name, one.links.size(), lasts])
		item.set_tooltip_text(0, ", ".join(one.links.map(func(l): return _name_of(l.clip))))
		item.set_metadata(0, SAVED + name)
	var keys := clips.keys()
	keys.sort_custom(func(a, b): return _order(a) < _order(b))
	for key: String in keys:
		var said := _said(key)
		if _search.text != "" and not key.containsn(_search.text) and not said[1].containsn(_search.text): continue
		var file := key.get_slice("/", 0)
		if not made.has(file):
			made[file] = _head(root, file, clips[key].raw and _search.text == "")
		var above: TreeItem = made[file]
		if said[0] != "":
			var group: String = file + "/" + said[0]
			if not made.has(group): made[group] = _head(above, said[0], false)
			above = made[group]
		var item := _tree.create_item(above)
		item.set_text(0, "%s   %.2f с" % [said[1], clips[key].length])
		item.set_tooltip_text(0, clips[key].title)
		item.set_metadata(0, key)


func _head(above: TreeItem, text: String, folded: bool) -> TreeItem:
	var head := _tree.create_item(above)
	head.set_text(0, text)
	head.set_selectable(0, false)
	head.collapsed = folded
	return head


## Group and name in words of a person, from clip_names.json; a clip that is not there yet goes by its own name.
func _said(key: String) -> Array[String]:
	if clips[key].raw: return ["", clips[key].title]
	for tail: Array in [["", ""], ["_step", ", из покоя"], ["_run", ", на бегу"]]:
		var base: String = clips[key].title.trim_suffix(tail[0])
		for group: String in _names:
			if _names[group].has(base): return [group, _names[group][base] + tail[1]]
	return ["Новое", clips[key].title]


func _name_of(clip: RefCounted) -> String:
	var key: Variant = clips.find_key(clip)
	return _said(key)[1] if key else clip.title


func _order(key: String) -> String:
	var said := _said(key)
	return "%d%s/%d/%s" % [int(clips[key].raw), key.get_slice("/", 0), maxi(_names.keys().find(said[0]), -1) + 1, said[1]]


func _selected() -> Array:
	var keys := []
	var item := _tree.get_next_selected(null)
	while item:
		if item.get_metadata(0): keys.append(item.get_metadata(0))
		item = _tree.get_next_selected(item)
	return keys


func _choose(i: int) -> void:
	_chosen = i if i >= 0 and i < chain.links.size() else -1
	_strip.chosen = _chosen
	for child in _row.get_children():
		if child is Button: child.disabled = _chosen < 0
		elif child is SpinBox: child.editable = _chosen >= 0
	if _chosen < 0: return
	var link: RefCounted = chain.links[_chosen]
	_filling = true
	_fields.speed.value = link.speed * 100.0
	_fields.from.value = roundi(link.from * 60.0)
	_fields.to.value = roundi(link.to * 60.0)
	_fields.times.value = link.times
	_fields.over.value = link.over
	_fields.mirrored.button_pressed = link.mirrored
	_filling = false


func _on_field(value: Variant, what: String) -> void:
	if _filling or _chosen < 0: return
	var link: RefCounted = chain.links[_chosen]
	match what:
		"speed": link.speed = value / 100.0
		"from": link.from = clampf(value * FRAME, 0.0, link.to - FRAME)
		"to": link.to = clampf(value * FRAME, link.from + FRAME, link.clip.length)
		_: link.set(what, value)
	_rebuild()


func _shift(by: int) -> void:
	var to := _chosen + by
	if _chosen < 0 or to < 0 or to >= chain.links.size(): return
	var link: RefCounted = chain.links[_chosen]
	chain.links[_chosen] = chain.links[to]
	chain.links[to] = link
	_rebuild()
	_choose(to)


func _double() -> void:
	if _chosen < 0: return
	var was: RefCounted = chain.links[_chosen]
	var link: RefCounted = chain.add(was.clip, _chosen + 1)
	for what: String in ["speed", "from", "to", "times", "over", "mirrored"]: link.set(what, was.get(what))
	_rebuild()
	_choose(_chosen + 1)


func _drop() -> void:
	if _chosen < 0 or chain != _own: return
	chain.links.remove_at(_chosen)
	_rebuild()
	_choose(mini(_chosen, chain.links.size() - 1))


# ---- chains on the disk: plain numbers, so that whoever builds the moves can read them

## Reads which chains there are. True if something is new or changed. By groups, the short ones first.
func _look_for_chains() -> bool:
	var there := {}
	if DirAccess.dir_exists_absolute(Chain.SAVES):
		for file in DirAccess.get_files_at(Chain.SAVES):
			if file.get_extension() == "json": there[file.get_basename()] = FileAccess.get_modified_time(Chain.SAVES + file)
	if there.size() == _saved.size() and there.keys().all(func(name): return _saved.get(name) == there[name]): return false
	var sizes := {}
	for name: String in there:
		var data: Dictionary = Chain.saved(name)
		sizes[name] = "%s/%03d/%s" % [data.get("group", "Мои"), data.get("links", []).size(), name]
	var names := there.keys()
	names.sort_custom(func(a, b): return sizes[a] < sizes[b])
	_saved.clear()
	for name: String in names: _saved[name] = there[name]
	return true


func _save_chain() -> void:
	var name := _name.text.strip_edges().validate_filename()
	if name == "" or _own.links.is_empty(): return _say("Нужны имя и хотя бы одно движение в цепочке")
	var rows := []
	for link: RefCounted in _own.links:
		rows.append({"clip": clips.find_key(link.clip), "speed": snappedf(link.speed, 0.001), "from": snappedf(link.from, 0.0001), "to": snappedf(link.to, 0.0001), "times": link.times, "over": snappedf(link.over, 0.001), "mirrored": link.mirrored})
		if link.part != "": rows[-1]["part"] = link.part
	DirAccess.make_dir_recursive_absolute(Chain.SAVES)
	var was: Dictionary = Chain.saved(name)
	var file := FileAccess.open(Chain.SAVES + name + ".json", FileAccess.WRITE)
	file.store_string(JSON.stringify({"group": was.get("group", "Мои"), "note": was.get("note", ""), "links": rows}, "\t"))
	file.close()
	_look_for_chains()
	_fill_tree()
	_say("Сохранено: resources/motion_chains/" + name + ".json")


func _ask_files() -> void:
	var ask := FileDialog.new()
	ask.access = FileDialog.ACCESS_FILESYSTEM
	ask.use_native_dialog = true
	ask.file_mode = FileDialog.FILE_MODE_OPEN_FILES
	ask.filters = PackedStringArray(["*.glb,*.gltf,*.fbx,*.npz;Движения"])
	add_child(ask)
	ask.files_selected.connect(_on_files_dropped)
	ask.visibility_changed.connect(func(): if not ask.visible: ask.queue_free())
	ask.popup_centered(Vector2i(900, 600))


# ---- small things

func _say(what: String) -> void:
	_says.text = what


func _label(text: String) -> Label:
	var l := Label.new()
	l.text = text
	return l


func _button(text: String, does: Callable, hint := "") -> Button:
	var b := Button.new()
	b.text = text
	b.tooltip_text = hint
	b.focus_mode = Control.FOCUS_NONE # the space bar is for playing
	b.pressed.connect(does)
	return b


func _number(least: float, most: float, step: float, value: float, does: Callable) -> SpinBox:
	var n := SpinBox.new()
	n.min_value = least; n.max_value = most; n.step = step; n.value = value
	n.value_changed.connect(does)
	n.get_line_edit().text_submitted.connect(func(_t): n.get_line_edit().release_focus())
	return n


func _titled(text: String, what: Control) -> HBoxContainer:
	var row := HBoxContainer.new()
	row.add_child(_label(text))
	what.size_flags_horizontal = Control.SIZE_EXPAND_FILL
	row.add_child(what)
	return row
