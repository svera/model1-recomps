// Virtua Racing in the desktop host (src/host/game_host.h): its set and controls; the rest is the
// shared host's.
#include "../../host/game_host.h"
#include "../../host/raytrace_quality.h"
#include "../../host/race_replay.h"
#include "../../host/replay_block_codec.h"
#if M1_REPLAY_STAGING_SUPPORTED
#include "../../host/staged_race_replay.h"
#endif
#include "controls.h"
#include "gameplay.h"
#include "link.h"
#include "romset.h"
#include "replay.h"
#include "rankings.h"
#include "../../machine/linked_pair.h"
#include <optional>
#include <charconv>
#include <cstdlib>
#include <ctime>
#include <new>

namespace game::vr {
namespace {

void remove_wheel_matte(menu_image &image, int background)
{
	if (background <= 0) {
		fprintf(stderr, "VR: invalid wheel artwork background palette entry\n");
		return;
	}
	constexpr std::array<SDL_Point, 4> directions{{{-1, 0}, {1, 0}, {0, -1}, {0, 1}}};
	std::vector<uint8_t> outside(size_t(image.width) * image.height);
	std::vector<SDL_Point> pending;
	const auto visit = [&](int x, int y) {
		const size_t index = size_t(y) * image.width + x;
		if (!outside[index] && !image.rgba[index * 4 + 3]) {
			outside[index] = 1;
			pending.push_back({x, y});
		}
	};
	for (int x = 0; x < image.width; x++) {
		visit(x, 0);
		visit(x, image.height - 1);
	}
	for (int y = 0; y < image.height; y++) {
		visit(0, y);
		visit(image.width - 1, y);
	}
	for (size_t i = 0; i < pending.size(); i++) {
		const auto point = pending[i];
		for (const auto direction : directions) {
			const int x = point.x + direction.x, y = point.y + direction.y;
			if (x >= 0 && x < image.width && y >= 0 && y < image.height) visit(x, y);
		}
	}
	// Only the outside tire edge was blended against the instruction panel's light background.
	// Leave the wheel's interior metallic highlights intact.
	for (int y = 0; y < image.height; y++) {
		for (int x = 0; x < image.width; x++) {
			const size_t index = size_t(y) * image.width + x;
			auto *pixel = image.rgba.data() + index * 4;
			if (!pixel[3] || pixel[0] != pixel[1] || pixel[1] != pixel[2]) continue;
			bool edge = false;
			for (const auto direction : directions) {
				const int nx = x + direction.x, ny = y + direction.y;
				edge |= nx >= 0 && nx < image.width && ny >= 0 && ny < image.height &&
					outside[size_t(ny) * image.width + nx];
			}
			if (!edge) continue;
			pixel[3] = uint8_t(255 * std::max(background - int(pixel[0]), 0) / background);
			pixel[0] = pixel[1] = pixel[2] = 0;
		}
	}
}

const char *raytrace_quality(const std::optional<bool> &enabled, bool half)
{
	return !enabled.value_or(false) ? "Off" : half ? "Half" : "Full";
}

void change_raytrace_quality(std::optional<bool> &enabled, bool &half, int direction)
{
	const int current = !enabled.value_or(false) ? 0 : half ? 1 : 2;
	const int next = (current + direction + 3) % 3;
	enabled = next != 0;
	if (next) half = next == 1;
}

class local_link final : public local_cabinet_link
{
public:
	local_link(model1 &first, model1 *second, model1 *monitor)
		: pair(first, second, monitor), machines{&first, second, monitor} {}
	local_link(std::span<model1 *const> players, model1 *monitor)
		: pair(std::vector<model1 *>(players.begin(), players.end()), monitor)
	{
		std::copy(players.begin(), players.end(), machines.begin());
		machines[4] = monitor;
	}
	void run_frame() override { pair.run_frame(); }
	bool retire(model1 &machine) override { return pair.retire(machine, retire_local_snapshot); }
	local_link_status status(unsigned cabinet) const override
	{
		if (cabinet >= machines.size() || !machines[cabinet] || !machines[cabinet]->link()) return {};
		const auto &board = *machines[cabinet]->link();
		return {board.read(2), board.read(3), board.ticks()};
	}
private:
	linked_pair pair;
	std::array<model1 *, 5> machines{};
};

class host final : public game_host, public replay_support
{
public:
	replay_support *replay() override { return this; }
	menu_title_images menu_titles() override
	{
		if (!ctx) {
			fprintf(stderr, "VR: menu title font requested before host initialization\n");
			return {};
		}
		const auto &rom = ctx->machine.maincpu_rom();
		// The bank loaded into character tiles 0x400 onward for FF870D's 2x3 text.
		constexpr size_t font = 0x1003000;
		// Palette lines 8 onward, used by that bank's tiles.
		constexpr size_t palette = 0x1007d88;
		constexpr size_t glyph_bytes = 6 * 32;
		// The 0x83 text bank and its palette line, used by the live monitor captions.
		constexpr size_t option_font = 0x1000178;
		constexpr size_t option_palette = 0x10088f0;
		// Single-tile text and the palette used by the FROM label.
		constexpr size_t description_font = 0x1009898;
		constexpr size_t description_palette = 0x1007c88;
		if (rom.size() < font + (size_t('z') - 0x20 + 1) * glyph_bytes ||
			rom.size() < palette + 5 * 32 ||
			rom.size() < option_font + 64 * 64 || rom.size() < option_palette + 32 ||
			rom.size() < description_font + 95 * 32 || rom.size() < description_palette + 32) {
			fprintf(stderr, "VR: menu title font or palette is missing from the data ROM\n");
			return {};
		}
		const auto glyph = [&](unsigned char character) {
			menu_image image{16, 24, {}};
			image.rgba.resize(size_t(image.width) * image.height * 4);
			for (int y = 0; y < image.height; y++) {
				for (int x = 0; x < image.width; x++) {
					const size_t tile = size_t(y / 8) * 2 + size_t(x / 8);
					const size_t offset = font + (size_t(character) - 0x20) * glyph_bytes +
						tile * 32 + size_t(y % 8) * 4 + size_t(x % 8 / 4) * 2;
					const uint16_t bits = uint16_t(rom[offset] | (uint16_t(rom[offset + 1]) << 8));
					const int pen = (bits >> (12 - (x % 4) * 4)) & 0xf;
					const size_t pixel = (size_t(y) * image.width + x) * 4;
					if (pen) {
						const size_t code = 0x400 + (size_t(character) - 0x20) * 6 + tile;
						const size_t color_offset = palette + ((code >> 7) - 8) * 32 + size_t(pen) * 2;
						const uint16_t color = uint16_t(rom[color_offset] | (uint16_t(rom[color_offset + 1]) << 8));
						for (int channel = 0; channel < 3; channel++) {
							const uint8_t value = pal5bit((color >> (channel * 5)) & 31);
							image.rgba[pixel + channel] = color & 0x8000 ? value : value >> 1;
						}
						image.rgba[pixel + 3] = 255;
					}
				}
			}
			return image;
		};
		menu_title_images images;
		const auto small_glyph = [&](int c, int height, size_t base, size_t colors) {
			menu_image image{8, height, std::vector<uint8_t>(size_t(8 * height * 4))};
			for (int y = 0; y < image.height; y++)
				for (int x = 0; x < image.width; x++) {
					const size_t offset = base + size_t(c - 0x20) * size_t(height / 8) * 32 +
						size_t(y / 8) * 32 + size_t(y % 8) * 4 + size_t(x / 4) * 2;
					const uint16_t bits = uint16_t(rom[offset] | (uint16_t(rom[offset + 1]) << 8));
					const int pen = (bits >> (12 - (x % 4) * 4)) & 0xf;
					if (!pen) continue;
					// Use the heading's yellow for the option font's main ink pen.
					const size_t color_offset = base == option_font && pen == 1
						? palette + 2 * 2 : colors + size_t(pen) * 2;
					const uint16_t color = uint16_t(rom[color_offset] | (uint16_t(rom[color_offset + 1]) << 8));
					const size_t pixel = (size_t(y) * image.width + x) * 4;
					for (int channel = 0; channel < 3; channel++) {
						const uint8_t value = pal5bit((color >> (channel * 5)) & 31);
						image.rgba[pixel + channel] = color & 0x8000 ? value : value >> 1;
					}
					image.rgba[pixel + 3] = 255;
				}
			return image;
		};
		for (int c = 0x20; c <= 0x5f; c++) {
			auto &original = images.replay_options[c - 0x20];
			original = small_glyph(c, 16, option_font, option_palette);
			auto &image = images.options[c - 0x20] = original;
			for (size_t i = 0; i < image.rgba.size(); i += 4)
				if (!image.rgba[i] && !image.rgba[i + 1] && !image.rgba[i + 2])
					image.rgba[i + 3] = 0;
		}
		for (int c = 0x20; c <= 0x7e; c++)
			images.descriptions[c - 0x20] = small_glyph(c, 8, description_font, description_palette);
		const auto caption = [&](std::string_view text) {
			constexpr int advance = 18;
			menu_image image{int(text.size()) * advance - 2, 24, {}};
			image.rgba.resize(size_t(image.width) * image.height * 4);
			for (size_t c = 0; c < text.size(); c++) {
				const auto source = glyph(uint8_t(text[c]));
				for (int y = 0; y < image.height; y++)
					std::copy_n(source.rgba.data() + size_t(y) * 16 * 4, 16 * 4,
						image.rgba.data() + (size_t(y) * image.width + c * advance) * 4);
			}
			return image;
		};
		images.paused = caption("PAUSED");
		images.menu = caption("MENU");
		return images;
	}
	menu_image replay_wheel_image() override
	{
		if (!ctx) {
			fprintf(stderr, "VR: replay input artwork requested before host initialization\n");
			return {};
		}
		const auto &rom = ctx->machine.maincpu_rom();
		menu_image image;
		// Course-selection panel drawn by FC2B7E, in the first banked data ROM.
		constexpr size_t address = 0x10e0d5d;
		constexpr SDL_Rect crop{46, 26, 72, 72};
		constexpr size_t graphics = 0x10575c8, palette = 0x104a6e8;
		constexpr size_t cols = 20, rows = 13;
		if (address + 12 + cols * rows * 2 > rom.size()) {
			fprintf(stderr, "VR: replay wheel artwork is missing from the data ROM\n");
			return {};
		}
		const auto word = [&](size_t offset) { return uint16_t(rom[offset] | (uint16_t(rom[offset + 1]) << 8)); };
		const auto dword = [&](size_t offset) { return uint32_t(word(offset)) | (uint32_t(word(offset + 2)) << 16); };
		if (word(address + 2) != 1 || dword(address + 4) != rows || dword(address + 8) != cols) {
			fprintf(stderr, "VR: invalid replay wheel artwork descriptor at %zx\n", address);
			return {};
		}
		std::array<uint16_t, cols * rows> entries;
		for (size_t i = 0; i < entries.size(); i++)
			entries[i] = uint16_t(word(address) + word(address + 12 + i * 2));
		for (const auto entry : entries) {
			if ((entry & 0x3fff) < 0x3900 || (entry & 0x3fff) > 0x39ff) {
				fprintf(stderr, "VR: invalid replay wheel artwork tile %04x\n", entry);
				return {};
			}
		}
		image.width = crop.w;
		image.height = crop.h;
		image.rgba.reserve(size_t(crop.w) * crop.h * 4);
		for (int y = crop.y; y < crop.y + crop.h; y++) {
			for (int x = crop.x; x < crop.x + crop.w; x++) {
				const uint16_t entry = entries[size_t(y / 8) * cols + x / 8];
				const size_t tile = (entry & 0x3fff) - 0x3900;
				const uint16_t bits = word(graphics + tile * 32 + (y % 8) * 4 + ((x % 8) / 4) * 2);
				const int pen = (bits >> (12 - (x % 4) * 4)) & 0xf;
				// Omit the panel background and the wheel's red instruction arrows.
				const bool opaque = pen != 0 && pen != 8 && pen != 12;
				const uint16_t color = word(palette + ((entry >> 7) & 1) * 32 + pen * 2);
				const auto channel = [&](int shift) {
					if (!opaque) return uint8_t(0);
					const int value = pal5bit((color >> shift) & 31);
					return uint8_t(color & 0x8000 ? value : value >> 1);
				};
				image.rgba.insert(image.rgba.end(), {
					channel(0), channel(5), channel(10), uint8_t(opaque ? 255 : 0)});
			}
		}
		remove_wheel_matte(image, pal5bit(word(palette + 8 * 2) & 31));
		return image;
	}
	bool replay_enabled() const override { return ctx && ctx->race_replay_enabled; }
	bool instant_replay_available() const override { return ctx && ctx->machine.work_ram()[0x1138] == 0x14; }
	bool in_active_race() const override
	{
		if (!ctx) return false;
		const auto phase = ctx->machine.work_ram()[0x1138];
		return phase >= 0x12 && phase <= 0x14;
	}
	bool in_attract_mode() const override { return ctx && game::vr::in_attract_mode(ctx->machine); }
	bool replay_available() const override
	{
		const auto recording = race_recording(!instant_replay_available());
		return recording && !recording->frames.empty();
	}
	std::unique_ptr<replay_session> create_replay_session(model1 &machine) override
	{
		return game::vr::make_replay_session(machine, *this);
	}
	const romset::definition &romset() const override { return ROMSET; }
	const control_profile &controls() const override { return CONTROLS; }
	const local_multiplayer_info *local_multiplayer() const override
	{
		static const local_multiplayer_info info{
			true, "Race type, course, language, car color and difficulty.",
			"Language, race type and course selection are shared; player settings are kept separately.",
			"Car color and difficulty.", "waiting for attract mode or course selection",
			"Change this player's steering and pedal axes.", true, 4
		};
		return &info;
	}
	std::unique_ptr<local_cabinet_link> make_local_link(model1 &first, model1 *second, model1 *monitor) override
	{
		return std::make_unique<local_link>(first, second, monitor);
	}
	std::unique_ptr<local_cabinet_link> make_local_link(std::span<model1 *const> players, model1 *monitor) override
	{
		return std::make_unique<local_link>(players, monitor);
	}
	local_multiplayer_status local_status(model1 &machine) const override
	{
		return {machine.work_ram()[0x1138], machine.read8(0x40dc8c), machine.read8(0x40d826)};
	}
	bool supports_lan() const override { return true; }
	lan_config local_lan_config() const override { return {{'M', '1', 'V', 'R'}, 3, 19794, 0, 0, 0, LAN_LINK, 0, 4}; }
	std::function<m1comm::memory(m1comm::memory)> lan_retirement_policy() const override { return retire_lan_snapshot; }
	std::vector<uint8_t> lan_settings() const override
	{
		const int language = language_value(ctx->machine);
		const int race = machine_setting_value(ctx->machine, machine_setting::race_type);
		const int course = machine_setting_value(ctx->machine, machine_setting::course_select);
		if (language < 0 || race < 0 || course < 0) return {};
		return {uint8_t(language), uint8_t(race), uint8_t(course)};
	}
	bool apply_lan_settings(std::span<const uint8_t> values) override
	{
		if (values.size() != 3 || values[0] > 1 || values[1] > 1 || values[2] > 3) {
			fprintf(stderr, "VR LAN: invalid shared race settings\n");
			return false;
		}
		set_language(ctx->machine, values[0]);
		set_machine_setting(ctx->machine, machine_setting::race_type, values[1]);
		set_machine_setting(ctx->machine, machine_setting::course_select, values[2]);
		return lan_settings() == std::vector<uint8_t>(values.begin(), values.end());
	}

