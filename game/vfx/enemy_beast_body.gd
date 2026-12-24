extends Node3D
## Looks of a four-legged enemy: a placeholder until there is a real model. The parent is a
## VividEnemy; this script only listens to it (state_changed, damaged) and never decides anything.
## The danger strip on the ground is the readable part of the telegraph: every enemy uses the same
## colour and shape, the element colours only the beast itself (SPELLCRAFT 8.2).

const DANGER := Color(1.0, 0.22, 0.12)
const BODY_LAYER := 1 << 1 # visual layer of enemy bodies: the strip must not paint them
const SHOULDER := 0.9 # m: what sways is up there
const FALLS_IN := 0.38 # s, a fall from its height
const GETS_UP_IN := 0.6
const SHADER := preload("res://vfx/enemy_beast.gdshader")

static var _mesh: ArrayMesh
static var _material: ShaderMaterial
static var _strip: GradientTexture2D

@export var glow_color := Color(1.0, 0.45, 0.15)
@export var size := 1.0

var _enemy: VividEnemy
var _look: MeshInstance3D
var _danger: Decal
var _tween: Tween
var _now := {} # shader parameters as last set
var _was := 0.0
var _moving := 0.0
var _hit: Node3D # its shape for blows, goes over with it
var _sway := Vector3.ZERO # which way and how far a push tips it, radians, in its own axes
var _fallen := 0.0 # 0 stands .. 1 lies on its side
var _side := 1.0 # which one
var _rises := 0.0 # seconds left until it begins to get up

func _ready() -> void:
	_enemy = get_parent() as VividEnemy
	if _mesh == null:
		_mesh = _build_mesh()
		_material = ShaderMaterial.new()
		_material.shader = SHADER
	_look = MeshInstance3D.new()
	_look.mesh = _mesh
	_look.material_override = _material
	_look.scale = Vector3.ONE * size
	_look.layers = BODY_LAYER
	_look.extra_cull_margin = 0.5
	_look.visibility_range_end = 160.0
	add_child(_look)
	_hit = get_node_or_null(^"Hit")
	_set_look(&"glow_color", glow_color)
	if _enemy == null:
		return
	_enemy.state_changed.connect(_on_state)
	_enemy.damaged.connect(_on_damaged)
	_on_state(_enemy.get_state(), 0.0)

func _process(delta: float) -> void:
	if _enemy == null:
		return
	_tip(delta)
	var walked := _enemy.get_travel()
	if walked == _was and _moving == 0.0:
		return
	var speed := (walked - _was) / maxf(delta, 0.001)
	_was = walked
	_moving = move_toward(_moving, clampf(speed / 5.0, 0.0, 1.0), delta * 6.0)
	_set_look(&"gait", walked)
	_set_look(&"moving", _moving)

## A push tips it over its feet; if they do not hold, it goes down on the side it was pushed to.
func _tip(delta: float) -> void:
	var reel := global_basis.orthonormalized().inverse() * _enemy.get_reel()
	var tilt := atan(_enemy.get_sway() / SHOULDER)
	var wanted := Vector3(reel.z, 0.0, -reel.x).normalized() * minf(tilt, 0.45) if tilt > 0.002 else Vector3.ZERO
	_sway = _sway.lerp(wanted, 1.0 - exp(-18.0 * delta))
	if _enemy.get_state() == VividEnemy.STATE_DOWN:
		_rises -= delta
		_fallen = move_toward(_fallen, 1.0 if _rises > 0.0 else 0.0, delta / (FALLS_IN if _rises > 0.0 else GETS_UP_IN))
	else:
		_fallen = move_toward(_fallen, 0.0, delta / GETS_UP_IN)
	var over := _fallen * _fallen if _rises > 0.0 else smoothstep(0.0, 1.0, _fallen) # falls ever faster
	var at := Transform3D(Basis(Vector3(0, 0, 1), -_side * over * 1.5), Vector3(-_side * 0.35, 0.24, 0.0) * over)
	if _sway.length_squared() > 1e-6:
		at = Transform3D(Basis(_sway.normalized(), _sway.length() * (1.0 - over)), Vector3.ZERO) * at
	if _hit:
		_hit.transform = at
	_look.transform = at.scaled_local(Vector3.ONE * size)

func _set_look(what: StringName, value: Variant) -> void:
	_now[what] = value
	_look.set_instance_shader_parameter(what, value)

func _to(what: StringName, value: float, time: float) -> void:
	_tween.tween_method(func(v: float): _set_look(what, v), _now.get(what, 0.0), value, time)

