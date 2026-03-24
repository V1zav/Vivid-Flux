shader_type spatial;
render_mode blend_mix, depth_draw_opaque, cull_back, diffuse_burley, specular_schlick_ggx;

// Параметры, которые мы будем получать из C++
uniform vec4 albedo_color : source_color = vec4(1.0);
uniform float base_emission_strength = 1.0;
uniform float pulse_speed = 3.0; // Можно вынести в C++ ресурс позже

void fragment() {
    ALBEDO = albedo_color.rgb;
    
    // Используем sin, но чуть сместим диапазон, чтобы не было "серости"
    // pulse будет плавно ходить от 0.5 до 1.5
    float pulse = (sin(TIME * pulse_speed) * 0.5 + 1.0); 
    
    // Умножаем базу на пульсацию. 
    // Если base_emission_strength = 10.0, то в пике будет 15.0, в минимуме 5.0.
    float current_strength = base_emission_strength * pulse;
    
    // ВАЖНО: записываем цвет в EMISSION
    EMISSION = albedo_color.rgb * current_strength;
}