	uint8_t analog_key_input(model1 &machine, int channel, bool low, bool high, uint8_t value,
		bool standard_steering = false) override
	{
		if (channel != 0) return game_host::analog_key_input(machine, channel, low, high, value);
		const bool entering_initials = machine.work_ram()[0x1138] == 0x1e && machine.read32(0x5018fc) != 0;
		const bool selecting_course = in_course_selection(machine);
		using screen = menu_steering::screen;
		const auto frame = machine.frame_number();
		const float seconds = steering_frame && *steering_frame == frame ? 0 : menu_steering::FRAME_SECONDS;
		steering_frame = frame;
		// The same integer km/h telemetry used by the qualifying driver.
		const float speed = float(machine.read32(0x400d14));
		return menu_wheel.update(entering_initials ? screen::initials : selecting_course ? screen::course : screen::none,
			low, high, value, standard_steering, speed, seconds);
	}

	void load_settings(const settings_map &settings) override
	{
		if (const auto it = settings.find("lod"); it != settings.end()) {
			if (it->second == "on" || it->second == "off") lod = it->second == "on";
			else fprintf(stderr, "VR: invalid lod '%s'; expected on or off\n", it->second.c_str());
		}
		if (const auto it = settings.find("rival_cars"); it != settings.end()) {
			if (it->second == "arcade" || it->second == "player") rival_player_model = it->second == "player";
			else fprintf(stderr, "VR: invalid rival_cars '%s'; expected arcade or player\n", it->second.c_str());
		}
		if (const auto it = settings.find("raytracing"); it != settings.end()) {
			if (it->second == "off" || it->second == "half" || it->second == "full") {
				rt_shadows = rt_reflections = it->second != "off";
				if (*rt_shadows) shadows_half = reflections_half = it->second == "half";
			} else fprintf(stderr, "VR: invalid raytracing '%s'; expected off, half or full\n", it->second.c_str());
		} else {
			const auto read_enabled = [&](const char *key, std::optional<bool> &value) {
				if (const auto it = settings.find(key); it != settings.end()) {
					if (it->second == "on" || it->second == "off") value = it->second == "on";
					else fprintf(stderr, "VR: invalid %s '%s'; expected on or off\n", key, it->second.c_str());
				}
			};
			const auto read_resolution = [&](const char *key, bool &half) {
				if (const auto it = settings.find(key); it != settings.end()) {
					if (it->second == "half" || it->second == "full") half = it->second == "half";
					else fprintf(stderr, "VR: invalid %s '%s'; expected half or full\n", key, it->second.c_str());
				}
			};
			read_enabled("raytrace_shadows", rt_shadows);
			read_enabled("raytrace_reflections", rt_reflections);
			read_resolution("shadow_resolution", shadows_half);
			read_resolution("reflection_resolution", reflections_half);
		}
		if (const auto coins = settings.find("arcade_coins"); coins != settings.end()) {
			int value;
			const auto &text = coins->second;
			const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
			if (result.ec == std::errc{} && result.ptr == text.data() + text.size() && value >= 0 && value <= FREE_PLAY)
				arcade_coin = value;
			else fprintf(stderr, "VR: invalid arcade_coins '%s'; expected 0 through %d\n", text.c_str(), FREE_PLAY);
		}
		const auto it = settings.find("draw_distance");
		if (it != settings.end()) {
			if (it->second == "arcade" || it->second == "extended") extended = it->second == "extended";
			else fprintf(stderr, "VR: invalid draw_distance '%s'; expected arcade or extended\n", it->second.c_str());
		}
		if (ctx) {
			set_extended_draw_distance(ctx->machine, extended);
			set_lod(ctx->machine, lod);
			set_player_model_rivals(ctx->machine, rival_player_model);
			apply_raytrace(ctx->machine);
		}
	}

