extends Node3D
## Refraction beam VFX (presentation only).
##
## Drop this node anywhere in the scene. It finds the VividPlayer and listens for its
## `magic_beam(from, to, element, segment, impact)` signal: one per straight piece of a refracted
## path, segment 0 = from the caster, impact = false if it just ran out of range. Each piece is a continuous camera-facing strip plus a flare where
## it hits (magic_beam.gdshader, BEAM-RIBBON). Colour and the drift of the fading light come from the
## element's data. Nodes and materials are created once: no instancing in combat (VISION §3.6).

@export var player_path: NodePath          # optional; empty → auto-find first VividPlayer
@export var flash_time: float = 0.35        # the beam's visible duration, seconds
@export var beam_radius: float = 0.16       # half-width of the glow; the white core is ~1/8 of it
@export var muzzle_offset := Vector3(0.35, -0.35, 0.9) # right, up, forward from the eye (a hand cast)
@export var energy: float = 1.0
@export var debug_log: bool = false

const SHADER := preload("res://vfx/magic_beam.gdshader")
const FALLBACK_COLOR := Color(0.85, 0.92, 1.00)
const POOL_SIZE := 48 # overflow reuses the oldest


class Beam:
	var strip: MeshInstance3D
	var flare: MeshInstance3D
	var age := 1.0

	func param(p_name: StringName, value: Variant) -> void:
		(strip.material_override as ShaderMaterial).set_shader_parameter(p_name, value)
		(flare.material_override as ShaderMaterial).set_shader_parameter(p_name, value)

	func hide() -> void:
		strip.visible = false
		flare.visible = false


var _player: Node = null
var _pool: Array[Beam] = []
var _next := 0
var _warned := false


func _ready() -> void:
	# Enough rows that the strip can twist toward the camera along its length.
	var strip_mesh := PlaneMesh.new()
	strip_mesh.orientation = PlaneMesh.FACE_Z
	strip_mesh.size = Vector2.ONE
	strip_mesh.subdivide_depth = 24
	var flare_mesh := QuadMesh.new()
	for i in POOL_SIZE:
		var b := Beam.new()
		b.strip = _make_part(strip_mesh, false)
		b.flare = _make_part(flare_mesh, true)
		b.hide()
		_pool.append(b)
	_resolve_player()


func _make_part(mesh: Mesh, flare: bool) -> MeshInstance3D:
	var mat := ShaderMaterial.new()
	mat.shader = SHADER
	mat.render_priority = 1 # over the translucent walls the beam passes through
	mat.set_shader_parameter("flare", flare)
	var mi := MeshInstance3D.new()
	mi.mesh = mesh
	mi.material_override = mat
	mi.top_level = true # stays at the world origin; the shader works in world space
	mi.cast_shadow = GeometryInstance3D.SHADOW_CASTING_SETTING_OFF
	add_child(mi)
	mi.global_transform = Transform3D.IDENTITY
	return mi


func _process(delta: float) -> void:
	if _player == null or not is_instance_valid(_player):
		_resolve_player()
	for b in _pool:
		if b.age >= 1.0:
			continue
		b.age = minf(b.age + delta / flash_time, 1.0)
		# Full strength for the first third, then it fades.
		b.param(&"age", smoothstep(0.3, 1.0, b.age))
		if b.age >= 1.0:
			b.hide()


func _resolve_player() -> void:
	if player_path != NodePath(""):
		_player = get_node_or_null(player_path)
	if _player == null:
		var scene := get_tree().current_scene
		if scene:
			var found := scene.find_children("*", "VividPlayer", true, false)
			if found.size() > 0:
				_player = found[0]
	if _player and not _player.is_connected("magic_beam", _on_magic_beam):
		_player.connect("magic_beam", _on_magic_beam)
		if debug_log:
			print("[VFX] Connected to magic_beam on ", _player.get_name())
	elif _player == null and not _warned:
		_warned = true
		push_warning("[VFX] No VividPlayer found in the scene yet.")


func _on_magic_beam(from: Vector3, to: Vector3, element: int, segment: int, impact: bool) -> void:
	var length := from.distance_to(to)
	if length < 0.05:
		return
	var start := from
	if segment == 0:
		# From the hand, not the eye: a beam seen exactly end-on would be a dot.
		var aim := (to - from) / length
		var right := aim.cross(Vector3.UP)
		right = right.normalized() if right.length() > 0.01 else Vector3.RIGHT
		start += right * muzzle_offset.x + right.cross(aim) * muzzle_offset.y \
			+ aim * minf(muzzle_offset.z, length * 0.5)

	var data: Resource = _player.call("get_element_data", element)
	var b := _pool[_next]
	_next = (_next + 1) % _pool.size()
	b.age = 0.0
	b.param(&"age", 0.0)
	b.param(&"beam_from", start)
	b.param(&"beam_to", to)
	b.param(&"radius", beam_radius)
	b.param(&"energy", energy)
	b.param(&"taper", minf(1.5, length * 0.5) if segment == 0 else 0.0)
	b.param(&"element_color", data.albedo_color if data else FALLBACK_COLOR)
	b.param(&"drift", data.beam_gravity if data else Vector3.ZERO)
	# The shader moves the vertices, so culling needs the real bounds.
	b.strip.custom_aabb = AABB(start, Vector3.ZERO).expand(to).grow(beam_radius + 1.0)
	b.flare.custom_aabb = AABB(to, Vector3.ZERO).grow(beam_radius * 4.0)
	b.strip.visible = true
	b.flare.visible = impact

	if debug_log:
		print("[VFX] beam len=%.1f element=%d segment=%d" % [length, element, segment])
