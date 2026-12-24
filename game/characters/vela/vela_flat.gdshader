shader_type spatial;
// One tone whatever the light looks at: eyes, lashes.
#include "vela_toon.gdshaderinc"
render_mode cull_disabled;

uniform vec3 albedo : source_color = vec3(1.0);
uniform sampler2D paint : source_color, hint_default_white, filter_linear_mipmap_anisotropic;

varying vec3 base;

void fragment() {
	base = albedo * texture(paint, UV).rgb;
	ALBEDO = vec3(1.0);
}

void light() {
	if (LIGHT_IS_DIRECTIONAL) DIFFUSE_LIGHT += before_tonemap(base * in_sun(LIGHT_COLOR / PI) * mix(0.82, 1.0, ATTENUATION));
}