	settings_map shared_display_settings() const override
	{
		return {{"draw_distance", extended ? "extended" : "arcade"}, {"lod", lod ? "on" : "off"},
			{"rival_cars", rival_player_model ? "player" : "arcade"},
			{"raytrace_shadows", rt_shadows.value_or(false) ? "on" : "off"},
			{"shadow_resolution", shadows_half ? "half" : "full"},
			{"raytrace_reflections", rt_reflections.value_or(false) ? "on" : "off"},
			{"reflection_resolution", reflections_half ? "half" : "full"}};
	}

	void save_settings(FILE *f) const override
	{
		fprintf(f, "draw_distance = %s\n", extended ? "extended" : "arcade");
		fprintf(f, "lod = %s\n", lod ? "on" : "off");
		fprintf(f, "rival_cars = %s\n", rival_player_model ? "player" : "arcade");
		fprintf(f, "raytrace_shadows = %s\n", rt_shadows.value_or(false) ? "on" : "off");
		fprintf(f, "shadow_resolution = %s\n", shadows_half ? "half" : "full");
		fprintf(f, "raytrace_reflections = %s\n", rt_reflections.value_or(false) ? "on" : "off");
		fprintf(f, "reflection_resolution = %s\n", reflections_half ? "half" : "full");
		if (arcade_coin >= 0) fprintf(f, "arcade_coins = %d\n", arcade_coin);
	}

