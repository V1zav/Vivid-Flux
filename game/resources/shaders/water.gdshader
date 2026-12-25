shader_type spatial;
// Поверхность воды: реки, озёра, водопады одним мешем на бассейн (VividWater). Рисуется после непрозрачного:
// дно, преломление и отражения берутся из кадра, свет в толще гаснет по Бугеру — Ламберту — Беру.
render_mode cull_disabled, depth_draw_always;

uniform sampler2D screen_texture : hint_screen_texture, repeat_disable, filter_linear;
uniform sampler2D depth_texture : hint_depth_texture, repeat_disable, filter_nearest;
uniform sampler2D ripples : repeat_enable, filter_linear_mipmap_anisotropic; // RG наклон, B высота, A пена

uniform float clock = 0.0;            // время мира: остановленные часы останавливают и воду
uniform vec2 wind = vec2(0.5, 0.2);   // м/с у самой воды
uniform float raining : hint_range(0.0, 1.0) = 0.0;
uniform float stage = 0.0;            // насколько дождь поднял воду, м
uniform vec4 rings[16];               // x, z, время рождения, сила
uniform int ring_count = 0;
uniform vec3 absorb = vec3(0.42, 0.13, 0.095); // 1/м для чистой воды; завышено, чтобы цвет был виден на 1–3 м
uniform float reflections : hint_range(0.0, 1.0) = 1.0;

instance uniform float phase = 0.0; // на сколько эта вода отстаёт от часов мира: после отмотки времени (VividWater::_tell_time)
instance uniform float changed_at = 0.0; // часы, когда земля изменилась (vivid_hydrology::Move)

varying vec3 world;
varying vec3 base_normal;
varying vec4 info; // поперёк (м), вдоль (с пути), водопад, белая вода
varying float standing; // фаза стоячей волны
varying float running;  // яма наполняется: здесь вода ещё бежит вниз по земле

