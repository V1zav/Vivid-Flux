extends Node3D
## Refraction beam VFX (presentation only, GPU particles).
##
## Drop this node anywhere in the scene. It auto-finds the VividPlayer, listens for its
## `magic_beam(from, to, element, segment)` signal (from C++ on RMB cast; one per straight piece of a
## refracted path, segment 0 = from the caster) and fires a one-shot GPUParticles3D burst from a fixed
## pool that FILLS the whole beam line from a muzzle (a bit ahead of / below the camera) to the hit
## point. Each particle billboards toward the camera, so the beam is visible from any angle. Colour
## and "form" (spread/gravity) come from the element; particles fade out via a colour ramp.
##
## v5 (2026-08-13): back to the proven billboard-particle path (the mesh-ribbon didn't render);
## fixes vs the first particle build → not blinding (energy≈1, box emission along the line, ramp
## fade), not screen-centred (muzzle offset), and it decays.

@export var player_path: NodePath          # optional; empty → auto-find first VividPlayer
@export var flash_time: float = 0.35        # particle life (the beam's visible duration)
@export var beam_radius: float = 0.16       # visual thickness of the beam volume
@export var muzzle_forward: float = 1.1     # metres ahead of the camera the beam starts
@export var muzzle_down: float = 0.35       # metres below the camera (reads as a hand cast)
@export var particles_per_metre: float = 4.0
@export var quad_size: float = 0.45
@export var energy: float = 1.0             # brightness (keep ~1 to avoid blinding)
@export var debug_log: bool = false

# Element colour and "form" come from the player's VividElementData list (ELEMENT-DATA).
const FALLBACK_COLOR := Color(0.85, 0.92, 1.00)
# Emitters created once in _ready (VISION §3.6: no instancing in combat). Overflow reuses the oldest.
const POOL_SIZE := 24

var _player: Node = null
var _pool: Array[GPUParticles3D] = []
var _next := 0
var _warned := false


func _ready() -> void:
	var sh := load("res://vfx/magic_beam.gdshader")
	if sh == null:
		push_error("[VFX] Could not load res://vfx/magic_beam.gdshader")
	# Fade alpha 1 → 0 over the particle life.
	var grad := Gradient.new()
	grad.set_color(0, Color(1, 1, 1, 1))
	grad.set_color(1, Color(1, 1, 1, 0))
	var ramp := GradientTexture1D.new()
	ramp.gradient = grad
	for i in POOL_SIZE:
		_pool.append(_make_emitter(sh, ramp))
	_resolve_player()


# Mesh and materials are per emitter: segments alive at the same time differ in length and colour.
func _make_emitter(sh: Shader, ramp: Texture2D) -> GPUParticles3D:
	var p := GPUParticles3D.new()
	p.one_shot = true
	p.emitting = false
	p.local_coords = false
	p.explosiveness = 1.0    # whole beam appears at once, then fades

	var mat := ShaderMaterial.new()
	mat.shader = sh
	var quad := QuadMesh.new()
	quad.size = Vector2(quad_size, quad_size)
	quad.material = mat
	p.draw_pass_1 = quad

	var proc := ParticleProcessMaterial.new()
	proc.emission_shape = ParticleProcessMaterial.EMISSION_SHAPE_BOX
	proc.direction = Vector3.ZERO
	proc.initial_velocity_min = 0.0
	proc.initial_velocity_max = 0.0
	proc.color_ramp = ramp
	p.process_material = proc
	add_child(p)
	return p


func _process(_dt: float) -> void:
	if _player == null or not is_instance_valid(_player):
		_resolve_player()


func _resolve_player() -> void:
	if player_path != NodePath(""):
		_player = get_node_or_null(player_path)
	if _player == null:
		var scene := get_tree().current_scene
		if scene:
			var found := scene.find_children("*", "VividPlayer", true, false)
			if found.size() > 0:
				_player = found[0]
			else:
				_player = _find_with_signal(scene, "magic_beam")
	if _player and not _player.is_connected("magic_beam", Callable(self, "_on_magic_beam")):
		_player.connect("magic_beam", Callable(self, "_on_magic_beam"))
		if debug_log:
			print("[VFX] Connected to magic_beam on ", _player.get_name())
	elif _player == null and not _warned:
		_warned = true
		push_warning("[VFX] No VividPlayer / magic_beam emitter found in the scene yet.")


func _find_with_signal(n: Node, sig: String) -> Node:
	if n.has_signal(sig):
		return n
	for c in n.get_children():
		var r := _find_with_signal(c, sig)
		if r:
			return r
	return null


func _on_magic_beam(from: Vector3, to: Vector3, element: int, segment: int) -> void:
	var aim := to - from
	var aim_len := aim.length()
	if aim_len < 0.05:
		return
	aim /= aim_len

	# The first segment starts from a muzzle offset (not the camera) so nothing sits on the screen
	# centre / blinds. Later ones start exactly on the wall that sent them.
	var muzzle := from
	if segment == 0:
		muzzle += aim * minf(muzzle_forward, aim_len * 0.5) + Vector3.DOWN * muzzle_down
	var beam_vec := to - muzzle
	var beam_len := beam_vec.length()
	if beam_len < 0.05:
		return
	var beam_dir := beam_vec / beam_len

	var p := _pool[_next]
	_next = (_next + 1) % _pool.size()
	var proc := p.process_material as ParticleProcessMaterial
	var mat := (p.draw_pass_1 as QuadMesh).material as ShaderMaterial

	# Sit at the beam midpoint and aim -Z along the beam so the emission box's long axis covers it.
	p.global_position = (muzzle + to) * 0.5
	if absf(beam_dir.dot(Vector3.UP)) < 0.98:
		p.look_at(to, Vector3.UP)
	else:
		p.look_at(to, Vector3.RIGHT)

	# Fill the whole beam volume (thin box, long along local Z).
	proc.emission_box_extents = Vector3(beam_radius, beam_radius, beam_len * 0.5)
	# Generous visibility AABB so the long beam is never frustum-culled by a small node box.
	var e := beam_len + 8.0
	p.visibility_aabb = AABB(Vector3(-e, -e, -e), Vector3(2.0 * e, 2.0 * e, 2.0 * e))

	# Element colour + "form" (drift) from data, so a new element needs no VFX edit.
	var data: Resource = _player.call("get_element_data", element) if _player and _player.has_method("get_element_data") else null
	proc.gravity = data.beam_gravity if data else Vector3.ZERO
	mat.set_shader_parameter("element_color", data.albedo_color if data else FALLBACK_COLOR)
	mat.set_shader_parameter("energy", energy)

	p.lifetime = flash_time
	p.amount = clampi(int(beam_len * particles_per_metre), 6, 220)
	p.restart()
	p.emitting = true

	if debug_log:
		print("[VFX] beam len=%.1f element=%d segment=%d amount=%d" % [beam_len, element, segment, p.amount])
