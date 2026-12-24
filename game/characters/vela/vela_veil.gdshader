shader_type spatial;
// The shade the upper lid throws on the eye: a strip hung on the lid.
#include "vela_toon.gdshaderinc"
render_mode cull_disabled, blend_mix, depth_draw_never;

uniform float alpha = 0.55;

uniform vec3 albedo : source_color = vec3(1.0);
uniform sampler2D paint : source_color, hint_default_white, filter_linear_mipmap_anisotropic;

varying vec3 base;

void fragment() {
	base = albedo * texture(paint, UV).rgb;
	ALBEDO = vec3(1.0);
	ALPHA = alpha;
}

void light() {
	if (LIGHT_IS_DIRECTIONAL) DIFFUSE_LIGHT += before_tonemap(base * in_sun(LIGHT_COLOR / PI) * mix(0.82, 1.0, ATTENUATION));
}
