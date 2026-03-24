shader_type spatial;
render_mode cull_back;

// Отдельные текстуры для биомов (Texture2DArray пока не реализован в C++)
uniform sampler2D grass_texture : source_color;
uniform sampler2D rock_texture : source_color;
uniform sampler2D snow_texture : source_color;
uniform float uv_scale : hint_range(0.01, 1.0) = 0.2;

// Переменные, рассчитываемые в vertex функции
varying float world_height;
uniform vec2 vivid_chunk_offset;
varying vec3 world_normal;
varying vec3 world_pos;
varying vec3 tri_pos;
varying vec3 weights;
varying float slope_factor;

void vertex() {
    // Рассчитываем мировые координаты и нормали в vertex функции
    world_pos = (MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz;
    world_height = world_pos.y;
    world_normal = normalize(MODEL_NORMAL_MATRIX * NORMAL);
    
    // Рассчитываем веса для трипланарного наложения в vertex функции
    weights = abs(world_normal);
    weights = pow(weights, vec3(4.0));
    weights /= (weights.x + weights.y + weights.z);
    
    // Рассчитываем позицию для трипланарного наложения в vertex функции
    tri_pos = (MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz * uv_scale;
	    
    // Рассчитываем фактор крутизны для "Cheap Triplanar"
    slope_factor = clamp(world_normal.y, 0.0, 1.0);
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
    // Определяем тип текстурирования на основе крутизны
    float triplanar_threshold = 0.7;
    bool use_triplanar = slope_factor < triplanar_threshold;
    
    vec3 grass, rock, snow;
    
    if (use_triplanar) {
        // Полный трипланарный маппинг для крутых склонов
        grass = mix(
            triplanar_texture(grass_texture, weights, tri_pos),
            triplanar_texture(grass_texture, weights, tri_pos * 0.1), 
            0.5
        );
        
        rock = mix(
            triplanar_texture(rock_texture, weights, tri_pos * 0.8),
            triplanar_texture(rock_texture, weights, tri_pos * 0.15),
            0.4
        );
        
        snow = triplanar_texture(snow_texture, weights, tri_pos * 0.5);
    } else {
        // Упрощенное текстурирование для плоских участков
        grass = cheap_triplanar_texture(grass_texture, tri_pos);
        rock = cheap_triplanar_texture(rock_texture, tri_pos * 0.8);
        snow = cheap_triplanar_texture(snow_texture, tri_pos * 0.5);
    }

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
