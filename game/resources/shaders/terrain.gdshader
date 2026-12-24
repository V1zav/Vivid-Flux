shader_type spatial;
render_mode cull_back;

// Материалы земли. COLOR вершины — веса покрова из генератора (vivid_landform::Cover):
// R базальт, G лёд, B кристалл, A пыль; общее для всех четырёх — песок у воды; остаток — трава. Уклон и высота решаются здесь.
uniform sampler2D grass_texture : source_color, repeat_enable, filter_linear_mipmap_anisotropic;
uniform sampler2D rock_texture : source_color, repeat_enable, filter_linear_mipmap_anisotropic;
uniform sampler2D snow_texture : source_color, repeat_enable, filter_linear_mipmap_anisotropic;
uniform sampler2D basalt_texture : source_color, repeat_enable, filter_linear_mipmap_anisotropic;
uniform sampler2D ice_texture : source_color, repeat_enable, filter_linear_mipmap_anisotropic;
uniform sampler2D crystal_texture : source_color, repeat_enable, filter_linear_mipmap_anisotropic;
uniform sampler2D dust_texture : source_color, repeat_enable, filter_linear_mipmap_anisotropic;
uniform float uv_scale : hint_range(0.01, 1.0) = 0.2;

// Тон мира: «природные цвета суровые» (LORE_CANON §10), яркость остаётся за магией.
uniform float grass_saturation : hint_range(0.0, 1.0) = 0.5;
uniform vec3 grass_tint : source_color = vec3(0.80, 0.82, 0.74);
uniform vec3 rock_tint : source_color = vec3(0.66, 0.65, 0.66);
uniform vec3 dust_rock_tint : source_color = vec3(0.90, 0.80, 0.70);

uniform float snow_level = 34.0;
uniform float snow_band = 16.0;
uniform float crystal_glow : hint_range(0.0, 1.0) = 0.12;

// Дальняя оболочка (FAR-SHELL): тот же материал, но плитки под загруженными чанками схлопнуты.
uniform bool far_shell = false;
uniform sampler2D chunk_mask : filter_nearest, repeat_disable, hint_default_black;

// Погода (VividWeather) и следы (VividGroundTraces).
uniform float wetness : hint_range(0.0, 1.0) = 0.0;
uniform float snow_cover : hint_range(0.0, 1.0) = 0.0;
// Климат: температура точки = воздух + вклад породы - высота (vivid_landform, CLIMATE_*). По ней ложится
// выпавшее: дождь мочит тёплую землю, снег лежит на холодной.
uniform float air_temperature = 10.0;
const vec4 COVER_HEAT = vec4(12.0, -17.0, -2.0, 6.0);
const float LAPSE = 0.35;
uniform float flood : hint_range(0.0, 1.0) = 0.0;   // насколько дождь заполнил впадины
uniform float raining : hint_range(0.0, 1.0) = 0.0;
uniform sampler2D hollows : repeat_enable, filter_linear_mipmap, hint_default_white; // доля земли, лежащей ниже
uniform float snow_epoch = 0.0; // срезы, сделанные до этого времени мира, снег уже засыпал
// Отколотый кусок: рисунок породы остаётся на нём, где бы он ни лежал (CUSTOM0 — место в мире до падения).
uniform bool detached = false;
uniform sampler2D trace_map : repeat_enable, filter_linear, hint_default_black;
uniform vec3 trace_center = vec3(0.0); // xz — центр окна, y — есть ли следы вообще
uniform float trace_window = 64.0;

varying vec3 world_pos;
varying vec3 world_normal;
varying vec3 sky_normal; // как поверхность лежит сейчас: снег и вода знают только это
varying float sky_height;
varying vec4 cover;
varying vec2 cut; // x — поверхность создана срезом, y — x * время среза

