extends Control
## The chain as a strip: a box for every motion, its touch in red, the way over from the one before it as a wedge.

signal wound(t: float)        # dragged to this second
signal picked(link: int)

const TOP := 34.0             # above it the names of the saved chains and the seconds
const COLOURS: Array[Color] = [Color("3d5a80"), Color("5b4b8a"), Color("2f6f62"), Color("80553d")]

var chain: RefCounted
var time := 0.0
var chosen := -1
var name_of := func(clip: RefCounted) -> String: return clip.title


func _init() -> void:
	custom_minimum_size.y = 84
	focus_mode = Control.FOCUS_NONE


func _x(t: float) -> float:
	return t / maxf(chain.length, 0.001) * size.x


func _draw() -> void:
	draw_rect(Rect2(Vector2.ZERO, size), Color("16161d"))
	if chain == null: return
	var font := get_theme_default_font()
	for i in chain.links.size():
		var link: RefCounted = chain.links[i]
		var box := Rect2(_x(link.begins) + 1.0, TOP, maxf(_x(link.lasts()) - 2.0, 2.0), size.y - TOP - 2.0)
		draw_rect(box, COLOURS[i % COLOURS.size()].lightened(0.15 if i == chosen else 0.0))
		if link.over > 0.0 and (i > 0 or chain.circle):
			var w := minf(_x(link.over), box.size.x)
			draw_colored_polygon(PackedVector2Array([box.position, box.position + Vector2(w, 0.0), box.position + Vector2(0.0, box.size.y)]), Color(1, 1, 1, 0.13))
		if i == chosen: draw_rect(box, Color("ffb060"), false, 2.0)
		if link.clip.marks.size() > 1:
			var touch: float = (link.clip.marks[1] - link.from) / link.speed
			if touch > 0.0 and touch < link.lasts(): draw_line(Vector2(_x(link.begins + touch), TOP), Vector2(_x(link.begins + touch), size.y - 2.0), Color("ff6040"), 2.0)
		var label: String = name_of.call(link.clip) + (" ⇄" if link.mirrored else "")
		if box.size.x > 24.0: draw_string(font, box.position + Vector2(6.0, 28.0), label, HORIZONTAL_ALIGNMENT_LEFT, box.size.x - 8.0, 14)
		if link.part != "" and (i == 0 or chain.links[i - 1].part != link.part):
			var last: int = i
			while last + 1 < chain.links.size() and chain.links[last + 1].part == link.part: last += 1
			var wide: float = _x(chain.links[last].begins + chain.links[last].lasts() - link.begins) - 3.0
			draw_rect(Rect2(_x(link.begins) + 1.0, TOP - 3.0, wide, 2.0), Color("ffb060"))
			if wide > 24.0: draw_string(font, Vector2(_x(link.begins) + 4.0, TOP - 7.0), link.part, HORIZONTAL_ALIGNMENT_LEFT, wide - 4.0, 13, Color("ffd0a0"))
	var step := 0.1 if chain.length < 3.0 else 0.5 if chain.length < 12.0 else 1.0 if chain.length < 40.0 else 5.0
	for k in int(chain.length / step) + 1:
		draw_line(Vector2(_x(k * step), 8.0 if k % 5 else 3.0), Vector2(_x(k * step), 11.0), Color(1, 1, 1, 0.35))
	draw_line(Vector2(_x(time), 0.0), Vector2(_x(time), size.y), Color.WHITE, 2.0)


func _gui_input(event: InputEvent) -> void:
	var held: bool = event is InputEventMouseMotion and (event.button_mask & MOUSE_BUTTON_MASK_LEFT) != 0
	var down: bool = event is InputEventMouseButton and event.pressed and event.button_index == MOUSE_BUTTON_LEFT
	if chain == null or chain.links.is_empty() or not (held or down): return
	var t: float = clampf(event.position.x / size.x, 0.0, 1.0) * chain.length
	if down: picked.emit(chain.find(t))
	wound.emit(t)
	accept_event()
