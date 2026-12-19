// Refraction beam — GPU particle draw shader (billboarded additive soft glow). This is the version
// that actually renders for GPUParticles3D: each particle is a camera-facing quad, so the beam is
// visible from ANY angle — including looking straight down it in first person (a stretched box was
// invisible end-on). Colour via `element_color`; per-particle fade via COLOR.a (the process ramp).
// Cheap: unshaded, additive, no depth write. Keep `energy` ~1 so it doesn't blow out the view.
shader_type spatial;
render_mode blend_add, unshaded, cull_disabled, depth_draw_never, shadows_disabled;

uniform vec4 element_color : source_color = vec4(0.4, 0.8, 1.0, 1.0);
uniform float energy = 1.0;

void vertex() {
	// Billboard the quad toward the camera (keep the particle world position, drop its rotation).
	MODELVIEW_MATRIX = VIEW_MATRIX * mat4(
		INV_VIEW_MATRIX[0],
		INV_VIEW_MATRIX[1],
		INV_VIEW_MATRIX[2],
		MODEL_MATRIX[3]);
}

void fragment() {
	float d = distance(UV, vec2(0.5));
	float a = smoothstep(0.5, 0.0, d);   // soft round sprite
	vec3 col = element_color.rgb * energy;
	ALBEDO = col;
	EMISSION = col;
	ALPHA = a * element_color.a * COLOR.a; // COLOR.a = fade over particle life (process ramp)
}