void vertex() {
    world_pos = (MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz;
    world_normal = normalize(MODEL_NORMAL_MATRIX * NORMAL);
    sky_normal = world_normal;
    sky_height = world_pos.y;
    cover = COLOR;
    cut = far_shell ? vec2(0.0) : vec2(UV.x, UV.x * UV.y);
    if (detached) {
        world_pos = CUSTOM0.xyz;
        world_normal = NORMAL;
    }
    if (far_shell && texelFetch(chunk_mask, ivec2(round(UV)) & ivec2(63), 0).r > 0.5) {
        VERTEX = vec3(0.0);
    }
}

// Трипланар в мировых координатах (непрерывен через чанки). Градиенты передаются явно: выборка
// стоит внутри ветвлений, где неявные производные не определены и дают швы из мипов.
vec3 tri(sampler2D p_tex, vec3 p_pos, vec3 p_dx, vec3 p_dy, vec3 p_w, float p_scale) {
    vec3 p = p_pos * p_scale;
    vec3 dx = p_dx * p_scale;
    vec3 dy = p_dy * p_scale;
    vec3 c = vec3(0.0);
    if (p_w.y > 0.01) c += textureGrad(p_tex, p.xz, dx.xz, dy.xz).rgb * p_w.y;
    if (p_w.x > 0.01) c += textureGrad(p_tex, p.zy, dx.zy, dy.zy).rgb * p_w.x;
    if (p_w.z > 0.01) c += textureGrad(p_tex, p.xy, dx.xy, dy.xy).rgb * p_w.z;
    return c;
}

// Два масштаба: крупный гасит видимую плитку на дальних склонах.
vec3 tri2(sampler2D p_tex, vec3 p_pos, vec3 p_dx, vec3 p_dy, vec3 p_w, float p_scale) {
    return mix(tri(p_tex, p_pos, p_dx, p_dy, p_w, p_scale),
               tri(p_tex, p_pos, p_dx, p_dy, p_w, p_scale * 0.17), 0.45);
}

// Круги от капель (Lagarde, Water drop 2b): своя капля в каждой клетке, кольцо расходится и гаснет.
vec2 drops(vec2 p_at, float p_time) {
    vec2 cell = floor(p_at), f = fract(p_at) - 0.5;
    vec3 h = fract(sin(vec3(dot(cell, vec2(127.1, 311.7)), dot(cell, vec2(269.5, 183.3)), dot(cell, vec2(419.2, 371.9)))) * 43758.5453);
    float t = fract(p_time + h.z);
    vec2 d = f - (h.xy - 0.5) * 0.5;
    float r = length(d) * 4.0;
    return d / max(0.02, length(d)) * sin(clamp((t - r) * 9.0, 0.0, 3.0) * 3.14159) * (1.0 - t) * step(r, 1.0);
}

void fragment() {
    vec3 n = normalize(world_normal);
    float up = clamp(n.y, 0.0, 1.0);
    float open_up = detached ? clamp(normalize(sky_normal).y, 0.0, 1.0) : up;
    vec3 w = pow(abs(n), vec3(6.0));
    w = max(w - 0.01, 0.0);
    w /= (w.x + w.y + w.z);
    vec3 dx = dFdx(world_pos);
    vec3 dy = dFdy(world_pos);

    vec3 rock = tri2(rock_texture, world_pos, dx, dy, w, uv_scale * 0.6) * rock_tint;
    float grain = rock.r - 0.25;

    // Граница покрова рвётся зерном камня, а не идёт ровным градиентом.
    float beach = clamp(min(min(cover.r, cover.g), min(cover.b, cover.a)), 0.0, 1.0);
    vec4 kinds = clamp((cover - beach) / max(0.05, 1.0 - beach), 0.0, 1.0);
    vec4 k = smoothstep(vec4(0.25), vec4(0.70), kinds + grain * 0.5);
    k *= step(vec4(0.02), kinds);
    float sand = smoothstep(0.30, 0.62, beach + grain * 0.35) * smoothstep(0.55, 0.8, up);
    float heat = air_temperature + dot(kinds, COVER_HEAT) - LAPSE * (sky_height - 4.0);

    float fresh = smoothstep(0.35, 0.65, cut.x + grain * 0.3);
    // На срезе голая порода: трава не растёт мгновенно даже на ровном дне.
    float soil = smoothstep(0.66 + grain * 0.3, 0.82 + grain * 0.3, up) * (1.0 - fresh);
    rock = mix(rock, rock * dust_rock_tint, k.a);

    vec3 ground = rock;
    if (soil > 0.0) {
        vec3 grass = tri2(grass_texture, world_pos, dx, dy, w, uv_scale);
        grass = mix(vec3(dot(grass, vec3(0.30, 0.59, 0.11))), grass, grass_saturation) * grass_tint;
        ground = mix(rock, grass, soil * (1.0 - k.a));
    }
    if (k.a > 0.0) {
        vec3 dust = tri2(dust_texture, world_pos, dx, dy, w, uv_scale * 0.7);
        ground = mix(ground, dust, k.a * smoothstep(0.55, 0.8, up));
    }
    if (sand > 0.0) {
        // Берег: песок с галькой, у самой воды и под ней темнее.
        vec3 grit = tri2(dust_texture, world_pos, dx, dy, w, uv_scale * 1.3);
        float pebble = smoothstep(0.24, 0.50, tri2(rock_texture, world_pos, dx, dy, w, uv_scale * 1.7).g);
        vec3 shore = mix(vec3(0.42, 0.385, 0.32), vec3(0.27, 0.265, 0.255), pebble) * (0.55 + 1.1 * dot(grit, vec3(0.33)));
        shore *= 1.0 - 0.35 * smoothstep(0.94, 1.0, beach);
        ground = mix(ground, shore, sand);
    }

    float rough = 0.9;
    float spec = 0.05;
    float glow = 0.0;
    // Базальт, лёд и кристалл — порода целиком: и верх, и стены.
    if (k.r > 0.0) {
        ground = mix(ground, tri2(basalt_texture, world_pos, dx, dy, w, uv_scale * 0.8), k.r);
        rough = mix(rough, 0.7, k.r);
        spec = mix(spec, 0.25, k.r);
    }
    if (k.b > 0.0) {
        // Кристалл выходит плитами: ровное между ними остаётся землёй.
        float slab = k.b * (1.0 - 0.75 * smoothstep(0.97, 0.995, up));
        ground = mix(ground, tri2(crystal_texture, world_pos, dx, dy, w, uv_scale * 0.5), slab);
        rough = mix(rough, 0.25, slab);
        spec = mix(spec, 0.5, slab);
        glow = slab;
    }
    if (k.g > 0.0) {
        ground = mix(ground, tri2(ice_texture, world_pos, dx, dy, w, uv_scale * 0.45), k.g);
        rough = mix(rough, 0.3, k.g);
        spec = mix(spec, 0.5, k.g);
    }

    // Мокрая порода темнее и глаже; лёд и кристалл и так гладкие.
    float thawed = smoothstep(-1.0, 1.0, heat);
    // Лужи: уровень дождя поднимается по впадинам, видно их только на ровном (Lagarde, Water drop 2b).
    float brim = -1.0;
    if (flood > 0.0 && !detached) {
        float hollow = 0.65 * texture(hollows, world_pos.xz / 31.0).r + 0.35 * texture(hollows, world_pos.xz / 9.3).r;
        brim = flood * 0.38 * smoothstep(0.975, 0.995, up) * (1.0 - 0.5 * k.a) * (1.0 - fresh * 0.5) - hollow - grain * 0.05;
        brim -= 2.0 * max(max(k.g, k.b * 0.5), smoothstep(0.93, 0.98, beach)); // дно реки лужами не покрывается
    }
    float puddle = smoothstep(0.0, 0.045, brim);
    if (wetness > 0.0 || brim > -0.12) {
        float soak = max(wetness * (0.45 + 0.55 * open_up), smoothstep(-0.12, 0.0, brim)) * thawed;
        ground *= 1.0 - 0.38 * soak * (1.0 - max(k.g, k.b));
        rough = mix(rough, 0.42, soak * 0.8);
        spec = mix(spec, 0.3, soak);
    }

    float level = open_up > 0.5 ? smoothstep(0.55, 0.80, open_up) : 0.0;
    float snow = smoothstep(snow_level, snow_level + snow_band, sky_height + grain * 14.0);
    // Выпавший снег ложится пятнами: сперва в низинах рельефа породы, потом сплошь.
    float lies = 1.0 - smoothstep(-0.5, 2.5, heat + grain * 4.0);
    snow = max(snow, lies * smoothstep(0.0, 0.35, snow_cover * 1.35 - 0.35 - grain * 1.2)) * level;
    // Снег, лежавший до удара, срезан вместе с землёй; новый ложится только с неба.
    if (fresh > 0.0) snow *= 1.0 - fresh * (1.0 - smoothstep(-8.0, 0.0, snow_epoch - cut.y / max(cut.x, 0.01)));
    if (snow > 0.0) {
        ground = mix(ground, tri(snow_texture, world_pos, dx, dy, w, uv_scale * 0.5) * 0.85, snow);
        rough = mix(rough, 0.8, snow);
        glow *= 1.0 - snow;
    }

    // Следы: вмятина читается наклоном нормали и тоном. Мягкость решает материал под ногой.
    if (trace_center.y > 0.5 && !detached) {
        float near_fade = 1.0 - smoothstep(24.0, 30.0, distance(world_pos.xz, trace_center.xz));
        float soft = max(snow, max(0.55 * k.a, 0.6 * wetness * soil * (1.0 - max(k.r, max(k.g, k.b)))));
        if (near_fade * soft > 0.01) {
            vec2 uv = world_pos.xz / trace_window;
            float e = 0.07 / trace_window;
            float mark = textureLod(trace_map, uv, 0.0).r;
            vec2 dent = vec2(textureLod(trace_map, uv + vec2(e, 0.0), 0.0).r - textureLod(trace_map, uv - vec2(e, 0.0), 0.0).r,
                             textureLod(trace_map, uv + vec2(0.0, e), 0.0).r - textureLod(trace_map, uv - vec2(0.0, e), 0.0).r);
            float a = near_fade * soft;
            ground *= 1.0 - 0.45 * mark * a;
            n = normalize(n + vec3(dent.x, 0.0, dent.y) * 0.9 * a);
            NORMAL = normalize((VIEW_MATRIX * vec4(n, 0.0)).xyz);
        }
    }

    if (puddle > 0.0) {
        puddle *= 1.0 - snow;
        float ice = 1.0 - thawed;
        ground = mix(ground, mix(ground * vec3(0.50, 0.53, 0.55), vec3(0.50, 0.56, 0.60), 0.55 * ice), puddle);
        rough = mix(rough, 0.05 + 0.2 * ice, puddle);
        spec = mix(spec, 0.5, puddle);
        vec2 rings = vec2(0.0);
        float far = distance(world_pos, CAMERA_POSITION_WORLD);
        if (raining > 0.0 && far < 30.0)
            rings = (drops(world_pos.xz * 2.1, TIME * 1.3) + drops(world_pos.xz * 2.9 + 5.7, TIME * 1.1)) * raining * 0.30 * (1.0 - far / 30.0) * thawed;
        n = normalize(mix(n, vec3(rings.x, 1.0, rings.y), puddle));
        NORMAL = normalize((VIEW_MATRIX * vec4(n, 0.0)).xyz);
    }

    ALBEDO = ground;
    ROUGHNESS = rough;
    SPECULAR = spec;
    if (glow > 0.0) {
        // Грань Линзы ловит Поток: слабый спектральный отлив под скользящим углом.
        float rim = pow(1.0 - clamp(dot(NORMAL, VIEW), 0.0, 1.0), 3.0);
        vec3 hue = 0.5 + 0.5 * cos(6.28318 * (rim * 0.8 + world_pos.y * 0.03 + vec3(0.0, 0.33, 0.67)));
        EMISSION = hue * rim * glow * crystal_glow;
    }
}
