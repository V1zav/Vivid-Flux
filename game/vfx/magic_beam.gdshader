// Refraction beam: one continuous strip of light between two world points (BEAM-RIBBON).
// The mesh is a unit quad; the vertex shader lays it from beam_from to beam_to and turns its width
// toward the camera, so it is a solid beam from any angle. With flare = true the same shader draws
// a camera-facing burst at beam_to (impact, or the wall that refracted the beam).
// The node must sit at the world origin (vertices are written in world space).
shader_type spatial;
render_mode blend_add, unshaded, cull_disabled, depth_draw_never, shadows_disabled, fog_disabled;

uniform vec3 beam_from;
uniform vec3 beam_to;
uniform vec4 element_color : source_color = vec4(0.4, 0.8, 1.0, 1.0);
uniform float radius = 0.16;      // half-width of the glow, metres
uniform float energy = 1.0;
uniform float age = 0.0;          // 0 = just fired, 1 = gone
uniform vec3 drift = vec3(0.0);   // element character: where the fading light goes
uniform bool flare = false;
uniform float taper = 0.0;        // metres over which the beam grows out of the hand; 0 = full width

varying float v_along;            // metres from beam_from
varying float v_near;             // fades what is about to touch the lens

void vertex() {
	vec2 q = VERTEX.xy * 2.0;     // -1..1
	vec3 cam = INV_VIEW_MATRIX[3].xyz;
	vec3 p;
	if (flare) {
		p = beam_to + (INV_VIEW_MATRIX[0].xyz * q.x + INV_VIEW_MATRIX[1].xyz * q.y) * radius * 3.5;
		v_along = 0.0;
	} else {
		float t = q.y * 0.5 + 0.5;
		vec3 axis = beam_to - beam_from;
		p = mix(beam_from, beam_to, t);
		v_along = t * length(axis);
		vec3 side = cross(normalize(axis), cam - p);
		side = length(side) > 1e-4 ? normalize(side) : INV_VIEW_MATRIX[0].xyz;
		p += side * q.x * radius + drift * age * age * 0.12;
	}
	v_near = smoothstep(0.35, 1.6, distance(cam, p));
	UV = q;
	VERTEX = p;
}

float glow(float x, float k) {
	return exp(-x * x * k) * (1.0 - smoothstep(0.8, 1.0, abs(x)));
}

void fragment() {
	float life = 1.0 - age;
	vec3 tint = element_color.rgb;
	vec3 col;
	if (flare) {
		float r = length(UV);
		float rays = 0.65 + 0.35 * cos(atan(UV.y, UV.x) * 6.0);
		float a = exp(-r * r * 9.0 / rays) * (1.0 - smoothstep(0.8, 1.0, r));
		col = tint * a * 1.1 + vec3(1.0) * exp(-r * r * 70.0);
	} else {
		// The beam narrows toward the hand and as it dies. Per pixel, not in the vertex shader:
		// a width that changes between sparse rows bends the core into a zigzag.
		float grow = taper > 0.0 ? smoothstep(0.0, taper, v_along) : 1.0;
		float x = UV.x / (mix(0.35, 1.0, life) * mix(0.12, 1.0, grow));
		// Red and blue edges sit apart: a prism's fringe.
		vec3 fringe = vec3(glow(x - 0.14, 9.0), glow(x, 9.0), glow(x + 0.14, 9.0));
		float flow = 0.82 + 0.18 * sin(v_along * 5.0 - TIME * 45.0);
		col = tint * glow(x, 5.0) * 0.55 + fringe * mix(vec3(0.4), tint, 0.6) * 0.5 * flow;
		col += vec3(1.0) * glow(x, 90.0);
	}
	ALBEDO = col * energy * element_color.a;
	ALPHA = life * v_near;
}