	void start(host_context &context) override
	{
		ctx = &context;
		default_blue_pending = context.link_player == 2 &&
			machine_setting_value(context.machine, machine_setting::car_color) < 0;
		if (!enable_standalone_car_color(context.machine)) {
			fprintf(stderr, "VR: standalone car-color support could not be initialized\n");
			std::abort();
		}
		if (!enable_ranking_minutes(context.machine))
			fprintf(stderr, "VR: ranking times of 10 minutes or longer will be displayed incorrectly\n");
		set_extended_draw_distance(context.machine, extended);
		set_lod(context.machine, lod);
		set_player_model_rivals(context.machine, rival_player_model);
		if (!rt_shadows) rt_shadows = context.machine.rt_shadows_enabled();
		if (!rt_reflections) rt_reflections = context.machine.rt_reflections_enabled();
		apply_raytrace(context.machine);
	}

	std::vector<std::string> additional_save_names() const override
	{
		return {"rankings-normal.sav", "rankings-grand-prix.sav"};
	}

	bool load_additional_save(const std::string &name, std::span<const uint8_t> bytes) override
	{
		const auto names = additional_save_names();
		for (size_t i = 0; i < names.size(); ++i)
			if (name == names[i]) return ranking_data.load(int(i), bytes);
		return false;
	}

	std::vector<game_save> additional_saves() override
	{
		if (!ctx || ctx->replay) return {};
		ranking_data.capture(ctx->machine.nvram());
		std::vector<game_save> saves;
		const auto names = additional_save_names();
		for (int i = 0; i < 2; ++i)
			if (auto bytes = ranking_data.saved(i); !bytes.empty())
				saves.push_back({names[i], std::move(bytes)});
		return saves;
	}

	std::vector<menu_item> menu_items_after_controls() override
	{
		return { { "Cheats", "Optional single-player cheats.", {}, {},
			[this] {
				menu_page page{"Cheats", "", {}};
				page.items.push_back({ "Pass through rivals",
					"On lets your car pass through rival cars in single-player Normal and Grand Prix races. "
					"Unavailable in split-screen and linked multiplayer; the previous setting returns when playing alone. "
					"Walls, scenery and track collision are unchanged. "
					"Off by default; resets when the game restarts.",
					[this] {
						if (!single_player_cheats_available(ctx->machine)) return "Unavailable in multiplayer";
						return ctx->machine.cheats() & PASS_THROUGH_RIVALS ? "On" : "Off";
					},
					[this](int) {
						if (!single_player_cheats_available(ctx->machine)) return;
						if (!ctx->machine.set_cheats(ctx->machine.cheats() ^ PASS_THROUGH_RIVALS)) {
							fprintf(stderr, "VR: rival pass-through is unavailable\n");
							std::abort();
						}
						observe_recording_cheats();
					} });
				page.items.push_back({ "Extend time limit",
					"Adds 30 seconds at the start of a race and at each checkpoint while enabled. "
					"Already awarded time remains if switched off. Unavailable in split-screen and linked multiplayer. "
					"Off by default; resets when the game restarts.",
					[this] {
						if (!single_player_cheats_available(ctx->machine)) return "Unavailable in multiplayer";
						return ctx->machine.cheats() & EXTEND_TIME ? "On" : "Off";
					},
					[this](int) {
						if (!single_player_cheats_available(ctx->machine)) return;
						if (!ctx->machine.set_cheats(ctx->machine.cheats() ^ EXTEND_TIME)) {
							fprintf(stderr, "VR: time extension is unavailable\n");
							std::abort();
						}
						observe_recording_cheats();
					} });
				page.items.push_back(ctx->back_item());
				ctx->push_page(std::move(page));
			} } };
	}

