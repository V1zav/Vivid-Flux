shader_type spatial;
// Placeholder four-legged beast (enemy_beast_body.gd): one mesh, all motion in the vertex shader,
// so a pack costs one draw per beast and no per-bone work.
// COLOR.r 1 = leg, COLOR.g phase of its step (0..1), COLOR.b glow, COLOR.a 1 = head and mane.
// UV = (z, y) of the joint a leg or the head turns around.
instance uniform float gait = 0.0;    // metres walked
instance uniform float moving = 0.0;  // 0 stands .. 1 runs
instance uniform float crouch = 0.0;  // 0 .. 1, before a lunge or in an ambush
instance uniform float stretch = 0.0; // 0 .. 1, in the lunge
instance uniform float heat = 0.35;   // light in the mane, eyes and cracks
instance uniform float wounds = 0.0;  // 0 whole .. 1 dead: cracks open, the hide goes pale
instance uniform float fade = 0.0;    // 0 .. 1 falls apart into sparks
instance uniform vec3 glow_color : source_color = vec3(1.0, 0.45, 0.15);
uniform vec3 hide_color : source_color = vec3(0.045, 0.042, 0.06);
uniform float stride = 1.9;           // metres per full step

varying vec3 rest;
varying float glow;

float hash(vec3 p) { return fract(sin(dot(p, vec3(12.9898, 78.233, 37.719))) * 43758.5453); }

vec2 turn(vec2 p, vec2 joint, float a) {
	p -= joint;
	return joint + vec2(p.x * cos(a) - p.y * sin(a), p.x * sin(a) + p.y * cos(a));
}

void vertex() {
	rest = VERTEX;
	glow = COLOR.b;
	vec2 zy = VERTEX.zy;
	float phase = (gait / stride + COLOR.g) * TAU;
	float swing = COLOR.r * (sin(phase) * 0.65 * moving + stretch * (UV.x < 0.0 ? -1.1 : 1.1) - crouch * (UV.x < 0.0 ? -0.35 : 0.35));
	zy = turn(zy, UV, swing);
	zy = turn(zy, UV, COLOR.a * (crouch * -0.30 + stretch * 0.25 + sin(TIME * 1.7) * 0.04 * (1.0 - moving)));
	float body = 1.0 - COLOR.r * smoothstep(0.45, 0.1, rest.y); // paws stay on the ground
	zy.y += body * (abs(sin(phase)) * 0.06 * moving - crouch * 0.20);
	zy.x += crouch * 0.12 * body;
	VERTEX.zy = zy;
	VERTEX += NORMAL * fade * 0.12;
}

void fragment() {
	vec3 cell = floor(rest * 9.0);
	if (hash(cell) < fade) discard;
	NORMAL = normalize(cross(dFdx(VERTEX), dFdy(VERTEX))) * -1.0; // faceted, like cut stone
	if (dot(NORMAL, VIEW) < 0.0) NORMAL = -NORMAL;
	float crack = smoothstep(0.10, 0.0, abs(sin(rest.z * 7.0 + sin(rest.y * 11.0) * 1.3 + rest.x * 5.0)));
	float light = max(glow, crack * smoothstep(0.05, 0.9, wounds) * 0.9 + fade);
	ALBEDO = mix(hide_color, vec3(0.32, 0.31, 0.34), wounds * 0.6);
	ROUGHNESS = 0.55;
	float rim = pow(1.0 - clamp(dot(NORMAL, VIEW), 0.0, 1.0), 3.0);
	EMISSION = glow_color * (light * heat * 4.0 + rim * 0.10);
}
