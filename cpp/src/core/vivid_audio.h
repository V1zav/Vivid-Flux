#ifndef VIVID_AUDIO_H
#define VIVID_AUDIO_H

// ===== SOUND MIX (AUDIO-MIX, 2026-12-24) =====
// Every sound of the game goes to one of these buses, never straight to Master: that is what makes a
// volume setting possible. The table is the only place that knows them: a new line there is a bus, a
// slider in the settings and a key in settings.cfg [sound].
//
//   Master <- Music, Voice, Interface, World <- Effects, Ambience
//
// World carries what is heard with the character's ears: under water it is muffled as a whole, the
// music and the menu are not. Audio effects of a bus are edited in res://default_bus_layout.tres
// (Godot's Audio panel); a bus missing there is made at start. Main thread only.

namespace godot {
namespace vivid_audio {

constexpr const char *MASTER = "Master";
constexpr const char *MUSIC = "Music";
constexpr const char *VOICE = "Voice";         // speech
constexpr const char *INTERFACE = "Interface"; // menus, notices
constexpr const char *WORLD = "World";
constexpr const char *EFFECTS = "Effects";     // what somebody does: blows, spells, steps, breaking ground
constexpr const char *AMBIENCE = "Ambience";   // what is there anyway: water, wind, rain

struct Channel {
    const char *bus;
    const char *send;   // the bus it runs into; stands earlier in the table (Godot's rule)
    const char *title;  // in the settings; null = no slider of its own
    float volume;       // until the player moves the slider, 0..1
};
extern const Channel CHANNELS[];
extern const int CHANNEL_COUNT;

// A slider at x sounds x times as loud. Loudness doubles every 10 dB (Stevens), so half is -10 dB;
// a plain amplitude would do nothing for most of the way and everything at the end.
float gain_db(float p_volume);

void setup();                                       // makes missing buses, then applies the settings
float get_volume(const char *p_bus);                // 0..1
void set_volume(const char *p_bus, float p_volume); // applied at once; vivid_settings::save() is the caller's
void set_muffled(bool p_on);                        // the ears are under water
bool plays_in_background();
void set_focused(bool p_focused);                   // the window has the player's attention

} // namespace vivid_audio
} // namespace godot

#endif // VIVID_AUDIO_H