func _on_state(state: int, duration: float) -> void:
	if _tween:
		_tween.kill()
	if _danger:
		_danger.visible = false
	if state == VividEnemy.STATE_ASLEEP:
		return
	_tween = create_tween().set_parallel()
	var time := maxf(duration, 0.01)
	match state:
		VividEnemy.STATE_IDLE:
			_set_look(&"wounds", 1.0 - _enemy.get_hp() / _enemy.max_hp)
			_set_look(&"fade", 0.0)
			_to(&"crouch", 0.9 if _enemy.role == VividEnemy.ROLE_AMBUSH else 0.0, 0.3)
			_to(&"stretch", 0.0, 0.2)
			_to(&"heat", 0.1 if _enemy.role == VividEnemy.ROLE_AMBUSH else 0.35, 0.3)
		VividEnemy.STATE_ALERT:
			_to(&"heat", 0.9, time)
		VividEnemy.STATE_CHASE:
			_to(&"crouch", 0.0, 0.2)
			_to(&"stretch", 0.0, 0.2)
			_to(&"heat", 0.6, 0.3)
		VividEnemy.STATE_TELEGRAPH:
			_to(&"crouch", 1.0, time * 0.6)
			_to(&"heat", 2.5, time)
			_show_danger(time)
		VividEnemy.STATE_ATTACK:
			_to(&"crouch", 0.0, time * 0.3)
			_to(&"stretch", 1.0, time * 0.3)
		VividEnemy.STATE_RECOVERY: # spent: dark and low, the moment to strike
			_to(&"stretch", 0.0, 0.15)
			_to(&"crouch", 0.7, 0.2)
			_to(&"heat", 0.05, 0.2)
		VividEnemy.STATE_STAGGER: # its feet look for the ground
			_to(&"crouch", 0.35, 0.1)
			_to(&"stretch", 0.0, 0.1)
			_to(&"heat", 0.3, 0.2)
		VividEnemy.STATE_DOWN:
			_rises = duration - GETS_UP_IN
			var pushed := global_basis.x.dot(_enemy.get_reel())
			if absf(pushed) > 0.05: _side = signf(pushed)
			_to(&"crouch", 0.0, 0.1)
			_to(&"stretch", 0.0, 0.1)
			_to(&"heat", 0.1, 0.2)
		VividEnemy.STATE_DYING:
			_set_look(&"wounds", 1.0)
			_to(&"heat", 2.0, time * 0.3)
			_to(&"fade", 1.0, time)

func _on_damaged(_amount: float, hp: float) -> void:
	_set_look(&"wounds", 1.0 - clampf(hp / _enemy.max_hp, 0.0, 1.0))

# The strip the lunge will cover, filling with light until the jump.
func _show_danger(time: float) -> void:
	var kind := _enemy.data
	if kind == null:
		return
	if _danger == null:
		if _strip == null:
			var fall := Gradient.new()
			fall.offsets = PackedFloat32Array([0.0, 0.78, 0.9, 1.0])
			fall.colors = PackedColorArray([Color(1, 1, 1, 0.12), Color(1, 1, 1, 0.3), Color.WHITE, Color(1, 1, 1, 0)])
			_strip = GradientTexture2D.new()
			_strip.gradient = fall
			_strip.fill = GradientTexture2D.FILL_SQUARE
			_strip.fill_from = Vector2(0.5, 0.5)
			_strip.fill_to = Vector2(1.0, 0.5)
			_strip.width = 128
			_strip.height = 128
		_danger = Decal.new()
		_danger.texture_albedo = _strip
		_danger.texture_emission = _strip
		_danger.modulate = DANGER
		_danger.cull_mask = 0xFFFFF & ~BODY_LAYER
		add_child(_danger)
	var reach := kind.lunge_distance + kind.hit_radius
	_danger.size = Vector3(kind.hit_radius * 2.0, 3.0, reach)
	_danger.position = Vector3(0, 0, -reach * 0.5)
	_danger.emission_energy = 0.1
	_danger.albedo_mix = 0.1
	_danger.visible = true
	_tween.tween_property(_danger, "emission_energy", 1.4, time)
	_tween.tween_property(_danger, "albedo_mix", 0.6, time)

# ---------------------------------------------------------------------------
# The mesh: tapered boxes, nose at -Z, about 1 m at the shoulder.

