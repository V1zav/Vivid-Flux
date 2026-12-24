shader_type spatial;
// The line round a form: its hull, a little larger, seen from inside. COLOR.B = width. Near by it is as wide as drawn in
// Blender, far away it never gets thinner than a part of a pixel, or it would break up into dots.
#include "vela_toon.gdshaderinc"
render_mode cull_front, shadows_disabled;

uniform vec3 albedo : source_color = vec3(0.1);
uniform float width = 0.0005; // metres
uniform float least_pixels = 1.2;
uniform float most = 0.003;

void vertex() {
	float depth = max(0.05, -(MODELVIEW_MATRIX * vec4(VERTEX, 1.0)).z);
	float pixel = 2.0 * depth / (PROJECTION_MATRIX[1][1] * VIEWPORT_SIZE.y);
	VERTEX += normalize(NORMAL) * min(max(width * COLOR.b, least_pixels * pixel * smoothstep(0.0, 0.3, COLOR.b)), most);
}

void fragment() { ALBEDO = vec3(1.0); }

void light() {
	if (LIGHT_IS_DIRECTIONAL) DIFFUSE_LIGHT += before_tonemap(albedo * in_sun(LIGHT_COLOR / PI));
}
