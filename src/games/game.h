#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <istream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

class model1;
class audio_effects_router;

namespace game {

// A game, by its short name ("vf", "vr"): the regions folder build/<name>, its assets/games/<name>.
// Each game's folder (src/games/<name>/) defines its own and registers its definition (below).
struct id
{
	std::string_view name;
	friend constexpr bool operator==(id, id) = default;
	explicit operator bool() const { return !name.empty(); }
};
enum class host_axis : int8_t { none = -1, left_x, left_y, right_x, right_y, left_trigger, right_trigger };
enum class analog_kind : uint8_t { centered, pedal };

struct profile
{
	id title;
	std::string_view display_name;
	std::string_view romset;
	std::string_view recompiler_map;
	std::string_view make_regions;   // how a development build gets the regions (src/host/regions.h)
	// RAM the shared code reads: the camera pointer the game last sent (an offset in work RAM,
	// 0x500000 on; 0 between scenes, and until the boot's over), and the address of the game's mode
	// byte (in work RAM or the battery-backed 0x400000 on), test_menu_mode in its test menu. Unset
	// until the game's RAM layout is known.
	std::optional<uint32_t> camera_ram;
	std::optional<uint32_t> mode_ram;
	uint8_t test_menu_mode;
	// The V60's average cycles per instruction (the cores charge MAME's estimate of 8 each).
	double cpu_cycles_per_instruction = 8;
	std::span<const std::array<uint32_t, 2>> recompiler_ram; // mutable executable ranges, exclusive end
	bool trace_simulation_frames = false; // opt in to optional Android frame-timing diagnostics
};

struct io_profile
{
	// Active-low input bytes, ordered [system, player 1, player 2], with bit 0 first.
	std::array<std::string_view, 24> digital_controls;
	// ADC channels 0-7; the I/O board's secondary switch selects channels 4-7.
	std::array<std::string_view, 8> analog_controls;
	std::array<std::string_view, 8> analog_environment;   // raw port values (tools/model1run)
	std::array<uint8_t, 8> analog_neutral;                 // raw port value at rest
	std::array<host_axis, 8> host_axis_defaults;
	std::array<analog_kind, 8> analog_kinds;
	// The host reads a channel as 0 (stick left/forward, key `low`) to 255 (right/back, key `high`),
	// then maps it onto the cabinet's calibrated range, reversed where the hardware counts the other way.
	struct analog_range { uint8_t low = 0, high = 255; bool reverse = false; };
	std::array<analog_range, 8> analog_ranges{};
	std::array<uint8_t, 8> analog_player{};                // whose pad and keys drive the channel (0, 1)
	bool standin_analog = false;                           // direct inputs for a game-specific I/O bridge