static func _build_mesh() -> ArrayMesh:
	var st := SurfaceTool.new()
	st.begin(Mesh.PRIMITIVE_TRIANGLES)
	var hide := Color(0, 0, 0, 0)
	_limb(st, Vector3(0, 0.78, -0.42), Vector3(0, 0.72, 0.18), Vector2(0.24, 0.27), Vector2(0.16, 0.17), hide, Vector2.ZERO)
	_limb(st, Vector3(0, 0.72, 0.10), Vector3(0, 0.74, 0.58), Vector2(0.16, 0.17), Vector2(0.17, 0.19), hide, Vector2.ZERO)
	# Neck, skull, jaws, ears, eyes: turn around the withers.
	var head := Color(0, 0, 0, 1)
	var withers := Vector2(-0.45, 0.85)
	_limb(st, Vector3(0, 0.86, -0.42), Vector3(0, 1.08, -0.72), Vector2(0.17, 0.19), Vector2(0.12, 0.13), head, withers)
	_limb(st, Vector3(0, 1.10, -0.64), Vector3(0, 1.06, -0.90), Vector2(0.13, 0.13), Vector2(0.11, 0.10), head, withers)
	_limb(st, Vector3(0, 1.06, -0.86), Vector3(0, 1.00, -1.18), Vector2(0.08, 0.065), Vector2(0.045, 0.035), head, withers)
	_limb(st, Vector3(0, 0.97, -0.84), Vector3(0, 0.93, -1.10), Vector2(0.06, 0.025), Vector2(0.03, 0.015), head, withers)
	for side in [-1.0, 1.0]:
		_limb(st, Vector3(0.08 * side, 1.18, -0.68), Vector3(0.12 * side, 1.42, -0.60), Vector2(0.05, 0.03), Vector2(0.006, 0.006), head, withers)
		_limb(st, Vector3(0.095 * side, 1.12, -0.86), Vector3(0.075 * side, 1.105, -0.95), Vector2(0.022, 0.016), Vector2(0.01, 0.006), Color(0, 0, 1, 1), withers)
	# Mane of light along the spine, longest at the neck.
	for i in 7:
		var t := i / 6.0
		var at := Vector3(0, lerpf(1.16, 0.88, t), lerpf(-0.60, 0.35, t))
		var long := lerpf(0.34, 0.12, t)
		var part := Color(0, 0, 0.8, 1.0) if i < 3 else Color(0, 0, 0.8, 0)
		_limb(st, at, at + Vector3(0, long * 0.75, long), Vector2(0.035, 0.07), Vector2(0.004, 0.006), part, withers if i < 3 else Vector2.ZERO)
	# Tail: three joints, the tip burns.
	_limb(st, Vector3(0, 0.82, 0.54), Vector3(0, 0.92, 0.82), Vector2(0.06, 0.06), Vector2(0.06, 0.06), hide, Vector2.ZERO)
	_limb(st, Vector3(0, 0.92, 0.80), Vector3(0, 1.12, 1.00), Vector2(0.06, 0.06), Vector2(0.05, 0.05), Color(0, 0, 0.3, 0), Vector2.ZERO)
	_limb(st, Vector3(0, 1.12, 0.98), Vector3(0, 1.38, 1.02), Vector2(0.05, 0.05), Vector2(0.005, 0.005), Color(0, 0, 0.9, 0), Vector2.ZERO)
	# Legs: a trot, diagonal pairs together.
	for leg in [[-1.0, -0.34, 0.0], [1.0, -0.34, 0.5], [-1.0, 0.44, 0.5], [1.0, 0.44, 0.0]]:
		var x: float = 0.15 * leg[0]
		var z: float = leg[1]
		var c := Color(1, leg[2], 0, 0)
		var hip := Vector2(z, 0.72)
		var knee := Vector3(x, 0.36, z + (0.05 if z < 0.0 else 0.13))
		_limb(st, Vector3(x, 0.78, z), knee, Vector2(0.075, 0.11), Vector2(0.045, 0.05), c, hip)
		_limb(st, knee, Vector3(x, 0.05, z), Vector2(0.045, 0.05), Vector2(0.032, 0.036), c, hip)
		_limb(st, Vector3(x, 0.04, z + 0.05), Vector3(x, 0.03, z - 0.12), Vector2(0.05, 0.04), Vector2(0.04, 0.02), c, hip)
	st.generate_normals()
	return st.commit()

# A box from a to b, half sizes at both ends.
static func _limb(st: SurfaceTool, a: Vector3, b: Vector3, ha: Vector2, hb: Vector2, c: Color, joint: Vector2) -> void:
	var along := (b - a).normalized()
	var x := along.cross(Vector3.UP if absf(along.y) < 0.95 else Vector3.BACK).normalized()
	var y := x.cross(along)
	var p: Array[Vector3] = []
	for end in [[a, ha], [b, hb]]:
		for s in [Vector2(-1, -1), Vector2(1, -1), Vector2(1, 1), Vector2(-1, 1)]:
			p.append(end[0] + x * (s.x * end[1].x) + y * (s.y * end[1].y))
	st.set_smooth_group(-1)
	for q in [[0, 1, 2, 3], [7, 6, 5, 4], [0, 4, 5, 1], [1, 5, 6, 2], [2, 6, 7, 3], [3, 7, 4, 0]]:
		for i in [0, 2, 1, 0, 3, 2]:
			st.set_color(c)
			st.set_uv(joint)
			st.add_vertex(p[q[i]])