	std::vector<menu_item> display_quality_menu_items() override
	{
		return { { "Draw distance", "Full shows distant scenery and cars in player and Live Monitor views; Arcade keeps the original range. Full costs more and applies to the next display list.",
			[this] { return extended ? "Full" : "Arcade"; },
			[this](int d) {
				extended = (int(extended) + d + 2) % 2;
				set_extended_draw_distance(ctx->machine, extended);
				ctx->settings_changed();
			} },
			{ "LOD", "On uses simpler distant cars; Off uses the most detailed. Full draw distance adds distant cars with simpler models. Scenery stays detailed. Off costs more.",
			[this] { return lod ? "On" : "Off"; },
			[this](int d) {
				lod = (int(lod) + d + 2) % 2;
				set_lod(ctx->machine, lod);
				ctx->settings_changed();
			} },
			{ "Rival cars", "Arcade uses simpler models. Player uses detailed player models with matched paint; colour boundaries may differ. Player costs more.",
			[this] { return rival_player_model ? "Player" : "Arcade"; },
			[this](int d) {
				rival_player_model = (int(rival_player_model) + d + 2) % 2;
				set_player_model_rivals(ctx->machine, rival_player_model);
				ctx->settings_changed();
			} },
			{ "Ray-traced shadows", "Experimental hard shadows. Half traces fewer rays with less detail. Uses GPU when supported; CPU can be very slow. Tunnel lighting also needs reflections.",
			[this] { return raytrace_quality(rt_shadows, shadows_half); },
			[this](int d) {
				change_raytrace_quality(rt_shadows, shadows_half, d);
				apply_raytrace(ctx->machine);
				ctx->settings_changed();
			} },
			{ "Ray-traced reflections", "Experimental water and car-paint reflections. Half traces fewer rays with less detail. Uses GPU when supported; CPU can be very slow. Tunnel lighting also needs shadows.",
			[this] { return raytrace_quality(rt_reflections, reflections_half); },
			[this](int d) {
				change_raytrace_quality(rt_reflections, reflections_half, d);
				apply_raytrace(ctx->machine);
				ctx->settings_changed();
			} } };
	}

	std::vector<menu_item> game_menu_items() override
	{
		return build_game_menu_items(true, true);
	}

	std::vector<menu_item> cabinet_game_menu_items() override
	{
		return build_game_menu_items(false, true);
	}

	std::vector<menu_item> shared_game_menu_items() override
	{
		return build_game_menu_items(true, false);
	}

	bool sync_shared_settings(model1 &primary) override
	{
		bool changed = false;
		const int language = language_value(primary);
		if (language < 0)
			fprintf(stderr, "VR: cannot synchronize language before valid EEPROM settings are available\n");
		else changed = set_language(ctx->machine, language);
		for (const auto setting : {machine_setting::course_select, machine_setting::race_type}) {
			const int value = machine_setting_value(primary, setting);
			if (value < 0) {
				fprintf(stderr, "VR: cannot synchronize shared setting %zu before valid EEPROM settings are available\n",
					size_t(setting));
				continue;
			}
			changed = set_machine_setting(ctx->machine, setting, value) || changed;
		}
		if (changed) ctx->settings_changed();
		return changed;
	}

	void sync_local_game_data(std::span<game_host *const> games) override
	{
		if (games.size() < 2 || games.size() > 4) {
			fprintf(stderr, "VR: invalid local ranking player count\n");
			return;
		}
		std::array<rankings *, 4> ranks{};
		std::array<std::vector<uint8_t> *, 4> memories{};
		for (size_t i = 0; i < games.size(); ++i) {
			auto *player = dynamic_cast<host *>(games[i]);
			if (!player || !player->ctx) {
				fprintf(stderr, "VR: invalid local ranking player\n");
				return;
			}
			if (player->ctx->replay || !game::vr::in_attract_mode(player->ctx->machine)) return;
			player->prepare_rankings();
			player->ranking_data.capture(player->ctx->machine.nvram());
			ranks[i] = &player->ranking_data;
			memories[i] = &player->ctx->machine.nvram();
		}
		rankings::share(std::span(ranks).first(games.size()), std::span(memories).first(games.size()));
	}

private:
	std::vector<menu_item> build_game_menu_items(bool shared, bool cabinet)
	{
		if (shared && !language_before) {
			language_before = language_value(ctx->machine);
			language_choice = *language_before;
		}
		std::vector<menu_item> items;
		if (shared) items.push_back({ "Language", "The game's own text for all players and the Live Monitor: Japanese or English. Changing it restarts the game when the menu closes.",
			[this] {
				return std::string(language_choice < 0 ? "-" : language_choice ? "English" : "Japanese");
			},
			[this](int d) {
				if (language_choice < 0) {
					fprintf(stderr, "VR: cannot change language before the game initializes its EEPROM settings\n");
					return;
				}
				language_choice = ((language_choice + d) % 2 + 2) % 2;
			} });
		if (!machine_before) {
			std::array<int, 4> values;
			for (size_t i = 0; i < values.size(); i++)
				values[i] = machine_setting_value(ctx->machine, machine_setting(i));
			machine_before = values;
			machine_choices = values;
		}
		static const std::array<const char *, 4> names{ "Car color", "Race type", "Course select", "Difficulty" };
		static const std::array<const char *, 4> help{
			"Your car's color in a race, including standalone play. Demo cars keep their arcade colors. Changing it restarts the game when the menu closes.",
			"The arcade's Normal race or 20-lap Grand Prix for all players, including solo play. "
			"Changing it restarts the game when the menu closes.",
			"Majority vote: you choose the course before each race (linked cabinets take the most votes). A course here is raced every time, "
			"skipping the course choice for the gears only. Changing it restarts the game when the menu closes.",
			"How fast the arcade's automatic difficulty rises: the more the game is played, the less starting time races get, from 65 seconds down to "
			"55 (Easy) or 50, sooner on harder settings. Changing it restarts the game when the menu closes."
		};
		static const std::array<std::vector<const char *>, 4> choices{ {
			{ "Red", "Blue", "Yellow", "Green", "Black", "Pink", "Sky blue", "Orange" },
			{ "Normal", "Grand Prix" },
			{ "Majority vote", "Beginner", "Medium", "Expert" },
			{ "Easy", "Normal", "Hard", "Hardest" }
		} };
		for (size_t i = 0; i < names.size(); i++)
			if ((i == size_t(machine_setting::course_select) || i == size_t(machine_setting::race_type)) ? shared : cabinet)
				items.push_back({ names[i], help[i],
				[this, i] {
					const int value = machine_choices[i];
					return std::string(value < 0 ? "-" : choices[i][value]);
				},
				[this, i](int d) {
					auto &value = machine_choices[i];
					if (value < 0) {
						fprintf(stderr, "VR: cannot change %s before valid EEPROM settings are available\n", names[i]);
						return;
					}
					const int count = int(choices[i].size());
					value = ((value + d) % count + count) % count;
				} });
		return items;
	}

public:
	void keep_arcade_settings() override
	{
		apply_settings();
		const int now = coin_setting(ctx->machine);
		if (!ctx->pc_mode && now >= 0 && now != arcade_coin) {
			arcade_coin = now;
			ctx->settings_changed();
		}
	}

