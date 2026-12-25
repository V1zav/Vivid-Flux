extends MeshInstance3D
## What a blow leaves in the air: a pale ribbon behind the limb for a tenth of a second, and a puff where it lands.
## It is drawn through the places of the bones themselves, so it lies where the limb went (LIMB-PATH, COMBAT 13).
## No colour of its own: the elements bring theirs later.

const LIVES := 0.12 # s
const STRENGTH := 0.5
const FIST := 0.05 # m, half the width behind a single point

var _marks: Array[Dictionary] = [] # {a, b, age}, the oldest first
var _drawn := ImmediateMesh.new()
var _puff: GPUParticles3D


func _ready() -> void:
	top_level = true
	global_transform = Transform3D.IDENTITY
	mesh = _drawn
	cast_shadow = GeometryInstance3D.SHADOW_CASTING_SETTING_OFF
	extra_cull_margin = 2.0
	var look := StandardMaterial3D.new()
	look.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
	look.transparency = BaseMaterial3D.TRANSPARENCY_ALPHA
	look.cull_mode = BaseMaterial3D.CULL_DISABLED
	look.vertex_color_use_as_albedo = true
	material_override = look
	_puff = _make_puff()
	add_child(_puff)


## `ends`: the near and the far end of the limb now, or the fist alone, or nothing when it does not strike.
func follow(ends: Array, delta: float) -> void:
	if _marks.is_empty() and ends.is_empty():
		return
	for mark in _marks:
		mark.age += delta
	while not _marks.is_empty() and _marks[0].age > LIVES:
		_marks.pop_front()
	if not ends.is_empty():
		_marks.append({a = ends[0], b = ends[-1], age = 0.0})
	_drawn.clear_surfaces()
	if _marks.size() < 2:
		return
	var eye := get_viewport().get_camera_3d().global_position
	_drawn.surface_begin(Mesh.PRIMITIVE_TRIANGLE_STRIP)
	for i in _marks.size():
		var mark := _marks[i]
		var left: float = 1.0 - mark.age / LIVES
		var bright := Color(1, 1, 1, STRENGTH * left * left)
		var wide := Vector3.ZERO
		if mark.a == mark.b: # a point leaves a band that faces the eye
			var way: Vector3 = _marks[mini(i + 1, _marks.size() - 1)].b - _marks[maxi(i - 1, 0)].b
			wide = way.cross(eye - mark.b).normalized() * FIST * left
		_drawn.surface_set_color(bright if wide != Vector3.ZERO else Color(1, 1, 1, 0))
		_drawn.surface_add_vertex(mark.a - wide)
		_drawn.surface_set_color(bright)
		_drawn.surface_add_vertex(mark.b + wide)
	_drawn.surface_end()


## The limb met something: `push` is what the target got, nothing for a wall.
func burst(move: VividMove, at: Vector3, push: Vector3, _balance: int) -> void:
	if move.push_force == 0.0:
		puff(at, push)


func puff(at: Vector3, push: Vector3) -> void:
	_puff.global_position = at
	_puff.amount_ratio = clampf(push.length() / 60.0, 0.25, 1.0) if push != Vector3.ZERO else 0.4
	(_puff.process_material as ParticleProcessMaterial).direction = push.normalized() if push != Vector3.ZERO else Vector3.UP
	_puff.restart()


func _make_puff() -> GPUParticles3D:
	var flies := ParticleProcessMaterial.new()
	flies.spread = 55.0
	flies.initial_velocity_min = 1.0
	flies.initial_velocity_max = 4.5
	flies.damping_min = 8.0
	flies.damping_max = 14.0
	flies.gravity = Vector3.ZERO
	flies.scale_min = 0.4
	var fades := Gradient.new()
	fades.set_color(0, Color(1, 1, 1, 0.8))
	fades.set_color(1, Color(1, 1, 1, 0))
	var ramp := GradientTexture1D.new()
	ramp.gradient = fades
	flies.color_ramp = ramp
	var disc := GradientTexture2D.new()
	disc.gradient = Gradient.new()
	disc.gradient.set_color(0, Color.WHITE)
	disc.gradient.set_color(1, Color(1, 1, 1, 0))
	disc.fill = GradientTexture2D.FILL_RADIAL
	disc.fill_from = Vector2(0.5, 0.5)
	disc.fill_to = Vector2(1.0, 0.5)
	disc.width = 32
	disc.height = 32
	var dot := QuadMesh.new()
	dot.size = Vector2(0.06, 0.06)
	var look := StandardMaterial3D.new()
	look.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
	look.transparency = BaseMaterial3D.TRANSPARENCY_ALPHA
	look.billboard_mode = BaseMaterial3D.BILLBOARD_PARTICLES
	look.vertex_color_use_as_albedo = true
	look.albedo_texture = disc
	dot.material = look
	var puff := GPUParticles3D.new()
	puff.top_level = true
	puff.process_material = flies
	puff.draw_pass_1 = dot
	puff.amount = 28
	puff.lifetime = 0.28
	puff.explosiveness = 1.0
	puff.one_shot = true
	puff.emitting = false
	return puff
