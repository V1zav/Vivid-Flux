shader_type spatial;
// Skin, brows and cloth: a drawn light over painted maps. COLOR = toon_data: R how hard the edge of the shade is, G shade
// that is always there, B width of the line, A where a highlight may sit. UV: the paint of the face, on cloth the weave.
// UV2: the map of what is too fine for the mesh: RG normal, B how open the place is, A where blood shows through.
#include "vela_toon.gdshaderinc"

uniform vec3 albedo : source_color = vec3(1.0);
uniform sampler2D paint : source_color, hint_default_white, filter_linear_mipmap_anisotropic, repeat_disable; // lips, lids, ears
uniform sampler2D marks : hint_default_black, filter_linear_mipmap_anisotropic, repeat_disable; // R line of the nose, G its side
uniform sampler2D map : hint_default_white, filter_linear_mipmap_anisotropic;
uniform sampler2D threads : hint_default_white, filter_linear_mipmap_anisotropic, repeat_enable;
uniform bool has_map = false;
uniform sampler2D pulled : hint_default_white, filter_linear_mipmap_anisotropic; // the folds a raised arm draws in the top
uniform bool has_pull = false;
uniform vec2 pull = vec2(0.0); // how far her right and her left arm are up
uniform int thread_kind = 0; // which weave: the channel of `threads`
uniform vec3 shade_tint : source_color;
uniform vec3 deep_tint : source_color;
uniform vec3 volume_tint : source_color;
uniform vec3 warm_tint : source_color;
uniform vec3 reflected_tint : source_color;
uniform vec3 highlight_color : source_color;
uniform vec3 line_color : source_color;
uniform float shade_position = 0.47;
uniform float body_shade_position = 0.65;
uniform float body_softness = 0.24;
uniform float hard_softness = 0.06;
uniform float deep_position = 0.2;
uniform float deep_softness = 0.5;
uniform float deep_share : hint_range(0, 1) = 0.35; // more, or a harder edge: blots on the back and the throat
uniform float volume = 0.6;
uniform float warm_edge = 0.3;
uniform float highlight = 0.5;
uniform float highlight_size = 0.11;
uniform float reflected_light = 0.45;
uniform float relief : hint_range(0, 2) = 1.0; // muscles and bones of the map: 0 smooth, 2 trained
uniform float contact_shade = 0.75;
uniform float sky_light = 0.6;
uniform float edge_light = 0.35;
uniform float flush = 0.45;
uniform float weave = 0.0;
uniform float cast_shadow = 0.8;
uniform float under_hair_shade = 0.55;
uniform float nose_line = 0.75;
uniform float nose_shade = 0.28;

const vec3 BLOOD = vec3(0.8963, 0.3864, 0.3278); // F3A79B

varying vec4 toon;
varying vec3 base;
varying vec2 mark;
varying vec3 plain;   // the normal of the mesh, without the map
varying float close;
varying float thread;

void vertex() { toon = COLOR; }

void fragment() {
	base = albedo * texture(paint, UV).rgb;
	mark = texture(marks, UV).rg;
	plain = NORMAL;
	close = 0.0;
	thread = 0.0;
	if (has_map) {
		vec4 m = texture(map, UV2);
		vec2 n = m.rg * 2.0 - 1.0;
		n *= relief;
		close = 1.0 - m.b;
		if (has_pull) { // the left half of the top lies in the upper third of the picture
			vec4 p = texture(pulled, UV2);
			float k = UV2.y < 0.327 ? pull.y : pull.x;
			n += k * (p.rg * 2.0 - 1.004);
			close = min(1.0, close + k * (1.0 - p.b));
		}
		n.y = -n.y; // the picture is stored upside down
		// The frame of the map from what lies beside this pixel: no tangents in the mesh, and mirrored halves come out right.
		vec3 px = dFdx(VERTEX), py = dFdy(VERTEX);
		vec2 ux = dFdx(UV2), uy = dFdy(UV2);
		vec3 a = cross(py, NORMAL), b = cross(NORMAL, px);
		vec3 t = a * ux.x + b * uy.x, s = a * ux.y + b * uy.y;
		float most = max(dot(t, t), dot(s, s));
		if (most > 1e-20) NORMAL = normalize(NORMAL * sqrt(max(0.01, 1.0 - dot(n, n))) + (t * n.x + s * n.y) * inversesqrt(most) * sign(dot(px, a)));
		close *= contact_shade;
		base *= mix(vec3(1.0), BLOOD, m.a * flush);
	}
	if (weave > 0.0) {
		float tiles = length(fwidth(UV)); // a pixel: far away the weave goes before it starts to swim
		thread = (texture(threads, UV)[thread_kind] * 2.0 - 1.0) * weave * (1.0 - smoothstep(0.08, 0.35, tiles));
		base *= 1.0 + thread;
	}
	ALBEDO = vec3(1.0);
}

void light() {
	if (!LIGHT_IS_DIRECTIONAL) {
		DIFFUSE_LIGHT += before_tonemap(base) * clamp(dot(NORMAL, LIGHT) * 0.6 + 0.4, 0.0, 1.0) * ATTENUATION * LIGHT_COLOR / PI * 0.5;
	} else {
		float hard = toon.r, always = toon.g, nv = dot(plain, VIEW);
		float high = dot(NORMAL, (VIEW_MATRIX * vec4(0.0, 1.0, 0.0, 0.0)).xyz);
		float half_l = dot(NORMAL, LIGHT) * 0.5 + 0.5 - always * under_hair_shade - close * 0.22;
		float cast = 1.0 - (1.0 - smoothstep(0.1, 0.9, ATTENUATION)) * cast_shadow;
		float soft = mix(body_softness, hard_softness, hard);
		float place = mix(body_shade_position, shade_position, hard);
		float own = step_at(half_l, place, soft);
		float lit = own * cast * (1.0 - mark.g * (1.0 - step_at(half_l, 0.845, 0.06)) * nose_shade);
		// inside the shade: deeper where it is close or looks down, lighter where it sees the sky or the ground behind
		float deep = step_at(half_l, deep_position, soft * 0.5 + deep_softness);
		float low = min(1.0, close * 0.75 + step_at(-high, 0.35, 1.3) * sky_light * 0.45);
		float refl = step_at(1.0 - nv, 0.62, 0.60) * (1.0 - always) * reflected_light;
		vec3 dark = mix(mix(shade_tint, deep_tint, (1.0 - deep) * deep_share), deep_tint, low);
		dark = mix(mix(dark, reflected_tint, step_at(high, 0.40, 1.2) * sky_light * 0.60), reflected_tint, refl);
		vec3 bright = mix(vec3(1.0), volume_tint, min(1.0, (1.0 - step_at(half_l, place + 0.27, 0.56)) * volume + close * 0.8));
		vec3 c = mix(dark, bright, lit);
		c = mix(c, warm_tint, own * (1.0 - own) * 4.0 * cast * warm_edge) * base;
		c = mix(c, highlight_color, step_at(1.0 - nv, 0.80, 0.40) * step_at(high, 0.25, 0.9) * (1.0 - max(always, close)) * edge_light);
		float hl = step_at(dot(NORMAL, normalize(LIGHT + VIEW)), 1.0 - highlight_size * 0.5, highlight_size);
		c = mix(c, highlight_color, clamp(hl * hl * (1.0 + 2.5 * thread) * toon.a * lit * highlight, 0.0, 1.0));
		c = mix(c, line_color, mark.r * (1.0 - step_at(nv, 0.26, 0.30)) * nose_line);
		DIFFUSE_LIGHT += before_tonemap(c * in_sun(LIGHT_COLOR / PI));
	}
}