	bool has_play_style() const override { return true; }
	bool has_reset_game_menu() const override { return false; }

	const char *picture_shape_help() const override
	{
		return "Wide shapes widen the view without stretching the HUD; off-center HUD elements follow the screen edges. ";
	}

	void before_frame() override
	{
		bool pressed = false, rear = false;
		for (int port : { 1, 2 }) {
			pressed |= !(ctx->machine.m_inputs[port] & CAMERA_CYCLE_INPUT);
			rear |= !(ctx->machine.m_inputs[port] & CAMERA_REAR_INPUT);
			ctx->machine.m_inputs[port] |= CAMERA_CYCLE_INPUT | CAMERA_REAR_INPUT;
		}
		const uint8_t phase = ctx->machine.work_ram()[0x1138];
		ctx->machine.set_rear_view(rear && (phase == 0x12 || phase == 0x14) && ctx->link_player != 3);
		cameras.update(ctx->machine, pressed);
		capture_race_start();
	}

	void after_frame() override
	{
		if (ctx && !ctx->replay && ctx->machine.past_boot()) {
			if (ctx->machine.nvram()[0xdf00] == 0xff) ranking_data.forget_shared();
			prepare_rankings();
			ranking_data.capture(ctx->machine.nvram());
		}
		finish_recorded_frame();
		// 0x13 is a brief transition between the grid countdown and racing.
		const uint8_t phase = ctx ? ctx->machine.work_ram()[0x1138] : 0;
		if (!ctx || ctx->link_player != 0 || phase < 0x12 || phase > 0x14) {
			race_snapshot.reset();
			race_gameplay.reset();
		}
	}

	void capture_race_start()
	{
		const uint8_t phase = ctx ? ctx->machine.work_ram()[0x1138] : 0;
		if (!ctx || ctx->link_player != 0 || phase < 0x12 || phase > 0x14) {
			race_snapshot.reset();
			race_gameplay.reset();
			return;
		}
		if (phase != 0x12 || race_snapshot) return;
		auto state = std::dynamic_pointer_cast<gameplay_state>(ctx->machine.game_state());
		model1::simulation_state snapshot;
		if (state && ctx->machine.save_simulation_state(snapshot, true)) {
			race_snapshot.emplace(std::move(snapshot));
			race_gameplay = *state;
		}
	}

	bool supports_quick_restart_race() const override { return true; }

	bool quick_restart_race() override
	{
		if (!ctx || ctx->link_player != 0 || !race_snapshot || !race_gameplay)
			return false;
		const uint8_t phase = ctx->machine.work_ram()[0x1138];
		if (phase < 0x12 || phase > 0x14) return false;
		auto state = std::dynamic_pointer_cast<gameplay_state>(ctx->machine.game_state());
		if (!state || !ctx->machine.load_simulation_state(*race_snapshot, true)) return false;
		clear_recording();
		const bool current_extended = state->extended_draw_distance;
		const bool current_lod = state->lod;
		const bool current_rivals = state->player_model_rivals;
		const bool current_standalone_color = state->standalone_car_color;
		*state = *race_gameplay;
		state->extended_draw_distance = current_extended;
		state->lod = current_lod;
		state->player_model_rivals = current_rivals;
		state->standalone_car_color = current_standalone_color;
		menu_wheel = {};
		steering_frame.reset();
		cameras = {};
		ctx->machine.set_rear_view(false);
		if (ctx->restart_cpu_runtime) ctx->restart_cpu_runtime();
		ctx->machine.smooth_cut();
		return true;
	}

	bool can_join_local_cabinet() const override
	{
		return game::vr::in_attract_mode(ctx->machine) || in_course_selection(ctx->machine);
	}

	void before_boot() override
	{
		apply_cabinet_role();
		prepare_rankings();
	}

	bool before_restart() override
	{
		prepare_rankings();
		return false;
	}

	bool booted() override
	{
		prepare_rankings();
		if (ctx && !ctx->replay && ctx->machine.past_boot())
			ranking_data.capture(ctx->machine.nvram());
		if (!recording_complete) clear_recording();
		race_snapshot.reset();
		race_gameplay.reset();
		menu_wheel = {};
		steering_frame.reset();
		language_before.reset();
		machine_before.reset();
		const bool monitor_changed = set_monitor_type(ctx->machine, 0);
		const bool link_changed = apply_cabinet_role();
		bool color_changed = false;
		if (default_blue_pending && machine_setting_value(ctx->machine, machine_setting::car_color) >= 0) {
			color_changed = set_machine_setting(ctx->machine, machine_setting::car_color, 1);
			default_blue_pending = false;
			if (color_changed) ctx->settings_changed();
		}
		const bool machine_changed = monitor_changed || link_changed || color_changed ||
			(!ctx->replay && ctx->machine.past_boot() && ranking_data.pending());
		const int now = coin_setting(ctx->machine);
		if (now < 0) return machine_changed;
		if (ctx->pc_mode) {
			if (now != FREE_PLAY && now != arcade_coin) {
				arcade_coin = now;
				ctx->settings_changed();
			}
			return set_coin_setting(ctx->machine, FREE_PLAY) || machine_changed;
		}
		return set_coin_setting(ctx->machine, arcade_coin >= 0 ? arcade_coin : now == FREE_PLAY ? 0 : now) || machine_changed;
	}

