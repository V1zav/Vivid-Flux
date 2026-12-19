extends Node3D
## Refraction beam VFX (presentation only, GPU particles).
##
## Drop this node anywhere in the scene. It auto-finds the VividPlayer, listens for its
## `magic_beam(from, to, element)` signal (from C++ on RMB cast) and fires a one-shot GPUParticles3D
## burst that FILLS the whole beam line from a muzzle (a bit ahead of / below the camera) to the hit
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

const ELEMENT_COLORS := [
	Color(0.85, 0.92, 1.00),  # Light
	Color(1.00, 0.45, 0.14),  # Inferno (fire)
	Color(0.35, 0.80, 1.00),  # Tide (ice)
	Color(0.72, 1.00, 0.86),  # Squall (storm)
	Color(0.85, 0.70, 0.38),  # Monolith (earth)
]

var _player: Node = null
var _particles: GPUParticles3D
var _mat: ShaderMaterial
var _proc: ParticleProcessMaterial
var _warned := false


func _ready() -> void:
	_particles = GPUParticles3D.new()
	_particles.one_shot = true
	_particles.emitting = false
	_particles.local_coords = false
	_particles.explosiveness = 1.0    # whole beam appears at once, then fades
	add_child(_particles)

	var quad := QuadMesh.new()
	quad.size = Vector2(quad_size, quad_size)
	_mat = ShaderMaterial.new()
	var sh := load("res://vfx/magic_beam.gdshader")
	if sh == null:
		push_error("[VFX] Could not load res://vfx/magic_beam.gdshader")
	_mat.shader = sh
	quad.material = _mat
	_particles.draw_pass_1 = quad

	_proc = ParticleProcessMaterial.new()
	_proc.emission_shape = ParticleProcessMaterial.EMISSION_SHAPE_BOX
	_proc.direction = Vector3.ZERO
	_proc.initial_velocity_min = 0.0
	_proc.initial_velocity_max = 0.0
	# Fade alpha 1 → 0 over the particle life.
	var grad := Gradient.new()
	grad.set_color(0, Color(1, 1, 1, 1))
	grad.set_color(1, Color(1, 1, 1, 0))
	var ramp := GradientTexture1D.new()
	ramp.gradient = grad
	_proc.color_ramp = ramp
	_particles.process_material = _proc

	_resolve_player()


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


func _on_magic_beam(from: Vector3, to: Vector3, element: int) -> void:
	var aim := to - from
	var aim_len := aim.length()
	if aim_len < 0.05:
		return
	aim /= aim_len

	# Start from a muzzle offset (not the camera) so nothing sits on the screen centre / blinds.
	var muzzle := from + aim * muzzle_forward + Vector3.DOWN * muzzle_down
	var beam_vec := to - muzzle
	var beam_len := beam_vec.length()
	if beam_len < 0.05:
		return
	var beam_dir := beam_vec / beam_len

	# Sit at the beam midpoint and aim -Z along the beam so the emission box's long axis covers it.
	global_position = (muzzle + to) * 0.5
	if absf(beam_dir.dot(Vector3.UP)) < 0.98:
		look_at(to, Vector3.UP)
	else:
		look_at(to, Vector3.RIGHT)

	# Fill the whole beam volume (thin box, long along local Z).
	_proc.emission_box_extents = Vector3(beam_radius, beam_radius, beam_len * 0.5)
	# Generous visibility AABB so the long beam is never frustum-culled by a small node box.
	var e := beam_len + 8.0
	_particles.visibility_aabb = AABB(Vector3(-e, -e, -e), Vector3(2.0 * e, 2.0 * e, 2.0 * e))

	# Element "form": a little drift so elements read differently.
	match element:
		1: _proc.gravity = Vector3(0, 5, 0)     # Inferno rises
		2: _proc.gravity = Vector3(0, -1.5, 0)  # Tide settles
		4: _proc.gravity = Vector3(0, -4, 0)    # Monolith heavy
		_: _proc.gravity = Vector3.ZERO

	var idx: int = clampi(element, 0, ELEMENT_COLORS.size() - 1)
	_mat.set_shader_parameter("element_color", ELEMENT_COLORS[idx])
	_mat.set_shader_parameter("energy", energy)

	_particles.lifetime = flash_time
	_particles.amount = clampi(int(beam_len * particles_per_metre), 24, 220)
	_particles.restart()
	_particles.emitting = true

	if debug_log:
		print("[VFX] beam len=%.1f element=%d amount=%d" % [beam_len, element, _particles.amount])
