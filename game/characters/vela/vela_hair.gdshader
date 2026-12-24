shader_type spatial;
// Hair. COLOR = hair_data: R 0 in the groove .. 1 on the strand, G root .. tip, B number of the strand, A under 0.1 the inner
// side, above it how open the place is to the sky. UV: across and along the strand, 10 cm = 1.
#include "vela_toon.gdshaderinc"
render_mode cull_disabled;

uniform vec3 light_ : source_color;
uniform vec3 half_light : source_color;
uniform vec3 shade : source_color;
uniform vec3 deep : source_color;
uniform vec3 line : source_color;
uniform vec3 back_tint : source_color;
uniform float shade_position = 0.6;
uniform float shade_softness = 0.03;
uniform float half_position = 0.67;
uniform float half_softness = 0.08;
uniform float deep_position = 0.13;
uniform float deep_softness = 0.05;
uniform float streaks = 0.5;
uniform float streaks_across = 17.0;
uniform float streaks_along = 0.55;
uniform float groove_shade = 0.2;
uniform float root_shade = 0.16;
uniform float tip_shade = 0.33;
uniform float under_hair_shade = 0.62;
uniform float groove_line = 0.26;
uniform float fine_lines = 0.75;
uniform float fine_lines_across = 24.0;
uniform float fine_line_width = 0.012;
uniform float back_light = 0.6;

varying vec4 hair;
varying float streak;
varying float fine;
varying float ink;

float grad(vec2 cell, vec2 d) {
	uvec2 q = uvec2(ivec2(cell) + 32768);
	uint h = q.x * 1597334677u ^ q.y * 3812015801u;
	h = (h ^ (h >> 15u)) * 2246822519u;
	float a = float(h >> 8u) * (TAU / 16777216.0);
	return dot(vec2(cos(a), sin(a)), d);
}

float noise(vec2 p) { // -1 .. 1
	vec2 i = floor(p), f = p - i;
	vec2 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
	return 1.3 * mix(mix(grad(i, f), grad(i + vec2(1, 0), f - vec2(1, 0)), u.x),
			mix(grad(i + vec2(0, 1), f - vec2(0, 1)), grad(i + vec2(1, 1), f - vec2(1, 1)), u.x), u.y);
}

float cloud(vec2 p) { return (noise(p) + 0.5 * noise(p * 2.0) + 0.25 * noise(p * 4.0)) / 1.75 * 0.5 + 0.5; }
float cloud1(vec2 p) { return (noise(p) + 0.5 * noise(p * 2.0)) / 1.5 * 0.5 + 0.5; }

void vertex() { hair = COLOR; }

void fragment() {
	vec2 id = vec2(91.0, 37.0) * hair.b;
	float far = clamp(fwidth(UV.x) * streaks_across, 0.0, 1.0); // the drawing calms down before it starts to flicker
	streak = (cloud(UV * vec2(streaks_across, streaks_along) + id) - 0.5) * (1.0 - 0.6 * far);
	float n = cloud1(UV * vec2(fine_lines_across, 0.35) + id + 5.0);
	float w = fine_line_width + 0.7 * fwidth(n);
	fine = (1.0 - smoothstep(w * 0.6, w * 1.4, abs(n - 0.5))) * step_at(cloud1(UV * vec2(10.0, 1.1) + id + 11.0), 0.5, 0.1) * fine_lines * (1.0 - smoothstep(0.25, 0.9, far));
	float wide = ((cloud1(vec2(0.0, UV.y * 1.6) + id + 23.0) - 0.5) * 0.5 + groove_line) * (step_at(hair.g, 0.07, 0.14) * 1.2 - 0.2);
	ink = 1.0 - step_at(hair.r, wide, 0.10 + fwidth(hair.r));
	ALBEDO = vec3(1.0);
}

void light() {
	if (!LIGHT_IS_DIRECTIONAL) {
		DIFFUSE_LIGHT += before_tonemap(half_light) * clamp(dot(NORMAL, LIGHT) * 0.6 + 0.4, 0.0, 1.0) * ATTENUATION * LIGHT_COLOR / PI * 0.4;
	} else {
		float open = clamp((hair.a - 0.2) * 1.25, 0.0, 1.0), groove = 1.0 - hair.r;
		float val = dot(NORMAL, LIGHT) * 0.5 + 0.5 + streak * streaks - groove * groove_shade;
		val -= (1.0 - step_at(hair.g, 0.07, 0.14)) * root_shade + step_at(hair.g, 0.80, 0.45) * tip_shade + (1.0 - open) * under_hair_shade;
		val -= (1.0 - smoothstep(0.25, 0.75, ATTENUATION)) * 0.25;
		float lit = step_at(val, shade_position, shade_softness), mid = step_at(val, half_position, half_softness);
		// the sky behind her: the back of the head is seen most in the game and must not be one dark spot
		vec3 key = (INV_VIEW_MATRIX * vec4(LIGHT, 0.0)).xyz;
		vec3 behind = (VIEW_MATRIX * vec4(normalize(key * vec3(-1.0, 0.9, -1.0)), 0.0)).xyz;
		float back = dot(NORMAL, behind) * 0.5 + 0.5 + streak * 0.42 - groove * 0.16 - (1.0 - open) * 0.25;
		float sheen = step_at(back, 0.955, 0.03) * back_light;
		float dark = max(step_at(val, deep_position, deep_softness), step_at(back, 0.80, 0.05) * step_at(back_light, 0.1, 0.2));
		vec3 c = mix(deep, mix(mix(shade, back_tint, sheen), mix(half_light, light_, mid), lit), dark);
		c = mix(c, mix(line, shade, lit), fine);
		c = mix(c, line, ink);
		c = mix(mix(deep, shade, step_at(val, 0.42, 0.05)), c, step_at(hair.a, 0.1, 0.05));
		DIFFUSE_LIGHT += before_tonemap(c * in_sun(LIGHT_COLOR / PI));
	}
}