	restart menu_closed() override
	{
		return apply_settings() ? restart::game : restart::none;
	}

private:
	void clear_recording()
	{
		recorder.reset();
#if M1_REPLAY_STAGING_SUPPORTED
		recording_storage.reset();
#endif
		recording_complete = false;
		recording_failed = false;
		recording_frozen = false;
		recording_cheats = 0;
		recording_started.reset();
		recording_difficulty = -1;
		recording_error.clear();
		recording_phase = 0xff;
	}

	void fail_recording(std::string error)
	{
		recorder.reset();
#if M1_REPLAY_STAGING_SUPPORTED
		recording_storage.reset();
#endif
		recording_complete = false;
		recording_failed = true;
		recording_error = std::move(error);
		fprintf(stderr, "VR replay: %s\n", recording_error.c_str());
	}

	void observe_recording_cheats()
	{
		if (!ctx || !ctx->race_replay_enabled || recording_complete || recording_failed ||
			(!recorder && recording_phase != 0x12)) return;
		recording_cheats |= ctx->machine.cheats();
		if (recorder) recorder->observe_cheats(recording_cheats);
	}

	std::function<bool(model1 &)> capture_replay_checkpoint()
	{
		auto state = std::dynamic_pointer_cast<gameplay_state>(ctx->machine.game_state());
		auto snapshot = std::make_shared<model1::simulation_state>();
		if (!state || !ctx->machine.save_simulation_state(*snapshot, true)) return {};
		auto gameplay = std::make_shared<gameplay_state>(*state);
		return [snapshot, gameplay](model1 &machine) {
			auto target = std::dynamic_pointer_cast<gameplay_state>(machine.game_state());
			if (snapshot->link && !machine.link())
				machine.enable_link({}, snapshot->link_external_clock, snapshot->link_single_racer);
			if (!target || !machine.load_simulation_state(*snapshot, true)) return false;
			*target = *gameplay;
			return true;
		};
	}

	void begin_race_record_frame() override
	{
		if (!ctx || !ctx->race_replay_enabled) return;
		const uint8_t phase = ctx->machine.work_ram()[0x1138];
		const bool race_start = phase == 0x12 && recording_phase != 0x12;
		recording_phase = phase;
		if (race_start && (!recorder || recording_complete || recording_failed || recording_frozen)) {
			clear_recording();
			recording_phase = phase;
			const std::time_t now = std::time(nullptr);
			if (now == std::time_t(-1))
				fprintf(stderr, "VR replay: could not read the race start time\n");
			else recording_started = int64_t(now);
			recording_difficulty = machine_setting_value(ctx->machine, machine_setting::difficulty);
			if (recording_difficulty < 0)
				fprintf(stderr, "VR replay: race difficulty is unavailable\n");
		}
		observe_recording_cheats();
		if (phase == 0x12 && !recorder && !recording_failed) {
			// Phase 12 begins before the first race display list has been submitted.
			if (!ctx->machine.replay_scene_ready()) return;
			try {
				std::function<bool(model1 &)> restore;
				if (ctx->race_replay_verify_simulation) {
					restore = capture_replay_checkpoint();
					if (!restore) {
						fail_recording("Could not capture the race replay checkpoint.");
						return;
					}
				}
				const char *staging_setting = std::getenv("M1_EXPERIMENTAL_STAGED_REPLAY");
				const bool staged = staging_setting && std::string_view(staging_setting) == "1";
#if !M1_REPLAY_STAGING_SUPPORTED
				if (staged) {
					fail_recording("Experimental replay staging is unavailable on this platform.");
					return;
				}
#endif
				if (staged && ctx->data_dir.empty()) {
					fail_recording("Replay storage directory is unavailable.");
					return;
				}
				recorder = std::make_unique<race_replay::race_recorder>(
					ctx->machine, race_replay::race_recording::MAX_BYTES,
					ctx->race_replay_verify_simulation ? race_replay::recording_mode::scenes_and_simulation :
						race_replay::recording_mode::scenes, staged);
				recording_error = recorder->start();
#if M1_REPLAY_STAGING_SUPPORTED
				if (recording_error.empty() && staged) {
					recording_storage = staged_race_replay::make_worker(ctx->machine,
						std::filesystem::path(ctx->data_dir) / "replay-staging");
					auto source = std::make_shared<staged_race_replay::scene_source>(
						recorder->share(), recording_storage);
					recorder->set_scene_source(source);
					recorder->set_staged_save([source](const auto &data, const auto &dir, auto &saved) {
						return source->save(data, dir, saved);
					});
					recorder->set_staged_save_cancel([storage = recording_storage] {
						storage->request_stop();
					});
					recording_error = recording_storage->add(recorder->data().initial_scene, 0);
				}
#endif
				if (recording_error.empty()) recorder->observe_cheats(recording_cheats);
				if (recording_error.empty() && restore) recorder->set_restore(std::move(restore));
			} catch (const std::bad_alloc &) {
				fail_recording("Could not allocate the race replay recording.");
				return;
			} catch (const std::exception &exception) {
				fail_recording(std::string("Could not start replay storage: ") + exception.what());
				return;
			}
			if (!recording_error.empty()) {
				fail_recording(std::move(recording_error));
				return;
			}
		}
		if (!recorder || recording_complete || recording_failed || recording_frozen) return;
		recording_error = recorder->begin_frame();
		if (!recording_error.empty()) {
			fail_recording(std::move(recording_error));
		}
	}

