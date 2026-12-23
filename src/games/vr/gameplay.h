#pragma once

#include "../game.h"

namespace game::vr {

inline constexpr uint32_t PASS_THROUGH_RIVALS = 1;
inline constexpr uint32_t EXTEND_TIME = 2;

struct gameplay_state : game::gameplay_state
{
	bool extended_draw_distance = true;
	bool lod = false;
	bool player_model_rivals = false;
	bool scenery_pending = false;
	bool attract_rank_pending = false;
	bool standalone_car_color = false;
	std::optional<replay_sky_inputs> replay_sky;
	// The replay's last game screen view (0-3) and LIVE monitor camera (4 helicopter, 5 trackside).
	int replay_game_view = 0, replay_live_view = 5;
	std::array<bool, 256> scenery_selected{};
	std::array<uint32_t, 8> nearby_scenery{};   // camera's 5x5 cells, without directional culling
	// Cars FEFB8F drew into the display list being written, and whether its car pass has run.
	// FF7C40 rebuilds the cell mask between the car pass and the scenery, so the mask the
	// draw-distance supplement reads isn't always the one the arcade's cars were tested with.
	std::array<bool, 16> listed_cars{};
	bool car_pass_seen = false;
	// Animated props whose visibility gate the CPU read, with the gate's result: prop_gates for
	// the current game update, gated_props for the update whose scenery list FF7DC5 completed.
	// The CPU runs these gates before it selects the scenery cells.
	std::vector<std::pair<uint32_t, bool>> prop_gates, gated_props;
	struct observed_car {
		uint32_t flags = 0;
		std::array<uint8_t, 0x1c6 - 0x14> race{};
	};
	std::array<observed_car, 16> observed_cars{};
	int observed_racers = 0;
};

gameplay_callbacks create_gameplay(model1 &machine);
bool single_player_cheats_available(model1 &machine);
struct completed_race_result {
	uint8_t course, laps;
	uint32_t best_lap_ticks, total_ticks;
};
std::optional<completed_race_result> completed_race_result_for(model1 &machine);
object_effects video_effects(model1 &machine, uint32_t owner, uint32_t polygon, const float *data);
bool water_surface(uint32_t object, uint16_t pen, const std::array<float, 3> &normal);
bool car_paint(uint16_t pen, uint16_t body_paint, bool rival_body = false);
void set_extended_draw_distance(model1 &machine, bool extended);
void set_lod(model1 &machine, bool enabled);
void set_player_model_rivals(model1 &machine, bool enabled);
float lod_distance(bool enabled, uint32_t caller, float distance);
// The visibility gate (FFxxxx) and mask of an animated prop's handler, or 0 if it has none.
uint32_t animated_prop_gate(uint32_t handler);
uint32_t animated_prop_mask(uint32_t handler);
// Renderer-only copies of an animated prop, posed from its record as its handler draws it.
// The pose that the CPU drew last: a culled record's fields stay as that drawing left them.
std::vector<render_object> animated_prop_objects(model1 &machine, uint32_t record);
int language_value(model1 &machine);   // 0 Japanese, 1 English, -1 before EEPROM initialization
bool set_language(model1 &machine, int language);
inline constexpr int FREE_PLAY = 26;
int coin_setting(model1 &machine);
bool set_coin_setting(model1 &machine, int value);
bool enable_standalone_car_color(model1 &machine);
bool enable_ranking_minutes(model1 &machine);
// The test menu's MONITOR TYPE (EEPROM byte 0x0b, RAM 0x40dc8b): 0 4:3 NORMAL, 1 16:9 WIDE; -1 invalid.
int monitor_type(model1 &machine);
bool set_monitor_type(model1 &machine, int value);
class camera_cycle
{
public:
	void update(model1 &machine, bool pressed);
private:
	bool m_pressed = false;
	int m_frames = 0, m_view = 0;
};
bool initialize_replay_camera(model1 &machine);
bool cycle_replay_camera(model1 &machine);
bool cycle_replay_target(model1 &machine, int direction);
bool toggle_replay_live_camera(model1 &machine);
bool cycle_replay_vr_view(model1 &machine);
std::string replay_target_label(model1 &machine);
// The LIVE monitor's camera caption for a trackside table entry, or HELICOPTER for 0.
std::string broadcast_caption(model1 &machine, uint32_t trackside);
std::vector<game::replay_tiles> replay_standings_tiles(model1 &machine);
// Multiplayer standings, plus the monitor caption and car panel in broadcast views.
std::vector<game::replay_tiles> replay_caption_tiles(model1 &machine);
// The LIVE monitor's car panel for a car record: lap and speed, plus color name, number and rank
// (linked racers) for human drivers.
std::vector<game::replay_tiles> replay_car_panel_tiles(model1 &machine, uint32_t car);
enum class machine_setting { car_color, race_type, course_select, difficulty };
int machine_setting_value(model1 &machine, machine_setting setting);
bool set_machine_setting(model1 &machine, machine_setting setting, int value);
bool set_link_player(model1 &machine, int player);
bool set_standalone(model1 &machine);
bool set_live_monitor(model1 &machine);
bool in_attract_mode(model1 &machine);
bool in_course_selection(model1 &machine);
extern const video_traits VIDEO;

}
