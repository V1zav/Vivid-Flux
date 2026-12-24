// Vela: what the shaders of skin, hair, eyes and lines share. The maths is that of the node groups VL_Skin / VL_Hair
// in Blender (art/characters/vela, vela_look.py); the numbers come from vela.json, i.e. from her sliders.
render_mode ambient_light_disabled, specular_disabled;

uniform float sun_tint : hint_range(0, 1) = 0.2; // how much of the colour of the sun she takes
// The picture is drawn in finished colours, and the tonemapper of the scene (AgX) washes them out. So it is undone in
// advance: tone_curve = contrast, toe, slope, shoulder as Godot 4.6 computes them; exposure 0 = no such tonemapper.
uniform vec4 tone_curve = vec4(1.25, 0.0, 1.0, 1.0);
uniform float tone_exposure = 0.0;

float step_at(float x, float at, float soft) { return smoothstep(at - soft * 0.5, at + soft * 0.5, x); }

vec3 before_tonemap(vec3 c) {
	c = max(c, vec3(0.0));
	if (tone_exposure <= 0.0) return c;
	const mat3 inset = mat3(vec3(0.544814746488245, 0.140416948464053, 0.0888104196149096),
			vec3(0.373787398372697, 0.754137554567394, 0.178871756420858), vec3(0.0813978551390581, 0.105445496968552, 0.732317823964232));
	const mat3 outset = mat3(vec3(1.96488741169489, -0.299313364904742, -0.164352742528393),
			vec3(-0.855988495690215, 1.32639796461980, -0.238183969428088), vec3(-0.108898916004672, -0.0270845997150571, 1.40253671195648));
	const float cross_at = 0.18;
	const float top = 1.0 - cross_at;
	vec3 y = clamp(inverse(outset) * c, vec3(1e-4), vec3(0.93));
	vec3 toe = pow(tone_curve.y * y / (1.0 - y), vec3(1.0 / tone_curve.x));
	// y = k s (1 + s / w) / (1 + k s / top), solved for s
	float k = tone_curve.z, a = k / tone_curve.w;
	vec3 d = y - cross_at;
	vec3 b = k - d * k / top;
	vec3 shoulder = (-b + sqrt(b * b + 4.0 * a * max(d, vec3(0.0)))) / (2.0 * a) + cross_at;
	return max(inverse(inset) * mix(shoulder, toe, lessThan(y, vec3(cross_at))), vec3(0.0)) / tone_exposure;
}

vec3 in_sun(vec3 sun) { return mix(vec3(dot(sun, vec3(0.2126, 0.7152, 0.0722))), sun, sun_tint); }