	void finish_recorded_frame()
	{
		if (!recorder || recording_failed || recording_frozen) return;
#if M1_REPLAY_STAGING_SUPPORTED
		if (recording_storage) {
			if (auto error = recording_storage->error(); !error.empty()) {
				fail_recording(std::move(error));
				return;
			}
		}
#endif
		if (recording_complete) {
			if (ctx->machine.work_ram()[0x1138] == 0x12 && recording_phase != 0x12)
				clear_recording();
			return;
		}
		if (!recorder->data().metadata && recording_started && recording_difficulty >= 0)
			if (const auto result = completed_race_result_for(ctx->machine))
				recorder->set_metadata({*recording_started, result->best_lap_ticks, result->total_ticks,
					result->course, uint8_t(recording_difficulty), result->laps});
		if (ctx->machine.recorded_scene_has_model(0x100ede)) {
			recording_error = recorder->stop_before_frame();
			if (!recording_error.empty()) {
				fail_recording(std::move(recording_error));
				return;
			}
			recording_complete = true;
#if M1_REPLAY_STAGING_SUPPORTED
			if (recording_storage) recording_storage->seal();
#endif
			return;
		}
		recording_error = recorder->end_frame();
		if (!recording_error.empty()) {
			fail_recording(std::move(recording_error));
			return;
		}
#if M1_REPLAY_STAGING_SUPPORTED
		if (recording_storage) {
			const size_t count = recorder->data().frames.size();
			recording_error = recording_storage->add(recorder->data().frames.back().scene, count);
			if (!recording_error.empty()) {
				fail_recording(std::move(recording_error));
				return;
			}
			if (count > 300) recorder->release_scene(count - 301);
		}
#endif
		if (recorder->checkpoint_due()) {
			try {
				auto restore = capture_replay_checkpoint();
				if (!restore) {
					fail_recording("Could not capture the race replay checkpoint.");
					return;
				}
				recorder->add_checkpoint(std::move(restore));
			} catch (const std::bad_alloc &) {
				fail_recording("Could not allocate the race replay checkpoint.");
				return;
			}
		}
		const uint8_t phase = ctx->machine.work_ram()[0x1138];
		if (phase == 0x03 || phase == 0x07 || phase == 0x10) {
			clear_recording();
		}
	}

	std::shared_ptr<const race_replay::race_recording> race_recording(bool completed) const override
	{
		if (!recorder || recording_failed || (completed && !recording_complete) ||
			(!completed && recording_complete) || recorder->data().frames.empty()) return {};
		return recorder->share();
	}

	void freeze_race_recording() override
	{
		if (!recorder || recording_complete || recording_failed || recording_frozen) return;
		recorder->stop();
		recording_frozen = true;
	}

	void resume_race_recording() override
	{
		if (!recording_frozen || !recorder || recording_failed || recording_complete) return;
		recording_error = recorder->resume();
		if (!recording_error.empty()) {
			fail_recording(std::move(recording_error));
			return;
		}
		recording_frozen = false;
	}

	bool restore_race_recording(model1 &machine) const override
	{
		return recorder && recorder->data().restore && recorder->data().restore(machine);
	}

	const std::string &race_recording_error() const override { return recording_error; }

	menu_steering menu_wheel;
	std::optional<uint64_t> steering_frame;
	bool apply_cabinet_role()
	{
		auto &machine = ctx->machine;
		if (ctx->link_player == 0) {
			const int race = machine_setting_value(machine, machine_setting::race_type);
			if (race < 0) return false;
			if (race == 1) {
				if (!machine.link()) machine.enable_link({}, false, true);
				return set_link_player(machine, 1);
			}
			if (machine.link_single_racer()) machine.disable_link();
			return set_standalone(machine);
		}
		if (machine.link_single_racer()) machine.disable_link();
		return ctx->standalone_cabinet ? set_standalone(machine) :
			ctx->link_player == 3 ? set_live_monitor(machine) :
			set_link_player(machine, ctx->link_player);
	}

	bool apply_settings()
	{
		bool changed = apply_language();
		if (machine_before) {
			for (size_t i = 0; i < machine_choices.size(); i++) {
				if (machine_choices[i] == (*machine_before)[i]) continue;
				if (set_machine_setting(ctx->machine, machine_setting(i), machine_choices[i])) {
					changed = true;
					ctx->settings_changed();
				} else fprintf(stderr, "VR: could not apply machine setting %zu to EEPROM\n", i);
			}
			machine_before.reset();
		}
		if (changed) apply_cabinet_role();
		return changed;
	}

	void prepare_rankings()
	{
		if (!ctx || ctx->replay) return;
		const int race = machine_setting_value(ctx->machine, machine_setting::race_type);
		if (race >= 0) ranking_data.prepare(ctx->machine.nvram(), race);
	}

	bool apply_language()
	{
		const bool changed = language_before && *language_before != language_choice;
		language_before.reset();
		if (!changed) return false;
		if (!set_language(ctx->machine, language_choice)) {
			fprintf(stderr, "VR: could not apply language to the game's EEPROM settings\n");
			return false;
		}
		ctx->settings_changed();
		return true;
	}

	void apply_raytrace(model1 &machine) const
	{
		machine.set_raytrace_shadows_half(shadows_half);
		machine.set_raytrace_reflections_half(reflections_half);
		if (rt_shadows) machine.set_raytrace_shadows(*rt_shadows);
		if (rt_reflections) machine.set_raytrace_reflections(*rt_reflections);
	}

	host_context *ctx = nullptr;
	rankings ranking_data;
	bool extended = true;
	bool lod = false;
	bool rival_player_model = false;
	std::optional<bool> rt_shadows, rt_reflections;
	bool shadows_half = false, reflections_half = false;
	bool default_blue_pending = false;
	camera_cycle cameras;
	int arcade_coin = -1;
	std::optional<int> language_before;
	int language_choice = -1;
	std::optional<std::array<int, 4>> machine_before;
	std::array<int, 4> machine_choices{};
	std::optional<model1::simulation_state> race_snapshot;
	std::optional<gameplay_state> race_gameplay;
	std::unique_ptr<race_replay::race_recorder> recorder;
#if M1_REPLAY_STAGING_SUPPORTED
	std::shared_ptr<staged_race_replay::worker> recording_storage;
#endif
	bool recording_complete = false, recording_failed = false, recording_frozen = false;
	uint8_t recording_phase = 0xff;
	uint32_t recording_cheats = 0;
	std::optional<int64_t> recording_started;
	int recording_difficulty = -1;
	std::string recording_error;
};

}
}

std::unique_ptr<game_host> make_game_host() { return std::make_unique<game::vr::host>(); }
