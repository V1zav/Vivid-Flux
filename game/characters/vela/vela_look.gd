extends RefCounted
## Dresses the bare model in its drawn look: shaders for skin, hair, eyes and lines with the numbers
## and pictures that vela_export.py wrote beside it. The materials of the model are only names.

const HERE := "res://characters/vela/"
const SHADERS := {
	"skin": preload("res://characters/vela/vela_skin.gdshader"),
	"hair": preload("res://characters/vela/vela_hair.gdshader"),
	"flat": preload("res://characters/vela/vela_flat.gdshader"),
	"veil": preload("res://characters/vela/vela_veil.gdshader"),
	"line": preload("res://characters/vela/vela_line.gdshader"),
}

const WEAVES: Array[String] = ["VL_Top", "VL_Pants", "VL_Trim"] # their order: channels of vela_weave.png


## -> the materials by name
static func dress(model: Node3D, data: Dictionary, scene: Environment) -> Dictionary:
	var numbers: Dictionary = data["materials"]
	var made := {}
	for mesh: MeshInstance3D in model.find_children("*", "MeshInstance3D", true, false):
		for i in mesh.mesh.get_surface_count():
			var was := mesh.mesh.surface_get_material(i)
			var name := was.resource_name if was else ""
			if not made.has(name):
				made[name] = _make(name, numbers.get(name, {}), data)
				_undo_tonemap(made[name], scene)
				if made[name].next_pass:
					_undo_tonemap(made[name].next_pass, scene)
			mesh.set_surface_override_material(i, made[name])
	return made


static func _make(name: String, numbers: Dictionary, data: Dictionary) -> ShaderMaterial:
	var m := ShaderMaterial.new()
	match numbers.get("kind", ""):
		"VL_Skin":
			m.shader = SHADERS["skin"]
			if name == "VL_Skin":
				m.set_shader_parameter(&"paint", load(HERE + "vela_face.png"))
				m.set_shader_parameter(&"marks", load(HERE + "vela_marks.png"))
				m.set_shader_parameter(&"map", load(HERE + "vela_body.png"))
				m.set_shader_parameter(&"has_map", true)
			elif WEAVES.has(name):
				m.set_shader_parameter(&"threads", load(HERE + "vela_weave.png"))
				m.set_shader_parameter(&"thread_kind", WEAVES.find(name))
				m.set_shader_parameter(&"map", load(HERE + "vela_cloth.png"))
				m.set_shader_parameter(&"has_map", true)
				if name == "VL_Top":
					m.set_shader_parameter(&"pulled", load(HERE + "vela_pull.png"))
					m.set_shader_parameter(&"has_pull", true)
			m.next_pass = _line(numbers["Line Color"] if name == "VL_Skin" else data["materials"]["VL_Line_ink"]["Albedo"], data["outline_mm"]["skin"])
		"VL_Hair":
			m.shader = SHADERS["hair"]
		_:
			if name == "VL_Line":
				return _line(data["materials"]["VL_Hair"]["Line"], data["outline_mm"]["hair"])
			m.shader = SHADERS["veil" if name == "VL_Eye_shade" else "flat"]
			if name == "VL_Eye_shade":
				m.set_shader_parameter(&"alpha", data["eye_shade"])
			if name == "VL_Iris":
				m.set_shader_parameter(&"paint", load(HERE + "vela_iris.png"))
				return m # the picture is finished, its colour is not a tint
	for key: String in numbers:
		if key == "kind":
			continue
		var value: Variant = numbers[key]
		if value is Array:
			value = Color(value[0], value[1], value[2])
		var uniform := key.to_lower().replace(" ", "_")
		m.set_shader_parameter("light_" if uniform == "light" else uniform, value)
	return m


static func _line(colour: Array, millimetres: float) -> ShaderMaterial:
	var m := ShaderMaterial.new()
	m.shader = SHADERS["line"]
	m.set_shader_parameter(&"albedo", Color(colour[0], colour[1], colour[2]))
	m.set_shader_parameter(&"width", millimetres * 0.001)
	return m


## The curve of AgX as RendererEnvironmentStorage::environment_get_tonemap_parameters (4.6) has it.
static func _undo_tonemap(m: ShaderMaterial, scene: Environment) -> void:
	if scene == null or scene.tonemap_mode != Environment.TONE_MAPPER_AGX:
		return
	var contrast := scene.tonemap_agx_contrast
	var middle := pow(0.18, contrast)
	var toe := (1.0 / 0.18 - 1.0) * middle
	var slope := contrast * pow(0.18, contrast - 1.0) * toe / pow(middle + toe, 2.0)
	var white := maxf(2.0, scene.tonemap_agx_white)
	m.set_shader_parameter(&"tone_curve", Vector4(contrast, toe, slope, pow(white - 0.18, 2.0) / 0.82 * slope))
	m.set_shader_parameter(&"tone_exposure", scene.tonemap_exposure)