void vertex() {
    world = (MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz;
    base_normal = NORMAL;
    info = CUSTOM0;
    standing = CUSTOM1.w;
    // Вода идёт от прежнего уровня к новому: h = h0 (1 - t / T)^2, как в баке с дырой (Торричелли).
    float moved = 0.0;
    running = 0.0;
    if (CUSTOM1.z > 0.0) {
        float since = mod(clock + phase - changed_at + 7200.0, 3600.0);
        float left = 1.0 - clamp((since - CUSTOM1.y) / CUSTOM1.z, 0.0, 1.0);
        moved = CUSTOM1.x * left * left;
        // Наполняется яма: до её воды сверху бежит струя по земле (Pool::film), пока уровень её не накроет.
        if (UV2.y > 0.5 && CUSTOM1.w < 0.0) {
            float film = mix(moved, CUSTOM1.w, smoothstep(CUSTOM0.y, CUSTOM0.y + 0.4, since));
            running = smoothstep(0.0, 0.15, film - moved);
            moved = max(moved, film);
        }
    }
    float far = distance(world, CAMERA_POSITION_WORLD);
    // Вдали земля рисуется грубее и вылезает из русла: вода поднимается ей навстречу.
    float lift = stage + clamp((far - 50.0) * 0.0035, 0.0, 1.6) * (1.0 - info.z);
    if (moved < -0.2) lift = 0.0; // ещё не дошла
    lift += moved;
    VERTEX.y += lift;
    world.y += lift;
}

vec3 to_view(vec2 p_uv, float p_depth, mat4 p_inv) {
    vec4 v = p_inv * vec4(p_uv * 2.0 - 1.0, p_depth, 1.0);
    return v.xyz / v.w;
}

// Две фазы карты течения: узор сносит, и пока один слой гаснет, другой начинает заново
// (Vlachos, Valve 2010; Flick, Catlike Coding).
vec4 drift(vec2 p_at, vec2 p_flow, float p_scale, float p_period) {
    float beat = (clock + phase) / p_period + texture(ripples, p_at * 0.021).b;
    float a = fract(beat), b = fract(beat + 0.5);
    vec4 first = texture(ripples, (p_at - p_flow * a * p_period) * p_scale);
    vec4 second = texture(ripples, (p_at - p_flow * b * p_period) * p_scale + 0.37);
    return mix(second, first, 1.0 - abs(1.0 - 2.0 * a));
}

// Круги от капель (Lagarde, Water drop 2b): в каждой клетке своя капля, кольцо расходится и гаснет.
vec2 drops(vec2 p_at, float p_time) {
    vec2 cell = floor(p_at), f = fract(p_at) - 0.5;
    vec3 h = fract(sin(vec3(dot(cell, vec2(127.1, 311.7)), dot(cell, vec2(269.5, 183.3)), dot(cell, vec2(419.2, 371.9)))) * 43758.5453);
    float t = fract(p_time + h.z);
    vec2 d = f - (h.xy - 0.5) * 0.5;
    float r = length(d) * 4.0;
    float wave = clamp((t - 1.0 + (1.0 - r)) * 9.0 + 3.0, 0.0, 3.0);
    float ring = sin(clamp((t - r) * 9.0, 0.0, 3.0) * 3.14159) * max(0.0, 1.0 - t) * step(r, 1.0);
    return d / max(0.02, length(d)) * ring * step(0.0, wave);
}

void fragment() {
    vec3 ray = normalize(world - CAMERA_POSITION_WORLD);
    float far = distance(world, CAMERA_POSITION_WORLD);
    float fall = smoothstep(0.35, 0.9, info.z);
    float still = clamp(UV2.y, 0.0, 1.0);
    float white = mix(info.w, info.w * running, still);
    vec2 current = mix(UV, UV * running, still);
    float speed = length(current);

    // --- рябь ---
    // На реке узор едет в её собственных координатах: поперёк — метры, вдоль — секунды пути воды. Он движется
    // точно со скоростью потока и сам вытягивается на быстрине. Доли на 3600 с целые: часы шейдера идут по кругу.
    float river = (1.0 - still) * (1.0 - fall);
    float gone_by = info.y - clock - phase;
    vec2 downstream = speed > 0.01 ? current / speed : vec2(1.0, 0.0);
    vec2 across = vec2(-downstream.y, downstream.x);
    vec2 flow = current + wind * mix(0.05, 0.35, still);
    vec4 fine = drift(world.xz, flow, 0.16, 1.3);
    vec4 broad = drift(world.xz * vec2(0.96, 1.04), flow * 0.8, 0.043, 2.6);
    vec2 slope = (fine.rg - 0.5) * 1.1 + (broad.rg - 0.5) * 1.4;
    float crest = 0.0;
    if (river > 0.0) {
        vec2 a = texture(ripples, vec2(info.x * 0.13, gone_by * 0.30)).rg - 0.5;
        vec2 b = texture(ripples, vec2(info.x * 0.31 + 0.4, gone_by * 0.70 + 0.2)).rg - 0.5;
        vec2 carried = a * vec2(1.7, 0.9) + b * vec2(1.0, 0.6); // гребни вдоль потока круче, чем поперёк
        slope = mix(slope, slope * 0.35 + across * carried.x + downstream * carried.y, river);
        // Волна, которая бежит против течения с его же скоростью, стоит на месте (длина 2 pi v^2 / g).
        float quick = smoothstep(1.1, 2.6, speed) * river * (1.0 - smoothstep(40.0, 110.0, far));
        if (quick > 0.0) {
            float ragged = texture(ripples, world.xz * 0.037).b * 5.0 + abs(UV2.x) * 1.6;
            float swell = 0.6 + 0.8 * texture(ripples, world.xz * 0.019 + 0.3).b;
            slope += downstream * cos(standing + ragged) * quick * swell * 0.75 / max(0.35, 0.16 + 0.16 * min(speed, 3.0));
            crest = quick * swell * smoothstep(0.35, 1.0, sin(standing + ragged));
        }
    }
    float strength = mix(0.16 + 0.16 * min(speed, 3.0) + 0.5 * white, 0.13 + 0.05 * length(wind), still);
    strength *= 1.0 / (1.0 + far * 0.006);
    slope *= strength;
    if (far < 45.0) {
        float near = 1.0 - smoothstep(25.0, 45.0, far);
        if (raining > 0.01) slope += (drops(world.xz * 1.7, clock * 1.3) + drops(world.xz * 2.3 + 7.3, clock * 1.1 + 0.4)) * raining * near * 0.35;
        for (int i = 0; i < ring_count; i++) {
            float age = clock - rings[i].z;
            vec2 d = world.xz - rings[i].xy;
            float r = length(d);
            float front = r - age * 1.5; // скорость волны около метра длиной
            float shape = exp(-front * front * 3.0) * exp(-age * 1.1) * rings[i].w / (0.6 + r * 0.6);
            slope += d / max(r, 0.05) * cos(front * 7.0) * shape * near;
        }
    }
    vec3 n = normalize(base_normal + vec3(slope.x, 0.0, slope.y));
    if (!FRONT_FACING) n = -n;
    NORMAL = normalize((VIEW_MATRIX * vec4(n, 0.0)).xyz);

    // --- что видно сквозь воду ---
    float along = length(VERTEX) / max(0.001, -VERTEX.z);
    float raw = textureLod(depth_texture, SCREEN_UV, 0.0).r;
    float under = max(0.0, (VERTEX.z - to_view(SCREEN_UV, raw, INV_PROJECTION_MATRIX).z) * along);
    float depth = under * max(0.08, abs(ray.y)); // до дна по вертикали
    vec2 bent = SCREEN_UV + slope * vec2(1.0, -1.0) * 0.35 * min(1.0, under) / (1.0 + far * 0.12);
    float bent_raw = textureLod(depth_texture, bent, 0.0).r;
    float bent_under = (VERTEX.z - to_view(bent, bent_raw, INV_PROJECTION_MATRIX).z) * along;
    if (bent_under > 0.0) under = bent_under; // иначе в воду попал бы берег перед ней
    else bent = SCREEN_UV;
    vec3 bed = textureLod(screen_texture, bent, 0.0).rgb;

    float clarity = max(0.12, COLOR.a);
    vec3 look = COLOR.rgb * 0.5;
    vec3 sigma = absorb / clarity + vec3(0.30) * (1.0 / clarity - 1.0);
    vec3 pass = exp(-sigma * under);

    // --- пена ---
    float foam_map = mix(drift(world.xz, current, 0.22, 1.1).a, drift(world.xz, current, 0.09, 1.9).a, 0.4);
    float shore = (1.0 - smoothstep(0.0, 0.10 + 0.22 * min(1.0, speed * 0.5 + white), depth)) * (0.25 + 0.75 * min(1.0, speed * 0.6 + white));
    if (river > 0.0) {
        // Нити пены: их несёт середина потока, на быстрине они длиннее и гуще. По ним и видно, куда течёт.
        // Дальше некоторой длины нить рвётся: на быстрине узор чаще (меняется вес слоёв, не координаты).
        float torn = smoothstep(1.0, 3.2, speed);
        float threads = mix(texture(ripples, vec2(info.x * 0.42, gone_by * 0.10)).a, texture(ripples, vec2(info.x * 0.36, gone_by * 0.40)).a, torn) * 0.62
                + mix(texture(ripples, vec2(info.x * 0.17 + 0.6, gone_by * 0.05)).a, texture(ripples, vec2(info.x * 0.14 + 0.6, gone_by * 0.15)).a, torn) * 0.38;
        foam_map = mix(foam_map, max(foam_map * 0.6, threads), river);
    }
    float carried_foam = river * (0.32 + 0.11 * min(speed, 3.0)) * (1.0 - smoothstep(0.75, 1.0, abs(UV2.x)) * 0.5);
    float want = max(max(white * 0.95, shore), max(carried_foam, crest * 0.8));
    float foam = smoothstep(1.02 - want, 1.32 - want * 0.75, foam_map + 0.12) * step(0.02, want);
    // Лента реки уходит под берег на 1.5 м (UNDER_BANK). Где берега нет, на краю обрыва и у подножия водопада,
    // этот запас висел бы в воздухе: он тает.
    float shown = 1.0;
    vec3 tone = vec3(0.80, 0.84, 0.86);
    if (UV2.y > -0.5 && UV2.y < 0.5 && abs(UV2.x) > 0.05) {
        float past = abs(info.x) - (abs(info.x / UV2.x) - 1.5 * (1.0 - info.z));
        shown = 1.0 - smoothstep(0.1, 0.9, past + (foam_map - 0.5) * 0.5) * (1.0 - fall);
        // Глубже, чем бывает русло в этом месте (Leopold: до 3.4 м в середине), под водой пусто: край над обрывом.
        // Висеть может только край: и он сам, и точка под ним лежат у кромки русла. Иначе взгляд вдоль быстрины
        // проходит в воде десятки метров, и она пропадала бы посреди реки.
        float half_bed = max(0.5, abs(info.x) - past);
        float k = min(abs(info.x), abs(info.x + dot(ray.xz * under, across))) / half_bed;
        float empty = smoothstep(0.0, 0.7, max(depth, under * 0.6 * smoothstep(0.0, 0.2, info.z)) - 3.4 * max(0.0, 1.0 - k * k) - 0.5 + (foam_map - 0.5) * 0.4);
        shown *= 1.0 - empty * smoothstep(0.6, 0.85, k) * (1.0 - fall);
    }
    if (fall > 0.0) {
        // Струи: узор тянется вдоль падения и летит вместе с водой.
        vec2 p = vec2(info.x * 0.33, (info.y - clock - phase) * 0.60);
        float jets = texture(ripples, p).b * 0.6 + texture(ripples, p * vec2(2.3, 1.5) + 0.4).b * 0.4;
        foam = mix(foam, smoothstep(0.24, 0.62, jets + 0.08 * fall), fall);
        // Края рвутся на отдельные струи, у каждой край мягкий.
        shown = mix(shown, 1.0 - smoothstep(0.80, 1.0, abs(UV2.x) + (jets - 0.5) * 1.3 + 0.08), fall);
        tone = mix(tone, mix(vec3(0.42, 0.55, 0.62), vec3(0.90, 0.94, 0.96), smoothstep(0.30, 0.72, jets)), fall);
        tone *= mix(1.0, 0.70 + 0.55 * texture(ripples, p * vec2(0.55, 0.22) + 0.7).b, fall); // толще и тоньше: без этого стена белой бумаги
    }
    // У берега реки и у струи, бегущей в яму, вода сходит на нет, а не обрывается ровной чертой.
    if (river > 0.0 || running > 0.0)
        shown *= mix(1.0, smoothstep(0.0, 0.14, depth + (foam_map - 0.6) * 0.12), max(river * smoothstep(0.2, 0.7, white), running));
    // Снизу река видна только из неё самой, а она не глубже 3.4 м: выше над глазом висит край ленты у водопада.
    if ((!FRONT_FACING || (info.z > 0.01 && abs(UV2.x) > 0.6)) && still < 0.5 && info.z < 0.6 && world.y - CAMERA_POSITION_WORLD.y > 4.0) discard;
    if (shown < 0.03) discard;
    foam *= 1.0 / (1.0 + far * 0.0012);

    // --- берег озера ---
    // Вода набегает и отходит: тонкая кромка пены дышит по глубине, у каждого куска берега свой черёд
    // (720 качаний на круг часов в 3600 с, по пять секунд). На мели по дну бегут блики.
    if (still > 0.5 && running < 0.5) {
        float turn = texture(ripples, world.xz * 0.006).b * 12.6 + texture(ripples, world.xz * 0.031).b * 6.3;
        float swash = 0.5 + 0.5 * sin((clock + phase) * 1.2566371 + turn);
        // Кромка одной ширины в метрах, а не по глубине: на пологом дне она расползалась бы на пять метров.
        float steep = length(vec2(dFdx(depth), dFdy(depth))) / max(0.001, length(vec2(length(dFdx(world)), length(dFdy(world)))));
        float out_from = depth / clamp(steep, 0.02, 1.0);
        float lace = smoothstep(0.30, 0.62, foam_map + 0.12 * swash);
        float line = 0.18 + 0.45 * swash;
        float edge = (1.0 - smoothstep(line * 0.5, line, out_from)) * mix(0.35, 1.0, lace);
        float gone = 0.7 + 1.3 * (1.0 - swash); // пена прошлой волны уходит от берега и тает
        float wake = smoothstep(gone - 0.3, gone, out_from) * (1.0 - smoothstep(gone, gone + 0.5, out_from)) * lace * swash;
        foam = max(foam, max(edge * 0.55, wake * 0.35) * smoothstep(0.0, 0.01, depth) * (1.0 - smoothstep(40.0, 160.0, far)));
    }
    float lit = (1.0 - smoothstep(20.0, 60.0, far)) * smoothstep(0.03, 0.25, depth) * (1.0 - smoothstep(0.8, 2.6, depth)) * (1.0 - fall);
    if (lit > 0.01 && FRONT_FACING) {
        vec3 floor_at = world + ray * under;
        float a = texture(ripples, floor_at.xz * 0.17 + clock * vec2(0.02, 0.015)).b;
        float b = texture(ripples, floor_at.xz * 0.21 - clock * vec2(0.015, 0.02) + 0.4).b;
        bed *= 1.0 + lit * clarity * (pow(clamp(min(a, b) * 1.7, 0.0, 1.0), 4.0) * 1.1 - 0.15);
    }

    // --- отражение ---
    float facing = clamp(dot(-ray, n), 0.0, 1.0);
    float fresnel = 0.02 + 0.98 * pow(1.0 - facing, 5.0);
    vec3 mirrored = vec3(0.0);
    float hit = 0.0;
    if (FRONT_FACING && reflections > 0.0 && fresnel > 0.035 && fall < 0.5 && far < 120.0) {
        vec3 calm = normalize(mix(base_normal, n, 0.45));
        vec3 way = reflect(normalize(VERTEX), normalize((VIEW_MATRIX * vec4(calm, 0.0)).xyz));
        float grain = fract(52.9829189 * fract(dot(FRAGCOORD.xy, vec2(0.06711056, 0.00583715))));
        float stride = 0.5 + far * 0.02;
        float gone = stride * (0.4 + grain);
        vec3 last = VERTEX;
        for (int i = 0; i < 18; i++) {
            vec3 p = VERTEX + way * gone;
            if (p.z > -0.1) break;
            vec4 c = PROJECTION_MATRIX * vec4(p, 1.0);
            vec2 uv = c.xy / c.w * 0.5 + 0.5;
            if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) break;
            float z = to_view(uv, textureLod(depth_texture, uv, 0.0).r, INV_PROJECTION_MATRIX).z;
            if (z > p.z) { // луч ушёл за что-то
                if (z - p.z < stride * 1.6 + 1.5) {
                    vec3 a = last, b = p;
                    for (int k = 0; k < 4; k++) {
                        vec3 m = (a + b) * 0.5;
                        vec4 mc = PROJECTION_MATRIX * vec4(m, 1.0);
                        uv = mc.xy / mc.w * 0.5 + 0.5;
                        if (to_view(uv, textureLod(depth_texture, uv, 0.0).r, INV_PROJECTION_MATRIX).z > m.z) b = m; else a = m;
                    }
                    vec2 edge = smoothstep(vec2(0.0), vec2(0.2, 0.1), uv) * smoothstep(vec2(0.0), vec2(0.2, 0.1), 1.0 - uv);
                    // Гаснет с дальностью: резкий конец лучей виден на озере ровной чертой.
                    hit = edge.x * edge.y * reflections * (1.0 - smoothstep(35.0, 120.0, far)) * (1.0 - smoothstep(9.0, 17.0, float(i)));
                    mirrored = textureLod(screen_texture, uv, 0.0).rgb;
                }
                break;
            }
            last = p;
            stride *= 1.32;
            gone += stride;
        }
    }

    if (FRONT_FACING) {
        // На мели толща почти не красит, и вода пропадала: тонкий слой берёт немного её цвета сразу.
        vec3 body = look * max(1.0 - pass, vec3(0.30 * smoothstep(0.02, 0.45, depth))) * 0.62;
        ALBEDO = mix(body, tone, foam);
        EMISSION = mix(bed * pass * (1.0 - fresnel), vec3(0.0), foam) + mirrored * fresnel * hit * (1.0 - foam);
        ROUGHNESS = mix(0.06 + min(0.25, far * 0.0008) + 0.2 * raining * still, 0.85, foam);
        SPECULAR = 0.5 * (1.0 - hit * 0.9) * (1.0 - 0.7 * foam);
        if (shown < 1.0) { // сквозь тающий край видно то, что за ним
            ALBEDO *= shown;
            EMISSION = mix(textureLod(screen_texture, SCREEN_UV, 0.0).rgb, EMISSION, shown);
            SPECULAR *= shown;
        }
    } else {
        // Из-под воды: через круг Снеллиуса видно небо, дальше — зеркало толщи (критический угол 48.6°).
        float window = smoothstep(0.62, 0.72, abs(dot(ray, n)));
        ALBEDO = mix(look, vec3(0.8), foam * 0.5);
        EMISSION = bed * window * 0.85 * (1.0 - foam * 0.6);
        ROUGHNESS = 0.5;
        SPECULAR = 0.0;
    }
}
