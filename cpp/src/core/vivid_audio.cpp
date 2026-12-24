#include "vivid_audio.h"
#include "vivid_settings.h"

#include <godot_cpp/classes/audio_effect_hard_limiter.hpp>
#include <godot_cpp/classes/audio_effect_low_pass_filter.hpp>
#include <godot_cpp/classes/audio_server.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace godot {
namespace vivid_audio {

const Channel CHANNELS[] = {
    { MASTER, "", "Everything", 1.0f },
    { MUSIC, MASTER, "Music", 0.7f },
    { VOICE, MASTER, "Voices", 1.0f },
    { INTERFACE, MASTER, "Interface", 0.8f },
    { WORLD, MASTER, nullptr, 1.0f },
    { EFFECTS, WORLD, "Effects", 1.0f },
    { AMBIENCE, WORLD, "Ambience", 0.8f },
};
const int CHANNEL_COUNT = (int)(sizeof(CHANNELS) / sizeof(CHANNELS[0]));

namespace {
const Channel *channel(const char *p_bus) {
    for (const Channel &c : CHANNELS) if (std::strcmp(c.bus, p_bus) == 0) return &c;
    return nullptr;
}

template <typename T>
int effect_on(const char *p_bus) { // its index on the bus, made if it is not there
    AudioServer *server = AudioServer::get_singleton();
    const int bus = server->get_bus_index(p_bus);
    for (int i = 0; i < server->get_bus_effect_count(bus); i++)
        if (Object::cast_to<T>(server->get_bus_effect(bus, i).ptr())) return i;
    Ref<T> made;
    made.instantiate();
    server->add_bus_effect(bus, made);
    return server->get_bus_effect_count(bus) - 1;
}

void apply(const Channel &p_channel) {
    AudioServer *server = AudioServer::get_singleton();
    const int bus = server->get_bus_index(p_channel.bus);
    if (bus < 0) return;
    const float volume = get_volume(p_channel.bus);
    server->set_bus_volume_db(bus, gain_db(volume));
    if (std::strcmp(p_channel.bus, MASTER) != 0) server->set_bus_mute(bus, volume <= 0.0f);
}

bool focused = true;
void apply_master_mute() {
    AudioServer::get_singleton()->set_bus_mute(0, get_volume(MASTER) <= 0.0f || (!focused && !plays_in_background()));
}
} // namespace

float gain_db(float p_volume) { return p_volume <= 0.001f ? -80.0f : 10.0f * std::log2(std::min(1.0f, p_volume)); }

float get_volume(const char *p_bus) {
    const Channel *c = channel(p_bus);
    return c ? std::min(1.0f, std::max(0.0f, (float)vivid_settings::get("sound", p_bus, c->volume))) : 1.0f;
}

void set_volume(const char *p_bus, float p_volume) {
    const Channel *c = channel(p_bus);
    if (!c) return;
    vivid_settings::set("sound", p_bus, p_volume);
    apply(*c);
    apply_master_mute();
}

void setup() {
    AudioServer *server = AudioServer::get_singleton();
    for (const Channel &c : CHANNELS) {
        if (server->get_bus_index(c.bus) < 0) {
            server->add_bus();
            const int made = server->get_bus_count() - 1;
            server->set_bus_name(made, c.bus);
            server->set_bus_send(made, c.send);
        }
        apply(c);
    }
    effect_on<AudioEffectHardLimiter>(MASTER); // a loud moment is held, not torn
    set_muffled(false);
    apply_master_mute();
}

void set_muffled(bool p_on) {
    const int effect = effect_on<AudioEffectLowPassFilter>(WORLD);
    AudioServer *server = AudioServer::get_singleton();
    const int bus = server->get_bus_index(WORLD);
    if (server->is_bus_effect_enabled(bus, effect) == p_on) return;
    const Ref<AudioEffectLowPassFilter> filter = server->get_bus_effect(bus, effect);
    filter->set_cutoff(600.0f);
    server->set_bus_effect_enabled(bus, effect, p_on);
}

bool plays_in_background() { return vivid_settings::get("sound", "in_background", true); }

void set_focused(bool p_focused) {
    focused = p_focused;
    apply_master_mute();
}

} // namespace vivid_audio
} // namespace godot