	uint8_t analog_port(size_t channel, uint8_t host) const
	{
		const analog_range &r = analog_ranges[channel];
		const int value = r.low + (host * (r.high - r.low) + 127) / 255;
		return uint8_t(r.reverse ? r.low + r.high - value : value);
	}
	uint8_t analog_host(size_t channel, uint8_t port) const
	{
		const analog_range &r = analog_ranges[channel];
		const int span = r.high - r.low;
		if (span <= 0) return 0;
		int value = std::clamp(int(port), int(r.low), int(r.high));
		if (r.reverse) value = r.low + r.high - value;
		return uint8_t(((value - r.low) * 255 + span / 2) / span);
	}
};

struct tgp_hle_callbacks
{
	std::function<void()> fifo_push;
	std::function<void()> reset;
};

struct gameplay_state
{
	virtual ~gameplay_state() = default;
	uint32_t cheats = 0;
};

enum class reflection_surface { none, water, paint };

struct surface_effects
{
	uint16_t material;
	bool raytrace = true;
	bool raytrace_occluder = true; // false keeps receivers but omits this face from the BVH
	bool hidden = false;
	reflection_surface reflection = reflection_surface::none;
	float emissive = 0; // relative local-light intensity
	bool emissive_cluster = false;
	float depth_bias = 0; // model units along the face normal; positive sorts toward the camera
	bool reflection_decal = false; // reflected coplanar detail, not a shadow caster
	bool receive_shadow = true;
	bool shadow_support = false;
	float shadow_support_bias = 0; // model-space tolerance for intersecting supporting surfaces
	std::optional<std::array<float, 3>> reflection_normal; // model-space reflection shading normal
};

// Optional per-object effects, in model coordinates and BGR555 colour components.
// A negative polygon result omits it; nonnegative values are passed to colour.
struct object_effects
{
	bool hidden = false;
	bool raytrace = true;
	bool raytrace_occluder = true; // false keeps receivers but omits this object from the BVH
	int lightmode = -1;
	std::function<void(float &, float &, float &)> point;
	std::function<void(float &, float &, float &)> normal;
	std::function<int(int)> polygon;
	// Remap a texture word's material before palette lookup, retaining its lighting flags.
	std::function<uint16_t(uint16_t)> material;
	// World faces: index, flags, model-space normal, RT collection active, mutable surface.
	std::function<void(int, uint32_t, const std::array<float, 3> &, bool, surface_effects &)> surface;
	std::function<void(uint32_t, int, int &, int &, int &)> colour;
};

struct model_bounds
{
	std::array<float, 3> center, extent;
	float radius = 0;
};

struct render_object
{
	uint32_t texture, polygon, size;
	uint32_t owner = 0;
	std::optional<std::array<float, 12>> transform;
	float fade = 1;                                // its colours scaled toward black (1: as lit)
	std::optional<model_bounds> bounds;             // optional model-space bound for renderer-only copies
	// (smooth motion) nonzero: a copy with a transform that pairs with the nearest one with the same
	// key in the older list's paired slot, its transform blended with that one's
	uint64_t key = 0;
	std::optional<std::array<float, 3>> light;      // optional display-list light vector for polygon shading
};

struct record_visibility
{
	uint32_t owner;
	std::array<float, 3> position;
	bool culled;
};

struct replay_camera_rig
{
	static constexpr int VIEW_COUNT = 6;
	uint32_t owner;
	// Model-to-view matrices: player and broadcast views, followed by their look-back views.
	std::array<std::array<float, 12>, VIEW_COUNT * 2> views;
	// Optional world-to-view rotations, independent of the followed car's pose.
	std::optional<std::array<std::array<float, 9>, VIEW_COUNT * 2>> eye_turns;
	std::array<std::array<float, 2>, VIEW_COUNT * 2> sky_scroll{};
	std::array<std::array<float, 2>, VIEW_COUNT * 2> zoom{};
	std::array<uint32_t, VIEW_COUNT * 2> cut{};
	// A culled car still needs its recorded model-to-view pose when followed.
	std::optional<std::array<float, 12>> anchor;
	uint32_t texture = 0, polygon = 0;
};

// Tile-map entries (as the tile RAM holds them, w x h, row-major) placed at an arcade tile
// column and row: artwork a replay draws over its picture with the machine's own tiles.
struct replay_tiles
{
	int col = 0, row = 0, w = 0, h = 0;
	std::vector<uint16_t> entries;
	bool operator==(const replay_tiles &) const = default;
};

enum class tile_cache_policy { frame, revision, revision_ignore_palette };

struct replay_sky_inputs
{
	std::array<float, 4> heading{}, previous{};
};

struct gameplay_callbacks
{
	uint32_t supported_cheats = 0;
	std::shared_ptr<gameplay_state> state;
	std::function<void()> reset;
	std::function<void()> frame_begin;
	std::function<void()> frame_end;
	// Receive-only local cabinets may take a race snapshot before any cabinet advances.
	std::function<void(model1 *)> observe;
	// Optional aligned work-RAM words to observe after the CPU writes them (mask: bytes written).
	uint32_t work_ram_watch = 0, work_ram_watch_extra = 0;
	std::function<void(uint16_t)> work_ram_written, work_ram_written_extra;
	// Optional adjustment of a completed TGP result as the V60 reads it.
	std::function<uint32_t(uint32_t, uint32_t)> copro_result;
	// Optional adjustment of a word the V60 writes to the TGP's input FIFO (PC, value).
	std::function<uint32_t(uint32_t, uint32_t)> copro_write;
	// Optional adjustment of 32-bit reads in an inclusive address range (PC, address, value).
	// A zero end observes only read32_watch.
	uint32_t read32_watch = 0;
	uint32_t read32_watch_end = 0;
	std::function<uint32_t(uint32_t, uint32_t, uint32_t)> read32_value;
	// Optional adjustment of the 8- and 16-bit reads by instructions in [read_pc_first, read_pc_last]
	// (PC, address, value). These include the instructions' own bytes from the program ROM.
	uint32_t read_pc_first = 0, read_pc_last = 0;
	std::function<uint16_t(uint32_t, uint32_t, uint16_t)> read_value;
	// Extra renderer-only objects attached to a matrix as the CPU writes it. The argument is the
	// display-list halfword written; the callback may set it to an earlier matrix command of the
	// same list, whose extras the result then replaces (an empty result removes them).
	std::function<std::vector<render_object>(uint32_t &)> matrix_objects;
	// World-to-view camera recovered from completed matrix writes, for games without camera RAM.
	std::function<std::optional<std::array<float, 12>>(int)> draw_camera;
	// Identify a world-space matrix write whose origin look-back should orbit (owner).
	std::function<bool(uint32_t)> rear_view_pivot;
	std::function<bool(uint32_t)> replay_camera_target;
	std::function<bool(uint32_t, uint32_t)> replay_camera_anchor_model;
	std::function<std::vector<replay_camera_rig>()> replay_camera_rigs;
	std::function<std::vector<uint8_t>()> capture_replay_camera_inputs;
	std::function<std::optional<std::vector<replay_camera_rig>>(const std::vector<uint8_t> &)> replay_camera_rigs_from_inputs;
	std::function<std::optional<replay_sky_inputs>()> replay_sky;
	// Whether the recorded game HUD describes the current replay camera.
	std::function<bool()> replay_recorded_hud;
	// Presentation-only tile artwork over a replay whose recorded HUD is hidden (never written to RAM).
	std::function<std::vector<replay_tiles>()> replay_overlay;
	// Renderer-only model selection; false omits the object from this view.
	std::function<bool(uint32_t, uint32_t &, uint32_t &, uint32_t &)> replay_camera_model;
	std::function<std::vector<render_object>(uint32_t, uint32_t)> replay_camera_parts;
	// Snapshot active records when a relevant matrix is written, before visibility advances.
	std::function<std::vector<game::record_visibility>(uint32_t)> record_visibility;
	std::function<void()> render_begin;
	std::function<void()> render_end;
	std::function<std::vector<uint8_t>()> save_render_state;
	std::function<bool(const std::vector<uint8_t> &)> load_render_state;
	std::function<bool(const model1 &)> sync_render_settings;
	// Look-back model replacement: owner, mutable texture, polygon and face limit. No display-list writes.
	std::function<void(uint32_t, uint32_t &, uint32_t &, uint32_t &)> rear_view_model;
	// Renderer-only model replacement: owner, mutable texture, polygon and face limit.
	std::function<void(uint32_t, uint32_t &, uint32_t &, uint32_t &)> object_model;
	// Optional world-space object filter and parts relative to an object's transform.
	std::function<bool(uint32_t, uint32_t)> object_visible;
	std::function<std::vector<render_object>(uint32_t, uint32_t)> object_parts;
	// Owner is the recorded RAM record, 1 for the static world, or 0 when unknown.
	std::function<object_effects(uint32_t, uint32_t, uint32_t, uint32_t, const float *)> object;
	// Diagnostic outlines instead of filled polygons; nullopt omits an object.
	std::function<std::optional<uint32_t>(uint32_t, uint32_t)> wireframe;
	std::function<std::optional<uint16_t>(uint32_t)> backdrop_tile;
	std::function<std::vector<uint32_t>(std::string_view)> screen_hashes;
	std::function<std::optional<std::string_view>(uint32_t)> screen_name;
	std::function<bool(uint32_t, bool)> wide_scene;
	// False keeps a narrow screen pillarboxed instead of extending its tile-map backdrop.
	std::function<bool()> extend_backdrops;
	// Tile artwork known to repeat horizontally: continue its map across a wide scene at 1:1.
	std::function<bool(int layer)> repeat_tile_layer;
	// Widescreen: a tile layer as drawn this game frame, `ext` columns each side of the
	// arcade's 496 (`width` = 496 + 2 * ext, pixels 0x00rrggbb, 0xff000000 for nothing). The game may
	// fill the sides, which are otherwise empty (or map-wrapped for a narrow screen's opaque
	// backdrop); true when it did.
	// Side pixels may use inverse alpha (0 opaque, 255 transparent) for edge coverage.
	std::function<bool(int layer, uint32_t *pixels, int width, int height, int ext)> layer_sides;
	// Non-tile state used by layer_sides; equal revisions must produce the same side treatment.
	std::function<uint64_t(int layer)> layer_sides_revision;
	std::function<tile_cache_policy(int layer, bool wide)> tile_cache;
	// Tile-map entries suppressed only while the host menu overlays attract mode.
	std::function<std::vector<uint16_t>()> attract_menu_hidden_tiles;
};

// What the shared video code (src/machine) needs to know about a game's own data: none of it is
// the board's, each is where one game keeps something in its ROM or RAM.

// A stage sky's panorama record in the program ROM (see model1_sky.cpp). `top`: a one-row record
// the game streams over the panorama's top row (0: none).
struct sky_record
{
	std::string_view name;
	uint32_t rom;
	uint32_t top = 0;
};

// The RAM the game's sky-scroll routine reads (byte addresses in RAM B, see model1_interp.cpp):
// the camera's heading (1/32 pixel) and height, the last game frame's, and the byte whose bit 0
// marks the video frame between two game frames. tile_pair instead holds whole-pixel scrolls:
// bit 0 selects the current pair, otherwise their half-sum (with the current pair's flags).
struct sky_camera
{
	uint32_t heading, height, last_heading, last_height, between;
	enum class format { camera, tile_pair };
	format layout = format::camera;
	uint32_t control = 0;            // tile_pair: bit 2 disables the sky layer on direct frames
};

// A texture block the game leaves unset (all FFFF) that the cabinet shows in one palette pen,
// for the polygons in [poly_first, poly_last] only.
struct unset_texture_pen
{
	uint32_t poly_first, poly_last, texture;
	uint16_t pen;
};

// What the game itself says each part of its 3D is, read as it writes its display list (see
// blend_by_records): each instruction writing a matrix command and the register then holding the
// record of the thing drawn (records lie in [records_from, records_to); any other value: the still
// world), and where the camera is in RAM B as the list is written (or gameplay's draw_camera).
// The camera's 12 floats are the rotation taking
// the world to the view, by columns, then the view's translation, like a list's matrix).
struct matrix_writer
{
	uint32_t pc;
	int record_register;
	uint32_t caller = 0;             // optional return address at SP; first matching writer wins
	int32_t record_offset = 0;
	bool indirect = false;          // read the record pointer at register + offset
	bool camera_follow = true;       // receives the filtered camera turn, unless this writer is scenery
};

struct draw_records
{
	std::vector<matrix_writer> writers;
	uint32_t records_from, records_to;
	uint32_t camera;                 // RAM B address; zero when gameplay supplies draw_camera
};

struct hud_view
{
	float x, y;
	int edge;                       // -1: left, +1: right
};

struct hud_tile_range
{
	uint16_t first, last;
};

struct tile_slide
{
	uint8_t mode;
	int layer, distance;
};

struct video_traits
{
	bool smooth_frames = false;      // the 3D blended between game frames (a 30 Hz game's)
	bool separate_parts = false;     // the parts are separate objects (ships, shots), not a fighter's limbs
	bool raytrace = false;
	float camera_cut_distance = 8;   // (records) a camera move a game frame beyond this is a cut, not blended
	// (records) a turn over camera_cut's limit carrying on a swing (the list before turned at least half
	// as far about much the same axis) is blended: Wing War's ending whips round its landing aircraft
	bool camera_swings = false;
	int default_fps = 120;           // the Frame rate setting's first-run choice (30: the arcade's, no blending)
	bool pin_hud_edges = false;      // move off-center, non-full-screen HUD graphics into widescreen sides
	bool partial_hud_updates = false; // layer 1 supports dirty-band rebuilding
	bool tile_span_clear = false;    // transparent layers can clear only their previous row spans
	// widescreen: the opaque tile layers (the backdrop) stretched across the width; else drawn 1:1,
	// the sides of each the colour of its edges where those are one colour, black where not
	bool stretch_backdrops = true;
	bool separate_overlay_parts = false; // above-HUD 3D can remain separate in parts composition
	uint8_t centered_scroll_layers = 0;
	int centered_scroll_y0 = 0, centered_scroll_y1 = 0; // line-scrolled panel kept within the arcade width
	// widescreen: a row a layer covers edge to edge repeats its edge's pattern across the side
	// (else carries its edge pixel out, the plain curtain)
	bool repeat_curtains = false;
	std::vector<uint32_t> foreground_objects;   // screen-space 3D overlays, sorted after world geometry
	std::vector<uint32_t> right_edge_objects;   // whole screen-space models anchored to the right edge
	std::vector<hud_view> edge_views;           // HUD projection translations, separate from the world camera
	std::vector<hud_view> edge_viewports;       // HUD viewport centers; move their clip bounds together
	std::vector<hud_tile_range> hud_tile_groups; // artwork kept separate from nearby centered prompts
	std::vector<tile_slide> wide_tile_slides; // non-wrapping overlays, travelling from the wide screen's edge
	// polygon ROM addresses below this are the scenery a moving model's shadow falls on, which
	// above 1x has its shadows kept off the models (0: no such split, shadows drawn as the arcade)
	uint32_t scenery_polys_end = 0;
	// models (first polygon's ROM address, ranges [first, last)) that never move by themselves:
	// blended between game frames by the camera's move only (SWA's Death Star and destroyer scenery;
	// { 0, 0 }: none known)
	uint32_t still_models[6][2] = {};
	std::vector<uint32_t> camera_anchors;   // stationary models whose unchanged axes determine the camera's move
	bool still_model(uint32_t m) const
	{
		for (const auto &r : still_models) if (m >= r[0] && m < r[1]) return true;
		return std::find(camera_anchors.begin(), camera_anchors.end(), m) != camera_anchors.end();
	}
	// still models laid as a surface: a step between two of its pieces, opened by blending them
	// apart, is closed in the pictures between game frames (other still models' gaps are open, the
	// lists showing what is beyond)
	uint32_t step_models[2][2] = {};
	bool step_model(uint32_t m) const
	{
		for (const auto &r : step_models) if (m >= r[0] && m < r[1]) return true;
		return false;
	}
	std::vector<sky_record> skies;    // empty: no hi-res skies
	bool sky_replay_only = false;
	int sky_tile_map = 0, sky_first_row = 0;   // where the game streams the panoramas
	std::optional<sky_camera> sky_scroll;      // none: the sky's scroll as the tile chip has it
	std::vector<unset_texture_pen> unset_texture_pens;
	std::optional<draw_records> records;   // none: the parts matched from the lists alone
	// Nonzero keys opt related objects into geometric occlusion ordering within their group.
	uint16_t (*occlusion_group)(uint32_t owner) = nullptr;
};

class auto_play;
struct macro;

// What a game gives the shared code. Each game's folder has one (src/games/<name>/game.cpp) and
// registers it when the program starts, so a binary has the games it links and nothing here
// names them.
struct definition
{
	const profile *info = nullptr;
	const io_profile *io = nullptr;
	const video_traits *video = nullptr;
	tgp_hle_callbacks (*tgp_hle)(model1 &) = nullptr;           // none: the TGP runs its own program
	gameplay_callbacks (*gameplay)(model1 &) = nullptr;
	// scripted play (src/games/script.h): nullptr for a scenario the game hasn't
	std::unique_ptr<auto_play> (*play)(const std::string &scenario, uint32_t seed, bool checks) = nullptr;
	bool (*macros)(const std::string &cmd, std::istream &args, macro &out) = nullptr;   // nullptr: none
	std::unique_ptr<audio_effects_router> (*replay_audio)(std::span<const uint8_t> rom) = nullptr;
};

// in a game's game.cpp: static const game::registration REGISTERED{ { &PROFILE, ... } };
struct registration
{
	explicit registration(const definition &d);
};

// the game's definition; an unknown game ends the program with a message
const definition &get_definition(id title);
// the games in this binary, by name
std::vector<id> registered();

tgp_hle_callbacks make_tgp_hle(id title, model1 &machine);
gameplay_callbacks make_gameplay(id title, model1 &machine);
const video_traits &get_video(id title);

const profile &get(id title);
const io_profile &get_io_profile(id title);
// by its short name ("vf", "vr"), among the games in this binary
std::optional<id> find(std::string_view short_name);

}
