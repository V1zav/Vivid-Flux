shader_type spatial;
render_mode cull_back;

// Отдельные текстуры для биомов (Texture2DArray пока не реализован в C++)
uniform sampler2D grass_texture : source_color;
uniform sampler2D rock_texture : source_color;
uniform sampler2D snow_texture : source_color;
uniform float uv_scale : hint_range(0.01, 1.0) = 0.2;

// Переменные, рассчитываемые в vertex функции
varying float world_height;
varying vec3 world_normal;
varying vec3 world_pos;
varying vec3 tri_pos;

// Ширина полосы смешивания между полным и упрощённым трипланаром.
// Раньше здесь стоял жёсткий порог, см. комментарий в fragment().
const float TRIPLANAR_BLEND_LO = 0.60;
const float TRIPLANAR_BLEND_HI = 0.82;

void vertex() {
    // Рассчитываем мировые координаты и нормали в vertex функции
    world_pos = (MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz;
    world_height = world_pos.y;
    world_normal = normalize(MODEL_NORMAL_MATRIX * NORMAL);

    // Трипланарная позиция — в МИРОВЫХ координатах, поэтому текстура непрерывна через
    // границы чанков независимо от того, где у чанка локальный ноль.
    tri_pos = (MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz * uv_scale;
}

vec3 triplanar_texture(sampler2D p_sampler, vec3 p_weights, vec3 p_triplanar_pos) {
    vec3 samp = vec3(0.0);
    samp += texture(p_sampler, p_triplanar_pos.xy).rgb * p_weights.z;
    samp += texture(p_sampler, p_triplanar_pos.xz).rgb * p_weights.y;
    samp += texture(p_sampler, p_triplanar_pos.zy).rgb * p_weights.x;
    return samp;
}

vec3 cheap_triplanar_texture(sampler2D p_sampler, vec3 p_triplanar_pos) {
    // Для плоских участков используем только верхнюю проекцию (Y)
    return texture(p_sampler, p_triplanar_pos.xz).rgb;
}

void fragment() {
    // ШВЫ (2026-09-08). Здесь стоял `if (slope_factor < 0.7)` — ветвление по
    // ИНТЕРПОЛИРОВАННОЙ varying. Две ветки сэмплят текстуры разными проекциями и в разных
    // масштабах, поэтому ALBEDO прыгал скачком через изолинию slope_factor = 0.7. На
    // треугольной сетке изолиния линейно интерполированной величины — это ломаная,
    // идущая по рёбрам треугольников. Именно она рисовала зубчатые тёмные линии по склонам
    // и вдоль стыков чанков: геометрия и нормали тут ни при чём, ломался цвет.
    //
    // Нормаль и крутизна берутся из интерполированной нормали и перенормируются ЗДЕСЬ.
    // Раньше веса и slope_factor считались в vertex и интерполировались по отдельности,
    // из-за чего внутри треугольника они переставали соответствовать друг другу.
    vec3 n = normalize(world_normal);
    float slope_factor = clamp(n.y, 0.0, 1.0);

    vec3 weights = pow(abs(n), vec3(4.0));
    weights /= (weights.x + weights.y + weights.z);

    // Плавный переход вместо порога. На плоскости pow(weights,4) и так вырождает трипланар
    // почти в одну XZ-проекцию, так что полоса смешивания дешёвая и незаметная.
    float tri_blend = 1.0 - smoothstep(TRIPLANAR_BLEND_LO, TRIPLANAR_BLEND_HI, slope_factor);

    vec3 grass = mix(
        cheap_triplanar_texture(grass_texture, tri_pos),
        mix(triplanar_texture(grass_texture, weights, tri_pos),
            triplanar_texture(grass_texture, weights, tri_pos * 0.1), 0.5),
        tri_blend
    );
    vec3 rock = mix(
        cheap_triplanar_texture(rock_texture, tri_pos * 0.8),
        mix(triplanar_texture(rock_texture, weights, tri_pos * 0.8),
            triplanar_texture(rock_texture, weights, tri_pos * 0.15), 0.4),
        tri_blend
    );
    vec3 snow = mix(
        cheap_triplanar_texture(snow_texture, tri_pos * 0.5),
        triplanar_texture(snow_texture, weights, tri_pos * 0.5),
        tri_blend
    );

    float noise_edge = (rock.r - 0.5) * 0.15;
    float grass_mask = smoothstep(0.65 + noise_edge, 0.8 + noise_edge, slope_factor);
    vec3 final_color = mix(rock, grass, grass_mask);

    float snow_level = 20.0;
    if (world_height > snow_level) {
        float snow_h_mask = smoothstep(snow_level, snow_level + 15.0, world_height);
        float snow_slope_mask = smoothstep(0.3, 0.7, slope_factor);
        
        float final_snow_mask = snow_h_mask * snow_slope_mask;
        final_color = mix(final_color, snow, final_snow_mask);
    }

    ALBEDO = final_color;
    ROUGHNESS = 0.85;
    SPECULAR = 0.05;
}
