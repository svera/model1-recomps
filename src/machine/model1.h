// Sega Model 1: memory map, interrupts, the TGP coprocessor as
// C functions (MAME 0.210's simulation) and the polygon rasterizer (MAME's model1_v.cpp).
// Ported from MAME's Model 1 driver, BSD-3-Clause, copyright-holders: Olivier Galibert.
#pragma once
#include <algorithm>
#include <cstdlib>
#include "parallel.h"
#include <cmath>
#include <unordered_map>
#include <array>
#include <atomic>
#include <future>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include "../games/game.h"

#include "mame_lite.h"
#include <map>
#include "s24tile.h"
#include "../gpu/gpu3d.h"
#include "m1audio.h"
#include "model1io.h"
#include "model1io2.h"
#include "m1comm.h"
#include "model1_raytrace.h"
#include "../core/v60_device.h"

#include <glm/vec3.hpp>

#define TGP_FUNCTION(name) void name()
enum { MAT_STACK_SIZE = 32 };

namespace replay_blocks { class builder; struct archive; }
namespace replay_pages { class encoder; }

class model1 : public v60_bus
{
	friend struct model1_sky_test;
	friend struct model1_video_test;
	friend struct model1_native_test;
public:
	// Screen: 496x384, 60 Hz (MAME: 16 MHz pixel clock, 656x426 total)
	static constexpr int SCREEN_W = 496, SCREEN_H = 384;

	struct regions
	{
		std::vector<uint8_t> maincpu, copro_tables, copro_data, polygons, sndcpu, pcm1, pcm2;
		std::vector<uint8_t> tgp_program;   // 315-5724.bin, when the set has it
		std::vector<uint8_t> ioboard;       // epr-14869b.25 (model1io), when there
		std::vector<uint8_t> ioboard2;      // epr-16891.6 (advanced Model 1 I/O board), when there
		std::vector<uint8_t> mpegcpu, mpeg; // DSB ROMs (SWA): enable_sound adds the board when present
		game::id title;                 // the game (src/games: its own code and data)
		bool replay_presentation = false; // only isolated race-playback machines accept camera overrides
	};

	struct lightparam_t
	{
		float a = 0, d = 0, s = 0;
		int p = 0;
	};

	struct simulation_state
	{
		v60_device::state cpu;
		uint64_t frame = 0, tgp_cycles = 0;
		int scanline = 0;
		double cpu_owed = 0;
		std::vector<uint8_t> ram_a, ram_b;
		std::vector<uint16_t> display_list0, display_list1, palette, colour_xlat, tgp_ram;
		std::array<std::vector<uint32_t>, 2> render_owners;
		std::array<std::vector<uint8_t>, 2> render_camera_follow;
		std::array<std::optional<uint32_t>, 2> render_camera_targets;
		std::array<std::vector<game::replay_camera_rig>, 2> render_camera_rigs;
		std::array<std::vector<uint8_t>, 2> render_camera_inputs;
		std::array<lightparam_t, 256> render_lightparams{};
		std::vector<uint32_t> poly_ram, copro_ram;
		segas24_tile::memory_state tile_memory;
		std::array<uint32_t, 0x2000> pens{};
		std::array<uint8_t, 0x800> dpram{};
		std::array<uint8_t, 3> inputs{}, frame_inputs{};
		std::array<uint8_t, 8> analog_inputs{};
		uint8_t lamps = 0;
		uint32_t bank_base = 0;
		std::array<uint16_t, 2> listctl{};
		int uart_txbuf = -1, uart_shift = -1, uart_rx = -1, uart_shift_left = 0, uart_rx_left = 0;
		uint8_t io_command = 0;
		int64_t io_ack = 0;
		std::array<uint16_t, 2> timer_period{}, timer_val{};
		std::array<int64_t, 2> timer_remain{};
		uint16_t timer_mode = 0;
		uint8_t irq_status = 0, irq_mask = 0;
		int last_irq = 0;
		std::array<uint32_t, 3> copro_bases{};
		std::array<uint32_t, 4> copro_atan_base{};
		uint32_t copro_data_base = 0, copro_ram_adr = 0;
		u32_fifo::state copro_fifo_in, copro_fifo_out;
		uint32_t v60_copro_fifo_r = 0, v60_copro_fifo_w = 0;
		uint32_t pushpc = 0;
		std::array<float, 12> cmat{};
		std::array<float, MAT_STACK_SIZE * 12> mat_stack{};
		std::array<float, 21 * 12> mat_vector{};
		int32_t mat_stack_pos = 0;
		float acc = 0, tgp_int_px = 0, tgp_int_py = 0, tgp_int_pz = 0;
		uint32_t tgp_int_adr = 0;
		uint16_t v60_copro_ram_adr = 0, v60_copro_ram_latch[2]{}, copro_hle_ram_scan_adr = 0;
		int ccount = 0;
		std::shared_ptr<void> lle;
		std::optional<model1io::state> io_board;
		std::optional<m1comm::state> link;
		bool link_external_clock = false;
		bool link_single_racer = false;
	};

	// Testing (the host's M1_TRACE): the one-off work done since the counts were last cleared.
	struct work_trace {
		int tiles_full = 0, layers = 0, sky_build = 0, sky_scale = 0, sky_scale_sync = 0, padded = 0;
		uint64_t replay_logic_decodes = 0;
		uint64_t arcade_draws = 0;
		uint64_t tiles_ns = 0, layers_ns = 0, sky_build_ns = 0, sky_scale_ns = 0, padded_ns = 0, edge_ns = 0;
		uint64_t screen_ns = 0, scene_3d_ns = 0;
	} m_work;
	bool benchmark_vertex_reuse = false;
	bool early_face_rejection = true;
#if defined(__ANDROID__) && defined(M1_ALWAYS_FRAME_TIMINGS)
	struct face_lighting_counts {
		uint64_t lit = 0, evaluations = 0, rejected = 0, rejected_evaluations = 0;
		uint64_t shared_plane = 0, before_crossing = 0;
	};
	face_lighting_counts *benchmark_face_lighting = nullptr;
	struct geometry_counts {
		uint64_t objects = 0, faces = 0, direct_faces = 0, quads = 0;
		uint64_t clip_crossings = 0, spans = 0, rows = 0;
	};
	geometry_counts *benchmark_geometry = nullptr;
#endif
#if defined(__ANDROID__) || defined(__APPLE__)
	bool hud_partial_updates = true;
#if defined(__ANDROID__) && defined(M1_ALWAYS_FRAME_TIMINGS)
	bool hud_benchmark_baseline = false;
#endif
#endif
	static uint64_t trace_ns();
#ifdef M1_ALWAYS_FRAME_TIMINGS
	struct work_timer {
		uint64_t &total;
		uint64_t start = trace_ns();
		~work_timer() { total += trace_ns() - start; }
	};
#endif

	explicit model1(regions &&r);
	explicit model1(std::shared_ptr<const regions> shared);
	game::id title() const { return m_regions.title; }
	regions copy_regions() const;
	std::shared_ptr<const regions> share_replay_regions() const;
	bool copy_picture_from(const model1 &source);
	void reset();
	// Linked snapshots require an already configured link with the same clock mode. The transport
	// and sound-board state are not captured; callers must isolate or reproduce those separately.
	bool save_simulation_state(simulation_state &saved, bool include_link = false) const;
	bool load_simulation_state(const simulation_state &saved, bool include_link = false);
	struct render_scene;
	// In-memory presentation only: no CPU/device state and no simulation verification.
	std::string capture_render_scene(std::shared_ptr<const render_scene> &previous, size_t &allocated);
	static std::weak_ptr<const void> render_scene_storage_lifetime(const render_scene &scene);
	std::string load_render_scene(const render_scene &scene);
	// Portable-format prototypes; decoding is intended for an isolated presentation machine.
	std::string encode_replay_scene(const render_scene &scene, replay_blocks::builder &builder, size_t &record,
		replay_pages::encoder *compressed = nullptr);
	std::string decode_replay_scene(const replay_blocks::archive &archive, size_t record,
		std::shared_ptr<const render_scene> &scene, size_t &allocated);
	struct shared_scene_encoder;
	struct shared_scene_decoder;
	std::shared_ptr<shared_scene_encoder> make_shared_scene_encoder(replay_blocks::builder &builder);
	std::shared_ptr<shared_scene_decoder> make_shared_scene_decoder(const replay_blocks::archive &archive);
	std::string encode_shared_scene(const render_scene &scene, shared_scene_encoder &encoder, size_t &record);
	std::string decode_shared_scene(shared_scene_decoder &decoder, size_t record,
		std::shared_ptr<const render_scene> &scene, size_t &allocated);
	static size_t render_scene_3d_records(const render_scene &scene);
	bool recorded_scene_has_model(uint32_t polygon) const;
	void set_scene_recording(bool on) { m_scene_recording = on; }
	// One video frame: CPU time, the vblank IRQ, the display-list scan and the render.
	void run_frame();
#if defined(__ANDROID__) && defined(M1_ALWAYS_FRAME_TIMINGS)
	bool trace_simulation_phases = false;
#endif
	static constexpr int FRAME_LINES = 424, FRAME_VBLANK = 384;
	static constexpr double SCANLINE_USEC = 656.0 / 16.0;
	// One scanline, including begin/end-of-frame work at the boundaries.
	void run_scanline();
	int scanline() const { return m_scanline; }
	// Replay hooks run at the same scanline as the external event. Overrides are intended for
	// isolated machines, not live network cabinets.
	std::function<void(uint64_t, m1comm &)> replay_link_override;
	std::function<void(uint64_t, const m1comm &)> replay_link_observer;
	std::function<std::optional<uint8_t>(uint64_t, int)> replay_sound_reply;
	std::function<void(uint64_t, int, uint8_t)> replay_sound_observer;
	std::map<const void *, std::function<void(uint64_t, int, uint8_t)>> replay_sound_command_observers;
	void enable_link(m1comm::exchange transfer, bool external_clock = false, bool single_racer = false)
	{
		m_comm = std::make_unique<m1comm>(std::move(transfer));
		m_comm_external_clock = external_clock;
		m_comm_single_racer = single_racer;
	}
	m1comm *link() { return m_comm.get(); }
	bool link_single_racer() const { return m_comm && m_comm_single_racer; }
	void observe(model1 *source) { if (m_gameplay.observe) m_gameplay.observe(source); }
	void disable_link() { observe(nullptr); m_comm.reset(); m_comm_external_clock = m_comm_single_racer = false; }
	const bitmap_rgb32 &frame() const { return m_bitmap; }
	// Runs the TGP from its own program (315-5724.bin) instead of MAME 0.210's simulation.
	bool use_tgp_program(const std::vector<uint8_t> &rom);
	bool tgp_is_lle() const { return bool(m_lle); }
	bool tgp_has_hle() const { return bool(m_tgp_hle_reset); }
	uint64_t tgp_cycles_executed() const;
	struct tgp_diagnostics {
		uint64_t input_written = 0, input_read = 0, output_written = 0, output_read = 0;
		uint64_t input_waits = 0, output_waits = 0, sync_limits = 0;
		size_t input_pending = 0, output_pending = 0, input_peak = 0, output_peak = 0;
		uint16_t pc = 0;
		bool waiting = false;
	};
	tgp_diagnostics tgp_status() const;
	// Renders the 3D at `scale` times the arcade's 496x384 (1 = the arcade picture, exact).
	void set_render_scale(int scale);
	// Widescreen: `aspect` is the picture's width/height (4/3 = the arcade's). The 3D view and the
	// sky widen; 2D text stays in the middle 4:3 unless the game anchors its HUD to the edges.
	void set_aspect(float aspect);
	float aspect() const { return m_aspect; }
	// Override the HUD's centered safe width as an aspect ratio; zero uses the picture's default.
	bool set_hud_safe_aspect(float aspect);
	// extra arcade pixels each side of the current picture (0: drawn 4:3)
	int wide_ext() const { return m_wide_frame ? m_ext : 0; }
	int render_scale() const { return m_scale; }
	int frame_w() const { return m_bitmap.width(); }
	int frame_h() const { return m_bitmap.height(); }
	v60_device &cpu() { return m_maincpu; }
	bool set_analog_input(int channel, uint8_t value);
	bool has_analog_input(int channel) const;
	// Battery-backed RAM (0x400000-0x40ffff) and the I/O board's EEPROM (the real board's 93C46,
	// or the stand-in's image in the dual-port RAM at 0x100-0x17f).
	std::vector<uint8_t> &nvram() { return m_ram_a; }
	std::vector<uint8_t> &work_ram() { return m_ram_b; }   // 500000-53ffff
	uint16_t tile_word(uint32_t o) const { return m_tiles.tile_r(o); }   // 700000 + 2*o
	// For the games' own code (src/games): their ROM patches, tiles, characters, colours, state
	std::vector<uint8_t> &program_rom();
	const std::vector<uint8_t> &polygon_rom() const { return rom_regions().polygons; }
	const std::vector<uint8_t> &coprocessor_data_rom() const { return rom_regions().copro_data; }
	const float *render_matrix() const { return m_view->translation; }
	std::array<float, 2> render_zoom() const { return {m_view->zoomx, m_view->zoomy}; }
	bool redrawing() const { return m_redrawing; }
	bool replaying() const { return m_replaying; }
	const float *polygon_data(bool ram) const { return ram ? reinterpret_cast<const float *>(m_poly_ram.get()) : reinterpret_cast<const float *>(m_poly_rom); }
	uint16_t texture_word(uint32_t i) const { return m_tgp_ram[i]; }
	void tile_write(uint32_t o, uint16_t v) { m_tiles.tile_w(o, v, 0xffff); }
	uint16_t char_word(uint32_t o) const { return m_tiles.char_r(o); }
	void char_write(uint32_t o, uint16_t v) { m_tiles.char_w(o, v, 0xffff); }
	uint16_t palette_word(uint32_t i) const { return m_paletteram16[i]; }
	void palette_write(uint32_t i, uint16_t v) { model1_paletteram_w(i, v, 0xffff); }
	const std::shared_ptr<game::gameplay_state> &game_state() const { return m_gameplay.state; }
	uint32_t cheats() const { return m_gameplay.state ? m_gameplay.state->cheats : 0; }
	bool set_cheats(uint32_t flags) {
		if ((flags & ~m_gameplay.supported_cheats) || (!m_gameplay.state && flags)) return false;
		if (m_gameplay.state) m_gameplay.state->cheats = flags;
		return true;
	}
	// Screen art for a screen the game names (game::gameplay_callbacks::screen_hashes)
	bool load_screen(const std::string &name, std::vector<uint32_t> xrgb, int w, int h);
	uint16_t peek16(uint32_t a) { return bus_read16(a); }               // the V60's view (ROM, RAM)
	uint32_t bank_base() const { return m_bank_base; }                   // ROM offset of 100000-1fffff
	// Tile map entries (w x h) drawn with the current tiles and palette, for exporting artwork.
	void render_tiles(const uint16_t *e, int w, int h, uint32_t *out) { m_tiles.update(m_pens); m_tiles.render_entries(e, w, h, out); }
	// Tile map l (0-3) as a 512x512 picture in the current palette, for exporting the artwork.
	void tilemap_image(int l, std::vector<uint32_t> &out) { out.resize(512 * 512); m_tiles.update(m_pens); m_tiles.render_map(l, out.data()); }
	// Hi-res replacements for the stage skies (model1_sky.cpp), drawn above 1x. The names are
	// the background export's (stage_<name>.png); false for a name it doesn't know.
	std::vector<std::string> sky_names() const;
	bool load_sky(const std::string &name, std::vector<uint32_t> xrgb, int w, int h);
	// The stages' own skies above 1x: softened and smoothly enlarged, or the original pixels.
	void set_sky_filter(bool smooth);
	struct free_cam_pose
	{
		float position[3] = {};
		float yaw = 0, pitch = 0;
	};
	void set_free_cam(bool on);
	bool free_cam() const { return m_free_cam; }
	void free_cam_reset();
	void free_cam_move(float forward, float right, float up, float yaw, float pitch);
	void set_free_cam_pose(const free_cam_pose &pose);
	struct replay_camera
	{
		free_cam_pose pose;
		int view = 0;
		bool cockpit = false;
		uint32_t owner = 0;
		bool native_view = false;
	};
	bool set_replay_camera(std::optional<replay_camera> camera);
	void set_replay_overlay_visible(bool visible) { m_replay_overlay_visible = visible; }
	bool replay_overlay_visible() const { return m_replay_overlay_visible; }
	bool replay_recorded_hud_visible() const;
	const std::optional<replay_camera> &replay_camera_override() const { return m_replay_camera; }
	bool replay_camera_available() const { return m_replay_camera_available.load(std::memory_order_relaxed); }
	std::vector<uint32_t> replay_camera_targets() const;
	const game::replay_camera_rig *replay_camera_rig(uint32_t owner) const;
	bool replay_camera_available_at(double now);
	bool replay_scene_ready() const;
	void set_rear_view(bool on) { m_rear_view = on; }
	bool rear_view() const { return m_rear_view && !m_free_cam; }
	// Antialiasing's Low: the 3D's edges smoothed after it's drawn (edge_aa.cpp), at the render
	// scale, for about a tenth of the cost of drawing 4 times the pixels
	void set_edge_aa(bool on) { if (m_edge_aa != on) { m_edge_aa = on; recheck_gpu3d(); } }
	void set_gpu_edge(bool on) { m_gpu_edge = on; }
	bool m_gpu_edge = false;
	bool edge_aa() const { return m_edge_aa; }
	uint32_t backdrop_hash() const;
	int sky_identity();                 // the stage sky in the map (-1: none known), see model1_sky.cpp

	// The boot is over (the game has sent its first camera: the attract has started). Always, for a
	// game with no camera RAM.
	bool past_boot() const;
	// Work RAM survives a reset: the last camera forgotten, so past_boot waits for the new boot's.
	void forget_camera() { if (m_profile->camera_ram) std::fill_n(&m_ram_b[*m_profile->camera_ram], 4, 0); }
	// Frames run without drawing them (the display lists' uploads still happen, as MAME's skip).
	void set_drawing(bool on) { m_draw = on; }
	bool drawing() const { return m_draw; }
	void set_attract_menu_open(bool open) { m_attract_menu_open = open; }
	// Draws the picture last shown again, at the current settings (a change of scale, shape or
	// filter while paused or in the menu): the same moment, from what it was drawn from, even when
	// frames have run since without a new picture shown (a held scene change or camera cut). The
	// emulation doesn't move.
	void redraw();
	// Smooth motion (model1_interp.cpp): frames are kept instead of drawn, and render_smooth draws
	// the moment `now` (frame number and fraction), blending the last two game frames. `shown`:
	// the picture goes on screen (false: drawn only to look at, as for a held scene change).
	// smooth_cut forgets the older one (after a held scene change).
	void set_smooth(bool on);
	bool smooth() const { return m_smooth; }
	bool render_smooth(double now, bool shown = true);   // false: nothing new drawn (the picture before a cut stays)
	void smooth_cut();
	// frame() holds a picture that wasn't shown (a held scene change, or a picture put together by
	// the GPU): redraw() puts back the one that was, before a still (paused, the menu) shows frame().
	bool frame_unshown() const { return m_unshown; }
	std::optional<double> shown_time() const { return m_shown ? std::optional<double>{m_shown_now} : std::nullopt; }
	bool frame_in_parts() const { return m_unshown && m_frame_parts; }   // frame() holds only the 3D of a picture in parts

	// The picture in parts, for the GPU to put together (model1_gpu.cpp): render_smooth's picture for
	// the same moment, with the 2D left at the arcade's resolution (uploaded once a game frame, when
	// it changed) and enlarged by the GPU, and only the 3D at the render scale. The parts are
	// images (KEY: nothing there) and ops, drawn in order onto a frame_w x frame_h target:
	// a fill (tex < 0), or an image's source rectangle (texels) to a destination one (pixels),
	// nearest texel, KEY left out (TEX_SKY: copied whole), columns outside [clip_x0, clip_x1) left.
	// Every op is a copy of whole texels (a scale by the render scale, or 1:1) except the widescreen
	// stretch of a 4:3 backdrop, whose texel boundaries the GPU works out in float as the CPU does.
	static constexpr uint32_t KEY = 0xff000000;     // transparent; tile edges may carry fractional inverse alpha
	// a shadow over KEY (| half its colour): blended with the 2D beneath when the 3D is done, as
	// the CPU blends it with what's drawn (parts_below), if no polygon has covered it by then
	static constexpr uint32_t SHADOW_KEY = 0xfd000000;
	static constexpr int PAD = 32;                  // arcade pixels round a moved backdrop's image
	enum { TEX_L6, TEX_L4, TEX_L6M, TEX_L4M, TEX_MID, TEX_TOP, TEX_SKY, TEX_3D, TEX_SIDES, TEX_OVERLAY, TEX_COUNT };
	struct gpu_image { const uint32_t *px = nullptr; int w = 0, h = 0; size_t stride = 0; uint64_t gen = 0; };
	struct gpu_op { int tex = -1; float sx = 0, sy = 0, sw = 0, sh = 0, dx = 0, dy = 0, dw = 0, dh = 0; int clip_x0 = 0, clip_x1 = 1 << 30; uint32_t colour = 0; };
	struct gpu_parts {
		gpu_image img[TEX_COUNT];
		std::vector<gpu_op> ops;
		struct rect { int x0, y0, x1, y1; };       // [x0, x1) x [y0, y1)
		std::vector<rect> d3_changed;               // what changed in TEX_3D (the rest stays as it was)
		bool d3_all = false;                        // all of it
		int d3_target = -1;                         // the 3D drawn by the GPU into the host's target texture
		bool d3_edge = false;
		                                            // this many (gpu3d::draw_target), not into TEX_3D's image
	};
	// 1: drawn in parts; 2: drawn whole into frame() instead (a 4:3 screen's painted sides; the
	// host leaves antialiasing to the CPU on its own); 0: nothing new (a cut's hold: the picture
	// shown stays).
	// shown false: a picture only looked at (scene_sync's, during a hold), as render_smooth's
	int render_parts(double now, gpu_parts &p, bool shown = true);
	bool frame_blank() const;
	// A sky being scaled that's done but not yet in use (sky_ready takes it a few frames after it
	// started): the host can upload it ahead, a part a refresh, so taking it costs nothing then.
	bool sky_pending(gpu_image &im) const;
	const gpu_parts *m_last_parts = nullptr;         // what frame() holds the 3D of, when in parts
	// the host puts pictures together from parts: a frame with no 3D is drawn in parts too
	void set_parts_mode(bool on) { m_parts_mode = on; }
	// Called once, mid-picture (a picture in parts, drawn by render_parts), as soon as what's left
	// of the picture no longer reads the game's state: the host starts the next game frame there,
	// beside the rest of the picture. Cleared when called; the host clears it if not.
	std::function<void()> machine_free;
	// While set, a frame with no 3D isn't drawn as it ends (on the game's thread, beside a picture):
	// finish_capture draws it afterwards, on the picture's thread.
	void set_defer_capture(bool on) { m_defer_capture = on; }
	void finish_capture();
	// Opt in to capturing non-interpolated frames in parts at the end of the board tick.
	void set_arcade_parts_mode(bool on) { m_arcade_parts_mode = on; }
	const gpu_parts *arcade_parts() const { return m_frame_parts ? m_last_parts : nullptr; }
	// Non-interpolated frames the host won't show aren't drawn: the list's uploads are then made at
	// the next vblank (tgp_scan), as smooth motion's are. In this mode frame_quads() counts the
	// list's objects on every frame, drawn or not, as smooth motion's does (scene_sync compares them).
	void set_arcade_skip_mode(bool on) { m_arcade_skip_mode = on; }
	void set_arcade_draw_next(bool on) { m_arcade_draw_next = on; }
	// the host has the game stopped (paused, the menu): no frames run until it goes on
	void set_stopped(bool on) { m_stopped = on; }
	// testing (M1_TRACE): the last smooth picture's blend, and the two lists' frames it was between
	void smooth_state(float &alpha, int &older, int &newer, float *place = nullptr) const;
	float m_last_alpha = 1;
	float m_pic_place[3] = { 0, 0, 0 };                // testing: the 3D's mean place in the picture last drawn (the trace)
	bool m_stopped = false;
	bool m_parts_mode = false;
	bool m_arcade_parts_mode = false;
	bool m_arcade_skip_mode = false, m_arcade_draw_next = true;
	gpu_parts m_own_parts;
	// The parts put together on the CPU, pixel by pixel, as the GPU must (for checking a renderer):
	// out is w x h, 0x00rrggbb. `upto`: stop at the first op with that image (-1: all of them).
	static void compose_cpu(const gpu_parts &p, int w, int h, std::vector<uint32_t> &out);
	static uint32_t compose_pixel(const gpu_parts &p, int x, int y, int upto = -1);
	// Tile pixels use inverse alpha: 0 is opaque, 255 transparent (KEY).
	static uint32_t blend_layer_pixel(uint32_t source, uint32_t destination)
	{
		const uint32_t transparency = source >> 24;
		if (!transparency) return source;
		if (transparency == 255) return destination;
		if (destination == KEY) return source;
		const uint32_t foreground = (255 - transparency) * 255;
		const uint32_t background = (255 - (destination >> 24)) * transparency;
		const uint32_t opacity = foreground + background;
		uint32_t out = (255 - (opacity + 127) / 255) << 24;
		for (int shift : { 0, 8, 16 })
			out |= ((((source >> shift) & 255) * foreground + ((destination >> shift) & 255) * background + opacity / 2) / opacity) << shift;
		return out;
	}

	// Polygons drawn in the last frame, and the camera the game last sent (0 between scenes).
	int frame_quads() const { return m_last_quads; }
	uint32_t camera() const
	{
		if (!m_profile->camera_ram) return 0;
		const uint8_t *p = &m_ram_b[*m_profile->camera_ram];
		return p[0] | p[1] << 8 | p[2] << 16 | uint32_t(p[3]) << 24;
	}
	// the profile's test_menu_mode in its TEST MENU (VF: 3), but also for a moment in attract
	uint8_t game_mode() const
	{
		if (!m_profile->mode_ram) return 0;
		const uint32_t a = *m_profile->mode_ram;
		return a >= 0x500000 ? m_ram_b[a - 0x500000] : m_ram_a[a - 0x400000];
	}
	bool in_test_menu_mode() const { return m_profile->mode_ram && game_mode() == m_profile->test_menu_mode; }
	// Raw board EEPROM image for persistence; words are available only on the real I/O board.
	uint8_t *eeprom() { return m_ioboard ? reinterpret_cast<uint8_t *>(m_ioboard->eeprom) :
		m_ioboard2 ? reinterpret_cast<uint8_t *>(m_ioboard2->eeprom) : &m_dpram[0x100]; }
	uint16_t *eeprom_words() { return m_ioboard ? m_ioboard->eeprom : m_ioboard2 ? m_ioboard2->eeprom : nullptr; }
	static constexpr size_t EEPROM_SIZE = 0x80;
	bool real_ioboard() const { return bool(m_ioboard) || bool(m_ioboard2); }
	uint64_t advanced_ioboard_cycles() const { return m_ioboard2 ? m_ioboard2->cycles_executed() : 0; }
	uint8_t io_board_byte(size_t index) const { return index < sizeof(m_dpram) ? m_dpram[index] : 0xff; }
	const std::vector<uint8_t> &maincpu_rom() const {
		return m_shared_rom && !m_private_program ? m_shared_rom->maincpu : m_regions.maincpu;
	}
	uint64_t frame_number() const { return m_frame; }

	// Hooks for tracing and the recompiler
	std::function<void(uint32_t pc)> on_instruction;
	// Runs the main CPU for a slice of cycles; the interpreter unless the recompiled code is attached.
	std::function<void(int cycles)> run_cpu;
	// Called after each scanline (lockstep checks).
	std::function<void(int line)> on_line;

	// Dual-port RAM shared with the I/O board (inputs, coin, EEPROM), offsets as the V60 sees them.
	uint8_t m_dpram[0x800]{};
	// Active-low Model 1 I/O input registers: [0] system/coin inputs, [1] P1, [2] P2.
	uint8_t m_inputs[3] = { 0xff, 0xff, 0xff };
	std::array<uint8_t, 8> m_analog_inputs{};
	uint8_t m_lamps = 0;
	// Sound: the board runs alongside when enabled; its output (stereo, m1audio::OUT_RATE)
	// collects here until the host takes it.
	void enable_sound();
	std::unique_ptr<m1audio> make_sound_board();
	void set_volumes(float music, float effects);   // music / effects and voices, 1 = as the cabinet
	m1audio *audio() { return m_audio.get(); }
	std::vector<int16_t> m_audio_out;
	void set_effects_recording(bool on) { m_effects_recording = on; m_audio_effects_out.clear(); }
	std::vector<int16_t> m_audio_effects_out;

	struct spoint_t
	{
		int32_t x = 0, y = 0;
	};

	struct point_t
	{
		float x = 0, y = 0, z = 0;
		float xx = 0, yy = 0;
		spoint_t s;
		float fx = 0, fy = 0;   // s before truncation, for the crack-free filler above 1x
		bool passes_eye = false;      // (smooth motion, separate parts) crosses the eye's plane near the eye between the lists blended
		float eye_move = 0;           // (the same) how far it moves between those lists
	};

	class quad_t
	{
	public:
		quad_t() { }
		quad_t(int ccol, float cz, point_t* p0, point_t* p1, point_t* p2, point_t* p3)
			: p{ p0, p1, p2, p3 }
			, z(cz)
			, col(ccol)
		{
		}

		int compare(const quad_t* other) const;

		point_t *p[4] = { nullptr, nullptr, nullptr, nullptr };
		float z = 0;
		int col = 0;
		uint32_t obj = 0;      // the model it came from (its polygon data's address)
		bool foreground = false;
		uint16_t occlusion_group = 0;
		uint32_t rt_source = UINT32_MAX;
		bool rt_shadow = true;
		float rt_shadow_support_bias = 0;
		uint32_t rt_reflection = 0;
		glm::vec3 rt_reflection_normal{};
	};

	// v60_bus
	uint8_t read8(uint32_t a) override;
	void write8(uint32_t a, uint8_t v) override;
	uint16_t read16(uint32_t a) override;
	void write16(uint32_t a, uint16_t v) override;
	uint32_t read32(uint32_t a) override;
	void write32(uint32_t a, uint32_t v) override;
	uint8_t io_read8(uint32_t a) override { return uint8_t(io_read16(a & ~1) >> ((a & 1) * 8)); }
	void io_write8(uint32_t a, uint8_t v) override { io_write16(a & ~1, v); }
	uint16_t io_read16(uint32_t a) override;
	void io_write16(uint32_t a, uint16_t v) override;
	uint32_t io_read32(uint32_t a) override { return io_read16(a) | (uint32_t(io_read16(a + 2)) << 16); }
	void io_write32(uint32_t a, uint32_t v) override { io_write16(a, v); io_write16(a + 2, v >> 16); }

private:
	std::unique_ptr<m1comm> m_comm;
	bool m_comm_external_clock = false;
	bool m_comm_single_racer = false;
	int m_scanline = 0;
#if defined(__ANDROID__) && defined(M1_ALWAYS_FRAME_TIMINGS)
	struct simulation_sample {
		int64_t v60 = 0, tgp = 0, io = 0, audio = 0;
		int tgp_calls = 0;
		bool valid = true;
		int64_t now();
	};
	simulation_sample *m_simulation_sample = nullptr;
#endif
	std::array<uint8_t, 3> m_frame_inputs{};
	regions m_regions;
	std::shared_ptr<const regions> m_shared_rom;
	bool m_private_program = false;
	model1(regions &&r, std::shared_ptr<const regions> shared);
	static regions shared_metadata(const std::shared_ptr<const regions> &shared);
	const regions &rom_regions() const { return m_shared_rom ? *m_shared_rom : m_regions; }
	std::function<void()> m_tgp_hle_reset;
	game::gameplay_callbacks m_gameplay;
	const game::video_traits *m_video = nullptr;   // the game's data the video code works from
	const game::profile *m_profile = nullptr;      // (its RAM layout)
	v60_device m_maincpu;
	segas24_tile m_tiles;
	bitmap_rgb32 m_bitmap;
	bool m_free_cam = false;
	bool m_rear_view = false;
	std::array<float, 3> m_rear_view_origin{};
	glm::vec3 m_rear_view_up{0, 1, 0};
	std::optional<uint32_t> m_list_rear_target[2];
	std::optional<uint32_t> m_list_replay_camera_target[2];
	std::optional<replay_camera> m_replay_camera;
	bool m_replay_camera_active = false;
	// Host notices must not read the render worker's interpolation flags.
	std::atomic<bool> m_replay_camera_available{false};
	std::array<float, 12> m_replay_camera_matrix{};
	std::array<float, 2> m_replay_camera_sky_shift{};
	std::optional<std::array<float, 2>> m_replay_camera_sky_scroll;
	std::optional<std::array<float, 2>> m_replay_camera_zoom;
	std::optional<game::render_object> m_replay_camera_missing_model;
	free_cam_pose m_free_cam_pose;
	std::array<float, 12> m_free_cam_matrix = { 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0 };
	int m_scale = 1;
	int m_ext = 0;                   // extra arcade pixels each side in widescreen
	bool m_wide_frame = true;        // the scene uses the extra width; else it stays 4:3
	bool m_camera_wide = true;       // last camera selected a wide scene (before screen art overrides it)
	struct slot {
		float mat[12] = { 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0 };
		std::vector<uint32_t> polys;
		std::vector<game::render_object> extra;
		std::vector<game::render_object> objects;
		std::optional<game::record_visibility> visibility;
		bool retained = false;
		float light[3] = { 0, 0, 0 };                // the list's light vector (command 0xa) where this slot is
		bool has_light = false;
		bool above_hud = false;
		bool screen_space = false;                  // HUD viewport, independent of the world camera
		bool rear_view_pivot = false;
		bool replay_camera_target = false;
		uint32_t owner = 0;                          // (video_traits::records) 0: not known, 1: the still world, else its record
		bool camera_follow = true;                   // (video_traits::records) eligible for the filtered camera turn
	};
	using projection_view = std::array<uint32_t, 8>; // viewport and screen-space projection translation
	struct view_zoom {
		std::array<float, 2> value{};
		bool uniform = true;
	};
	struct logic_frame {
		std::vector<uint16_t> list;                  // the display list as the game left it
		uint64_t hash = 0;
		int frame = 0;
		uint16_t hscr = 0, vscr = 0;                 // the sky map's scroll
		std::vector<struct slot> slots;              // matrix commands and the objects drawn with each
		std::map<projection_view, view_zoom> zooms;
		std::vector<game::record_visibility> visibility;
		int objects = 0;
		bool above_hud = false;
		double move = -1, carried = 0;
		bool still = false;
		std::array<float, 12> camera{};              // (video_traits::records) the camera as the list was written
		std::vector<game::replay_camera_rig> replay_camera_rigs;
		std::vector<uint8_t> replay_camera_inputs;
		bool has_camera = false;
		// (records) the camera's turn smoothed (blend_by_records): its rotation (a quaternion, w x y
		// z) and turn a list (a rotation vector); 0: none, 1: from the camera as it is, 2: filtered
		std::array<float, 4> turn{};
		std::array<float, 3> turn_rate{};
		int turn_age = 0;
		int turn_hold = 0;                           // lists left following the camera's own turn (a swing back)
		std::array<float, 3> turn_step{};            // the camera's own turn from the list before
		struct record_way {                          // (records) a car's way from the eye, as drawn and as turned
			uint32_t owner = 0;
			glm::vec3 raw[2]{}, steered[2]{};        // the last two lists'
			int seen = 0;
			float raw_err = 0, steered_err = 0;      // how unevenly it moves, each way
			float weight = 0;                        // 1: left as drawn
		};
		std::vector<record_way> follows;
	};
	logic_frame m_logic[2];                         // the game frame before, and the last
	logic_frame m_logic_prev;                       // and the one before those (a cut's older view goes on from it)
	struct replay_decode_cache;
	std::shared_ptr<replay_decode_cache> m_replay_decode_cache;
	bool m_replay_extra = false;                    // the older list drawn carried on past its frame (m_blend from the one before)
	bool m_extra_crossed = false;                   // that picture carried the eye through a face (push_object)
	bool m_probing = false;                         // a walk of the list for m_extra_crossed alone: nothing drawn
	bool m_replay_camera_probe = false;
	bool m_smooth = false, m_replaying = false;
	float m_alpha = 1;
	float m_object_fade = 1;                        // the extra object being drawn's render_object::fade
	int m_smooth_stats[3] = {};                     // per picture: unmatched, jumped, blended objects
	std::vector<std::array<float, 12>> m_blend;     // per slot of the newer list, the blended matrix
	std::vector<uint8_t> m_blend_ok;
	std::map<projection_view, std::array<float, 2>> m_blend_zooms;
	void smooth_zoom(const projection_view &view, float &x, float &y) const;
	// per slot of the newer list, what each polygon's shade is blended from: the older and newer
	// frames' matrices and the older frame's light (the newer's is the list's own as it's drawn)
	std::vector<std::array<float, 12>> m_blend_from, m_blend_to;
	std::vector<std::array<float, 4>> m_blend_light;   // x, y, z, and 1 when known
	// per slot of the newer list, its keyed extras' pairs in the older list's paired slot (-1: none)
	std::vector<std::vector<int>> m_extra_pair;
	std::vector<const std::vector<game::render_object> *> m_extra_from;
	// keyed extras with no pair whose car the game drew in the older list: their older transform
	// from that part, by (slot << 32 | extra)
	std::unordered_map<uint64_t, std::array<float, 12>> m_extra_switched;
	double m_extra_alpha = 1;
	// while an object is drawn blended: its shades too (push_object)
	const float *m_shade_from = nullptr, *m_shade_to = nullptr, *m_shade_light = nullptr;
	int m_replay_slot = -1;                          // the slot being drawn while replaying
	double m_draw_time = 0;                          // the moment being drawn, in frames
	bool m_shown = false;                            // a smooth picture has been shown: its moment, the frame drawn in
	double m_shown_now = 0;
	uint64_t m_shown_frame = ~0ull;
	bool m_unshown = false;                          // m_bitmap holds a picture that wasn't shown
	bool m_frame_parts = false;                      // ... drawn in parts (only its 3D)
	bool m_redrawing = false;                        // redraw(): drawing the shown picture again
	void keep_still();
	void swap_still();
	static constexpr int SKY_HIST = 16;
	static constexpr double MAX_SKY_STEP = 160;     // the most smooth motion moves the sky between frames
	// the sky's scroll each frame, as the tile chip has it (h, v) and with the fractions the game
	// dropped (hx, vy: h & 0x1ff and v & 0x3ff plus those); nx, ny: the next frame's, worked out as
	// this one ends (next_h/next_v: when that axis could be)
	struct sky_sample {
		int frame = -1;
		uint16_t h = 0, v = 0;
		float hx = 0, vy = 0, nx = 0, ny = 0;
		bool next_h = false, next_v = false;
		int lands_h = 0, lands_v = 0;
		std::array<float, 4> replay_h{}, replay_next_h{};
		bool replay_sky = false;
	};
	sky_sample m_sky_hist[SKY_HIST];
	// Per-line scroll history for the registered tile slides.
	struct tile_slide_scroll_sample { uint64_t frame = ~0ull; uint8_t mode = 0; std::array<uint16_t, SCREEN_H> rows{}; };
	tile_slide_scroll_sample m_tile_slide_hist[SKY_HIST];
	struct sky_scroll { uint16_t h = 0, v = 0; float hx = 0, vy = 0; };
	sky_scroll sky_scroll_from_ram(bool between) const;   // what the game's routine writes, from what it reads
	void sky_settled(int &h, int &v) const;              // where the sky lands for the camera in RAM now
	bool sky_reaches(const sky_sample &s) const;
	bool tile_slide_scroll(int row, uint8_t mode, double now, float &scroll) const;
	void smooth_screen_update(double now);
	float m_sky_frac_h = 0, m_sky_frac_v = 0;        // the fractions of the scroll last written
	bool m_sky_read_h = false, m_sky_read_v = false; // and whether those writes were the routine's
	bool m_sky_between = false;                      // the frame between two of the game's
	uint64_t m_sky_written = ~0ull;                  // the frame they were written in
	void sky_scroll_written(uint32_t a);
	struct tile_slide_sample {
		int frame = 0;
		uint16_t hscr = 0, vscr = 0, ctrl = 0;
		uint8_t mode = 0;
		std::array<uint16_t, SCREEN_H> rows{};
	};
	using tile_slide_history = std::array<std::vector<tile_slide_sample>, 8>;
	tile_slide_history m_tile_slides;
	void record_tile_slides();
	bool smooth_tile_slide(int layer, std::array<float, SCREEN_H> &rows) const;
	void blend_slots(const logic_frame &a, const logic_frame &b, double alpha);
	void pair_extras(const logic_frame &a, const logic_frame &b, const std::vector<int> &pair);
	void smooth_turn(logic_frame &lf, const logic_frame &before);
	void follow_records(logic_frame &lf, const logic_frame &before);
	void blend_by_records(const logic_frame &a, const logic_frame &b, double alpha);
	int repair_by_camera(const logic_frame &a, const logic_frame &b, std::vector<int> &pair, const std::vector<char> &changed_run);
	bool m_camera_cut = false;    // (repair_by_camera: the camera's move between the two lists is a cut)
	static double list_move(const logic_frame &a, const logic_frame &b);
	int m_still_carried = -1;
	bool m_camera_sure = false;
	std::vector<float> m_cam_res;
	bool m_cam_carried = false;   // (SWA: the slots on the camera's move are moved by it, from m_cam_older)
	std::vector<std::array<float, 12>> m_cam_older;      // (SWA, pair -3 or following the camera) a slot's older matrix, as the camera's move puts it
	std::vector<char> m_ship;                            // (SWA) a slot paired as a ship, moving by itself: it may move 80% of its depth in a list
	struct cam_move { int from = -1, to = -1; double d[3] = {}; double turn = 0, ratio = 0; bool fit = false; double R[3][3] = {}, T[3] = {}; std::vector<float> res; };
	cam_move m_cam_move[16];
	int m_cam_move_next = 0;
	void index_objects(logic_frame &lf);
	void retain_culled_records(logic_frame &frame, const logic_frame &previous);
	void record_frame(bool capture_empty = true);
	template <typename Archive> void archive_render_scene(Archive &archive);
	struct replay_fields_schema;
	std::string encode_replay_fields(std::vector<uint8_t> &bytes, std::vector<size_t> *sections = nullptr);
	std::string decode_replay_fields(std::span<const uint8_t> bytes);
	void draw_capture();
	bool smooth_matrix(uint32_t poly_adr, float *out);
	void smooth_extra(size_t n, const std::array<float, 12> &local, float *out) const;
	void smooth_sky_shift(float &dx, float &dy, int replay_view = -1) const;
	// That shift in output pixels at scale s, rounded as the game rounds its scroll (the fraction
	// of the scroll dropped): at a frame's own moment, the game's own placing.
	static int sky_shift_x(float dx, int s) { return int(std::ceil(dx * s - 1e-3f)); }
	static int sky_shift_y(float dy, int s) { return int(std::floor(dy * s + 1e-3f)); }
	struct sky_art {
		std::string name;
		int rows = 0;                                // tile rows (8 pixels each)
		std::vector<uint16_t> entries;               // 256 x rows map entries, as the ROM has them
		std::unordered_map<uint64_t, int> unique;    // column hash -> column, for columns seen once
		std::vector<uint32_t> px;                    // the picture: a replacement, or built from the record
		int w = 0, h = 0;
		bool original = true;                        // no replacement: the game's own, built with its palette
		std::vector<int> lines;                      // palette lines the record uses
		std::vector<uint32_t> codes;                 // and tiles
		int period = 256;                            // columns before the panorama repeats
		uint64_t pen_sig = 0, pending_sig = 0;       // the palette it was built with; a new one, settling
		int pending_count = 0;
	};
	std::vector<sky_art> m_skies;
	struct screen_art { std::string name; std::vector<uint32_t> px; int w = 0, h = 0; };
	std::vector<screen_art> m_screens;
	const screen_art *m_screen_now = nullptr;
	void draw_screen_sides(bitmap_rgb32 &bitmap);
	bool extend_backdrops() const
	{
		return m_ext && !m_wide_frame && !m_screen_now &&
			(!m_gameplay.extend_backdrops || m_gameplay.extend_backdrops());
	}
	std::vector<uint32_t> m_tile_coord;             // where each m_tile_tmp pixel came from
	sky_art *m_sky_now = nullptr, *m_sky_last = nullptr;
	bool m_sky_smooth = false;
	bool sky_filter() const { return m_sky_smooth && (!(m_video && m_video->sky_replay_only) || m_scale > 1); }
	bool m_blend_cut = false, m_replay_older = false;   // smooth motion at a cut: the older list shown
	// The blended still world's camera turn (column-major), for replay cameras.
	std::optional<std::array<float, 9>> m_replay_world_turn;
	int m_cut_frame = -1;                              // the newest cut (its list's frame)
	bool m_sky_settling_now = false;                   // this picture is just after a cut, the sky still moving into place
	void init_skies();
	bool prepare_sky(sky_art &a);
	using rows_fn = std::function<void(int, const std::function<void(int, int)> &)>;
	static std::vector<uint32_t> soften(const std::vector<uint32_t> &px, int w, int h, const rows_fn &rows);
	static void scale_sky_px(const sky_art &a, int s, bool smooth, std::vector<uint32_t> &out, const rows_fn &rows);
	bool sky_ready(const sky_art &a);
	uint64_t m_sky_job_gen = 0;
	std::vector<uint32_t> m_sky_job_px;             // (before the job: it goes after it, waited for)
	std::future<uint64_t> m_sky_job;                // a sky being scaled (sky_ready)
	const sky_art *m_sky_job_for = nullptr;
	int m_sky_job_s = 0;
	bool m_sky_job_smooth = false;
	uint64_t m_sky_job_version = 0, m_sky_job_frame = 0;
	int m_sky_base = 0, m_sky_last_tx0 = 0;         // panorama x of the picture's left edge
	std::vector<uint32_t> m_sky_scaled;             // the current sky at the render scale
	std::vector<int> m_col_src;                     // per output column, the arcade column (smooth sky)
	const sky_art *m_sky_scaled_for = nullptr;
	int m_sky_scaled_s = 0;
	uint32_t m_sky_top_colour = 0, m_sky_bottom_colour = 0;   // beyond the panorama's rows (draw_sky)
	const void *m_sky_edges_for = nullptr; const sky_art *m_sky_edges_art = nullptr; int m_sky_edges_s = 0;
	void find_sky();
	bool sky_agrees(const sky_art &a, int tx0, int base) const;
	void scale_sky(const sky_art &a);
	void draw_sky(bitmap_rgb32 &bitmap, float dx, float dy);   // dx, dy: smooth motion's shift
	bool m_draw = true;
	bool m_attract_menu_open = false;
	bool m_scene_recording = false;
	void capture_arcade_frame();
	void draw_arcade_frame();
	int list_objects();
	int m_frame_quads = 0, m_last_quads = 0;
	bool m_above_hud_seen = false;   // this frame's list has objects drawn over the HUD (VF has none)
	side_job m_layers_job;           // in parts, the 2D layers made while the 3D is walked (screen_update)
	uint64_t m_walk_ns = 0;          // the last picture's walk of the 3D below the HUD
	bool m_defer_capture = false, m_capture_pending = false;
	std::function<void()> m_picture_tail;   // render_smooth's own after the picture, run before machine_free
	uint64_t m_picture_frame = 0;    // the frame the picture is drawn in (m_frame moves on once machine_free runs)
	bool let_machine_go();
	float m_aspect = 4.0f / 3.0f;
	float m_hud_safe_aspect = 0;
	void resize_frame();
	bitmap_rgb32 m_tile_tmp;         // 2D layers at arcade resolution when rendering scaled
	// each layer at arcade resolution, kept for the game frame it was drawn for: smooth motion draws
	// several pictures a frame and the tiles only change with the frame. With each row's drawn span,
	// so the scaling skips what's empty (the HUD and text layers are mostly empty).
	// `sides`: the game filled the widescreen sides (gameplay layer_sides), so no curtain is carried out
	// `curtain`: rows covered edge to edge whose edge pixels are carried out across the sides (rows
	// repeating a pattern have it drawn into `px` instead); `coord`: where each pixel came from
	struct layer_cache { uint64_t frame = ~0ull; int flags = -1, ext = -1; bool wide = false; bitmap_rgb32 px; std::vector<int16_t> x0, x1; std::vector<uint8_t> curtain; std::vector<uint32_t> coord; uint64_t gen = 0; bool sides = false; double slide_time = -1; };
	void find_curtains(layer_cache &c, int layer, int flags) const;
	uint32_t curtain_pixel(const layer_cache &c, int y, int x) const;
	// A pattern band's stitch on one side: copies `q` columns apart, each row's cut `k` columns in
	struct curtain_stitch { int q = 0; std::vector<int16_t> k; };
	static curtain_stitch stitch_pattern(const uint8_t *pens, int rows, int p);
	mutable std::mutex m_stitch_lock;
	mutable std::unordered_map<uint64_t, curtain_stitch> m_stitches;   // by the band's pens
	// the sky layer as last drawn (once a game frame, as the others; its panorama placing every time)
	uint64_t m_l4_frame = ~0ull; int m_l4_ext = -1; bool m_l4_coords = false, m_l4_wide = false; uint64_t m_l4_gen = 0;
	// The GPU's parts (model1_gpu.cpp)
	gpu_parts *m_parts = nullptr;                    // being drawn in parts
	bool m_parts_whole = false;                     // this picture can't be: draw it whole
	bool m_overlay_separate = false;
	rectangle m_overlay_bounds{ 0, -1, 0, -1 };
	bitmap_rgb32 m_mid, m_top, m_l6m, m_l4m;         // 1x: the 2D under the 3D, over it; backdrops padded
	bitmap_rgb32 m_overlay;
	uint64_t m_overlay_gen = 0;
	// a backdrop stretched across a widescreen picture: its columns picked here, as draw_tiles picks
	// them, at the render width (a GPU's sampling at a texel's very edge isn't the CPU's floor)
	bitmap_rgb32 m_stretched[2];
	// a 4:3 screen's painted sides at the render scale (KEY between them), for the GPU: painted again
	// only when the picture, its fade (the gains) or the size changes
	bitmap_rgb32 m_sides;
	const void *m_sides_art = nullptr;
	float m_sides_gain[6] = {};
	uint64_t m_sides_gen = 0;
	uint64_t m_stretched_key[2] = { ~0ull, ~0ull }, m_stretched_gen[2] = { 0, 0 };
	const bitmap_rgb32 &stretched(int i, const bitmap_rgb32 &src, int y0, int rows, float sdx, bool moved, uint64_t src_gen);
	uint64_t m_mid_key = ~0ull, m_top_key = ~0ull, m_l6m_key = ~0ull, m_l4m_key = ~0ull;
	uint64_t m_mid_gen = 0, m_top_gen = 0, m_l6m_gen = 0, m_l4m_gen = 0, m_sky_gen = 0, m_sky_gen_next = 0;
	// a layer image as last handed over, so its number changes only when its pixels do
	struct kept_image { const void *src = nullptr; uint64_t src_gen = ~0ull, gen = 0; std::vector<uint32_t> px; };
	kept_image m_kept[2];
	uint64_t kept_gen(kept_image &k, const bitmap_rgb32 &b, uint64_t src_gen);
	int m_d3_y0 = 0, m_d3_y1 = -1;                   // the rows the 3D may have drawn in, this picture
	bool m_edge_aa = false;
	std::vector<std::vector<std::pair<uint32_t, uint32_t>>> m_aa_changes;   // edge_aa: each band's blends (pixel, colour)
	static constexpr uint32_t UNDER_3D = 0x40000000;  // edge_aa, drawn whole: a pixel the 3D hasn't drawn (yet)
	void edge_smooth(bitmap_rgb32 &bitmap, bool parts);
	std::vector<std::pair<int16_t, int16_t>> m_span; // m_bitmap: KEY but [first, second) of each row
	bool m_bitmap_whole = true;                      // (or none of it is KEY: a picture drawn whole)
	void parts_layer(int layer, int flags, const bitmap_rgb32 &px, bool stretch, float sdx, float sdy);
	void parts_composite(bitmap_rgb32 &out, uint64_t &key, uint64_t &gen, std::initializer_list<int> layers);
	const bitmap_rgb32 &padded_middle(const bitmap_rgb32 &src, bitmap_rgb32 &out, uint64_t &key, uint64_t &gen, uint64_t src_gen);
	void parts_sky(const sky_art &a, int x_off, int y_base, int oy, bool stretch);
	void parts_begin(bitmap_rgb32 &bitmap);
	uint32_t parts_below(int x, int y) const;
	void parts_end(bitmap_rgb32 &bitmap);
	layer_cache m_layer_cache[8];
	struct layer_revision {
		uint64_t tiles = 0, palette = 0;
		uint8_t mode = 0;
		uint64_t sides = 0;
		bool operator==(const layer_revision &) const = default;
	};
	layer_revision m_layer_revision[8]{};
	uint64_t m_tile_palette_revision = 0;
	bool layer_needs_redraw(int layer, int flags, double slide_time, const layer_revision &revision) const;
	bool layer_layout_changed(int layer, int flags, double slide_time) const;
	layer_revision current_layer_revision(int layer) const;
	bool m_tile_slide_interpolating = false;
	int m_tile_slide_layer = -1;
	std::array<float, SCREEN_H> m_tile_slide_residual{};
	layer_cache &cached_layer(int layer, int flags);
	void prepare_layers();
	bool m_layers_together = false;               // prepare_layers: drawing several at once
	uint64_t m_tiles_updated = ~0ull;   // the game frame the tile graphics were last decoded for
	bool hud_edge_pinning_active() const;
	struct hud_move { int x, offset; bool clear; };
	struct hud_plan {
		std::array<size_t, (SCREEN_W / 8) * (SCREEN_H / 8)> cells{};
		std::array<std::vector<hud_move>, SCREEN_H / 8> moves;
	};
	size_t hud_cell(const bitmap_rgb32 &pixels, int cx, int cy, int map_row, int scroll) const;
	void pin_hud_tiles(bitmap_rgb32 &pixels, int layer, hud_plan *plan = nullptr) const;
#if defined(__ANDROID__) || defined(__APPLE__)
	bitmap_rgb32 m_hud_band_scratch;
	hud_plan m_hud_plan;
	bool rebuild_hud_bands(layer_cache &c, uint64_t bands);
#endif
	float screen_edge_offset(float left, float right) const;
	int hud_edge_extent() const;
	float hud_edge_offset(float left, float right) const;
	float hud_view_offset(float x, float y, bool viewport = false) const;
	void pin_hud_point(point_t *point, float offset) const;
	std::vector<size_t> direct_groups(point_t *points, quad_t *quads) const;
	void pin_hud_direct(point_t *points, quad_t *quads);
	void widen_direct(point_t *points, quad_t *quads);
	void draw_tiles(bitmap_rgb32 &bitmap, const rectangle &cliprect, int layer, int flags);
	// A replay's presentation-only tile artwork (gameplay replay_overlay) as a 1x layer image: KEY
	// where it has nothing, pinned to the edge as the HUD it stands in for. False: there is none.
	bool replay_overlay_image(bitmap_rgb32 &out, uint64_t &key, uint64_t &gen);
	bitmap_rgb32 m_replay_overlay;
	bool m_replay_overlay_visible = true;
	uint64_t m_replay_overlay_key = ~0ull, m_replay_overlay_gen = 0;
	bool stretch_backdrops() const { return !m_video || m_video->stretch_backdrops; }
	// A replay-only panorama in widescreen: play shows the 4:3 tile sky stretched across the width,
	// so the panorama is drawn with that same stretch (else pausing into a replay changed the clouds).
	bool sky_stretched() const { return m_video && m_video->sky_replay_only && m_ext && m_wide_frame && stretch_backdrops(); }
	bool repeat_tile_layer(int layer) const {
		return m_ext && m_wide_frame && m_gameplay.repeat_tile_layer && m_gameplay.repeat_tile_layer(layer);
	}
	bool extend_tile_row(int layer, int y) const {
		return !m_video || !(m_video->centered_scroll_layers & (1u << layer)) ||
			!(m_tiles.tile_r(0x5000 + (layer >> 1)) & 0x8000) ||
			y < m_video->centered_scroll_y0 || y >= m_video->centered_scroll_y1;
	}
	void clip_scrolling_sides(bitmap_rgb32 &pixels, int layer, int flags);
	static std::optional<uint32_t> backdrop_colour(const bitmap_rgb32 &pixels, int x0, int x1, uint32_t colour);
	void fill_backdrop_sides(bitmap_rgb32 &pixels, int layer = -1, int flags = 0);
	bitmap_rgb32 m_wrap_tmp;                 // fill_backdrop_sides: a layer drawn wrapping across the sides
public:
	bool s_moire_blend = false;
	int s_mark_y1 = 1 << 30, s_mark_y2 = -1;   // rows holding shading marks this frame (y1 > y2: none)
	bool s_hd_raster = false;       // crack-free polygon filling (render scale above 1)
	// Above 1x: which polygon painted each pixel (s_owner_base + its draw order + 1; s_owner_base
	// or less: none). Each pass draws above the last's numbers, so nothing is cleared.
	mutable std::vector<int32_t> s_owner;
	int32_t s_owner_base = 0;
	int s_depth_w = 0, s_last_count = 0;
	static thread_local int s_cur_quad;   // per thread: the polygons are drawn in row bands at once
	static thread_local bool s_cur_mshadow;   // the polygon being drawn is a moving model's shadow
	std::vector<uint8_t> s_qscenery;   // each polygon: whether it is part of
	// the game's scenery (the shadows' floor; game::video_traits::scenery_polys_end)
	bool scenery_model(uint32_t poly_adr) const { return (poly_adr & 0x7fffff) < m_video->scenery_polys_end; }
	// (the scenery's own see-through polygons keep the arcade's order: the floor covers them)
	bool model_shadow(const quad_t &q) const { return (q.col & 0x01000000) && !scenery_model(q.obj); }   // 0x01000000: MOIRE
	int s_depth_pass = 0;       // 1 while painting with the shadow test

	// ---- the 3D on the GPU (src/gpu/gpu3d.h; the host's Display > 3D renderer) ----
	// While on, each picture's polygons are recorded as draw_quads would draw them and drawn by the
	// GPU into the same bitmap at the end of the 3D (gpu3d_end); anything it can't (a wireframe
	// line, a vertex that isn't a number) or a GPU error: that picture drawn by the CPU from the
	// recording. Off: the CPU's way, untouched.
	void set_gpu3d(gpu3d *g) { m_gpu3d = g; }
	void set_gpu3d_on(bool on) { m_gpu3d_on = on; }
	void set_raytrace_shadows(bool on) { m_rt_shadows_setting = on; }
	bool rt_shadows_enabled() const;
	void set_raytrace_reflections(bool on) { m_rt_reflections_setting = on; }
	bool rt_reflections_enabled() const;
	void set_raytrace_reflections_half(bool half) { m_rt_reflections_half = half; }
	bool rt_reflections_half() const { return m_rt_reflections_half; }
	void set_raytrace_shadows_half(bool half) { m_rt_shadows_half = half; }
	bool rt_shadows_half() const { return m_rt_shadows_half; }
	// Copy presentation settings and the borrowed GPU backend, not simulation state or GPU targets.
	bool sync_replay_render_settings(const model1 &source);
	// The host's renderer is on the 3D's GPU device (SDL's "gpu" renderer): pictures put together in
	// parts have their 3D drawn straight into its textures (gpu_parts::d3_target), not into frame().
	void set_gpu3d_target(bool on) { m_g3_target = on; }
	bool gpu3d_target() const { return m_g3_target; }
	static constexpr int G3_TARGETS = 2;   // (one being drawn while the last is shown)
	bool gpu3d_on() const;
	struct gpu3d_stats {
		double ms = 0;          // the last picture's 3D drawing, wall time (CPU: the rasterizer's; GPU: recorded to drawn)
		double gpu_ms = 0;      // its GPU time
		double rec_ms = 0;      // its recording's (GPU)
		bool gpu = false;       // drawn by the GPU
		int polys = 0;
		uint64_t failed = 0, cpu_fallback = 0, checked = 0, differ = 0;   // errors; pictures the CPU drew instead; checks
		uint64_t pictures = 0;  // drawn by the GPU
		uint64_t handed = 0;    // of them, drawn straight into the host's texture (nothing waited for)
		uint64_t wrong = 0;     // of the errors, a game's picture checked and not the CPU's (last: bench3d's list by place)
	};
	gpu3d_stats m_g3;
	// Auto's measure (model1_video.cpp); differ: also the test picture drawn once more each way and
	// compared, its pixels that differ
	bool bench3d(int reps, double &cpu_ms, double &gpu_ms, long long *differ = nullptr);
	void recheck_gpu3d();
	int m_gpu3d_check = 0;     // tests (M1_GPU3D_CHECK=n): every n-th GPU picture drawn by the CPU too and compared
private:
	uint64_t m_frame = 0;

	// Memory
	std::vector<uint8_t> m_ram_a;      // 400000-40ffff (battery-backed)
	std::vector<uint8_t> m_ram_b;      // 500000-53ffff
	std::vector<uint16_t> m_display_list0_ram, m_display_list1_ram;
	uint64_t m_list_written[2] = { ~0ull, ~0ull };   // the game frame each display list was last written in
	// (video_traits::records) per word of each display list, what the game drew with the matrix
	// written there (slot::owner), and the camera as the list was written
	std::vector<uint32_t> m_list_owner[2];
	std::vector<uint8_t> m_list_camera_follow[2];
	std::vector<game::record_visibility> m_list_visibility[2];
	std::vector<game::replay_camera_rig> m_list_replay_camera_rigs[2];
	std::vector<uint8_t> m_list_replay_camera_inputs[2];
	uint64_t m_list_visibility_frame[2] = { ~0ull, ~0ull };
	std::map<uint32_t, std::vector<game::render_object>> m_list_extra[2];
	std::array<float, 12> m_list_camera[2]{};
	bool m_list_has_camera[2] = { false, false };
	int m_picture_buffer = 0;                        // the display list picture_list() last chose
	void list_written(int buffer, uint32_t word);
	const uint16_t *picture_list();                  // the display list to show (see model1_video.cpp)
	std::vector<uint16_t> m_paletteram16_ram, m_color_xlat_ram;
	uint16_t *m_display_list0, *m_display_list1, *m_paletteram16, *m_color_xlat;
	const uint32_t *m_poly_rom, *m_copro_tables;
	uint32_t m_bank_base = 0x1000000;
	uint32_t m_pens[0x2000]{};

	uint16_t bus_read16(uint32_t a);
	// The main board's i8251 to the sound board: 31250 baud, 10 bits a byte.
	static constexpr int UART_BYTE_CYCLES = 5120;
	int m_uart_txbuf = -1, m_uart_shift = -1, m_uart_rx = -1;
	int m_uart_shift_left = 0, m_uart_rx_left = 0;
	std::unique_ptr<class m1audio> m_audio;
	bool m_effects_recording = false;
	void uart_write(uint8_t v);
	uint8_t uart_status();
	uint8_t uart_read();
	void uart_tick(int cycles);
	void sound_ready();
	// I/O board stand-in (MAME 0.190's io_r/io_w/network_ctl): its Z80 program isn't in this set.
	std::unique_ptr<model1io> m_ioboard;   // the real I/O board, when its program is there
	std::unique_ptr<model1io2> m_ioboard2;
	uint8_t io_board_r(int index);
	void io_board_w(int index, uint8_t data);
	void io_board_tick(int cycles);
	uint8_t m_io_command = 0;
	int64_t m_io_ack = 0;
	void bus_write16(uint32_t a, uint16_t v, uint16_t mem_mask);

	// Machine
	void bank_w(offs_t offset, u16 data, u16 mem_mask = ~0);
	u8 irq_callback();
	void irq_raise(int level);
	void irq_control_w(u8 data);
	u8 irq_mask_r();
	void irq_mask_w(u8 data);
	u16 timer_r(offs_t offset);
	void timer_period_w(offs_t offset, u16 data);
	void timer_tick(int cycles);
	uint16_t m_timer_period[2] = { 0, 0 };
	uint16_t m_timer_val[2] = { 0, 0 };
	int64_t m_timer_remain[2] = { 0, 0 };
	uint16_t m_timer_mode = 0;
	uint8_t m_irq_status = 0;
	uint8_t m_irq_mask = 0xff;
	int m_last_irq = 0;

	// TGP from its own program (model1_tgp_lle.cpp)
	struct tgp_lle;
	struct tgp_lle_deleter { void operator()(tgp_lle *) const; };
	std::unique_ptr<tgp_lle, tgp_lle_deleter> m_lle;
	uint64_t m_tgp_cycles = 0;
	double m_cpu_owed = 0;       // the fraction of an instruction-budget cycle carried to the next line
	void lle_reset();
	std::shared_ptr<void> save_lle_state() const;
	bool restore_lle_state(const std::shared_ptr<void> &saved);
	u16 lle_v60_r(uint32_t a);
	void lle_v60_w(uint32_t a, uint16_t data, uint16_t mem_mask);

	// TGP: V60 side
	u16 fifoin_status_r();
	u16 v60_copro_fifo_r(offs_t offset, u16 mem_mask);
	void v60_copro_fifo_w(offs_t offset, u16 data, u16 mem_mask);
	u16 v60_copro_ram_adr_r(offs_t offset, u16 mem_mask);
	void v60_copro_ram_adr_w(offs_t offset, u16 data, u16 mem_mask);
	u16 v60_copro_ram_r(offs_t offset, u16 mem_mask);
	void v60_copro_ram_w(offs_t offset, u16 data, u16 mem_mask);

	// TGP: table units (also reachable from the simulation)
	void copro_sincos_w(offs_t offset, u32 data, u32 mem_mask);
	u32 copro_sincos_r(offs_t offset, u32 mem_mask);
	void copro_inv_w(offs_t offset, u32 data, u32 mem_mask);
	u32 copro_inv_r(offs_t offset, u32 mem_mask);
	void copro_isqrt_w(offs_t offset, u32 data, u32 mem_mask);
	u32 copro_isqrt_r(offs_t offset, u32 mem_mask);
	void copro_atan_w(offs_t offset, u32 data, u32 mem_mask);
	u32 copro_atan_r(offs_t offset, u32 mem_mask);
	void copro_data_w(offs_t offset, u32 data, u32 mem_mask);
	u32 copro_data_r(offs_t offset, u32 mem_mask);
	void copro_ramadr_w(offs_t offset, u32 data, u32 mem_mask);
	u32 copro_ramadr_r(offs_t offset, u32 mem_mask);
	void copro_ramdata_w(offs_t offset, u32 data, u32 mem_mask);
	u32 copro_ramdata_r(offs_t offset, u32 mem_mask);
	void copro_reset();

	u32 m_copro_sincos_base = 0;
	u32 m_copro_inv_base = 0;
	u32 m_copro_isqrt_base = 0;
	u32 m_copro_atan_base[4]{};
	u32 m_copro_data_base = 0;
	u32 m_copro_ram_adr = 0;

	// Virtua Racing's track data; VF has none.
	struct data_region
	{
		std::vector<u32> d;
		u32 &as_u32(size_t i) { static u32 z; return i < d.size() ? d[i] : (z = 0); }
		size_t bytes() const { return d.size() * 4; }
	} m_copro_data_region;
	data_region *m_copro_data = &m_copro_data_region;

	// TGP FIFOs and simulation
	u32_fifo m_copro_fifo_in_q, m_copro_fifo_out_q;
	u32_fifo *m_copro_fifo_in = &m_copro_fifo_in_q, *m_copro_fifo_out = &m_copro_fifo_out_q;
	uint16_t  ram_get_i();
	float   ram_get_f();
	u32 m_v60_copro_fifo_r = 0, m_v60_copro_fifo_w = 0;
	offs_t m_pushpc = 0;
public:
	// TGP statistics: calls per function number, calls to missing ones, reads from an empty
	// result FIFO (by V60 address).
	std::map<int, uint64_t> m_tgp_calls, m_tgp_missing;
	std::map<uint32_t, uint64_t> m_tgp_underflow;

	// The TGP simulation's operations (MAME 0.210's), for a game's HLE command table
	// (src/games/*/tgp_hle.cpp): the operations below by member pointer, and for a table's own
	// commands the FIFOs, the current matrix, the TGP's RAM and the V60 address that called.
	typedef void (model1::*tgp_func)();
	void    fifoout_push(uint32_t data);
	void    fifoout_push_f(float data);
	uint32_t  fifoin_pop();
	float   fifoin_pop_f();
	u32_fifo &tgp_input() { return *m_copro_fifo_in; }
	const float *tgp_matrix() const { return m_cmat; }
	void tgp_ram_write(uint32_t i, uint32_t v) { m_copro_ram_data[i] = v; }
	std::span<const uint32_t> tgp_data() const { return m_copro_data->d; }
	offs_t tgp_caller() const { return m_pushpc; }
	static float tsin(s16 angle);
	static float tcos(s16 angle);
private:

	float   m_cmat[12]{};
	float   m_mat_stack[MAT_STACK_SIZE][12]{};
	float   m_mat_vector[21][12]{};
	int32_t   m_mat_stack_pos = 0;
	float   m_acc = 0;
	float   m_tgp_int_px = 0, m_tgp_int_py = 0, m_tgp_int_pz = 0;
	uint32_t  m_tgp_int_adr = 0;
	uint16_t  m_v60_copro_ram_adr = 0;
	uint16_t  m_v60_copro_ram_latch[2]{};
	uint16_t  m_copro_hle_ram_scan_adr = 0;
	std::unique_ptr<uint32_t[]> m_copro_ram_data;
	int     m_ccount = 0;

public:
	TGP_FUNCTION( fadd );
	TGP_FUNCTION( fsub );
	TGP_FUNCTION( fmul );
	TGP_FUNCTION( fdiv );
	TGP_FUNCTION( matrix_push );
	TGP_FUNCTION( matrix_pop );
	TGP_FUNCTION( matrix_write );
	TGP_FUNCTION( clear_stack );
	TGP_FUNCTION( matrix_mul );
	TGP_FUNCTION( anglev );
	TGP_FUNCTION( triangle_normal );
	TGP_FUNCTION( normalize );
	TGP_FUNCTION( acc_seti );
	TGP_FUNCTION( transpose );
	TGP_FUNCTION( anglep );
	TGP_FUNCTION( matrix_ident );
	TGP_FUNCTION( matrix_read );
	TGP_FUNCTION( matrix_trans );
	TGP_FUNCTION( matrix_scale );
	TGP_FUNCTION( matrix_rotx );
	TGP_FUNCTION( matrix_roty );
	TGP_FUNCTION( matrix_rotz );
	TGP_FUNCTION( intercept );
	TGP_FUNCTION( transform_point );
	TGP_FUNCTION( fcos_m1 );
	TGP_FUNCTION( fsin_m1 );
	TGP_FUNCTION( fcosm_m1 );
	TGP_FUNCTION( fsinm_m1 );
	TGP_FUNCTION( distance3 );
	TGP_FUNCTION( ftoi );
	TGP_FUNCTION( itof );
	TGP_FUNCTION( acc_set );
	TGP_FUNCTION( acc_get );
	TGP_FUNCTION( acc_add );
	TGP_FUNCTION( acc_sub );
	TGP_FUNCTION( acc_mul );
	TGP_FUNCTION( acc_div );
	TGP_FUNCTION( f42 );
	TGP_FUNCTION( xyz2rqf );
	TGP_FUNCTION( f43 );
	TGP_FUNCTION( matrix_sdir );
	TGP_FUNCTION( fsqrt );
	TGP_FUNCTION( f47 );
	TGP_FUNCTION( f52 );
	TGP_FUNCTION( matrix_rdir );
	TGP_FUNCTION( f56 );
	TGP_FUNCTION( int_normal );
	TGP_FUNCTION( matrix_readt );
	TGP_FUNCTION( acc_geti );
	TGP_FUNCTION( int_point );
	TGP_FUNCTION( push_and_ident );
	TGP_FUNCTION( catmull_rom );
	TGP_FUNCTION( distance );
	TGP_FUNCTION( cpa );
	TGP_FUNCTION( vmat_store );
	TGP_FUNCTION( vmat_restore );
	TGP_FUNCTION( vmat_mul );
	TGP_FUNCTION( vmat_read );
	TGP_FUNCTION( matrix_rtrans );
	TGP_FUNCTION( matrix_unrot );
	TGP_FUNCTION( f80 );
	TGP_FUNCTION( vmat_save );
	TGP_FUNCTION( vmat_load );
	TGP_FUNCTION( ram_setadr );
	TGP_FUNCTION( f92 );
	TGP_FUNCTION( f93 );
	TGP_FUNCTION( f94 );
	TGP_FUNCTION( vmat_flatten );
	TGP_FUNCTION( vmat_load1 );
	TGP_FUNCTION( ram_trans );
	TGP_FUNCTION( f99 );
	TGP_FUNCTION( f102 );
	TGP_FUNCTION( f103 );

private:
	// Rendering
	void video_start();
	u16 model1_listctl_r(offs_t offset);
	void model1_listctl_w(offs_t offset, u16 data, u16 mem_mask = ~0);
	void model1_paletteram_w(offs_t offset, u16 data, u16 mem_mask = ~0);
	void screen_vblank_model1(int state);

	class view_t
	{
	public:
		view_t() {
			light.x = 0;
			light.y = 0;
			light.z = 0;
		}

		void init_translation_matrix();

		void set_viewport(float xcenter, float ycenter, float xl, float xr, float yb, float yt);
		void set_lightparam(int index, float diffuse, float ambient, float specular, int power);
		void set_zoom(float x, float y);
		void set_light_direction(float x, float y, float z);
		static glm::vec3 light_vector(float x, float y, float z);
		void set_translation_matrix(const float *mat);
		void set_view_translation(float x, float y);

		void project_point(point_t *p) const;
		void project_point_direct(point_t *p) const;

		void transform_vector(glm::vec3& p) const;
		void transform_point(point_t *p) const;

		void recompute_frustum();
		bool outside(const game::model_bounds &bounds) const;

		int xc = 0, yc = 0, x1 = 0, y1 = 0, x2 = 0, y2 = 0;   // x1..y2: clip in render pixels
		float lx1 = 0, lx2 = 0, ly1 = 0, ly2 = 0;             // the clip as the game set it
		float scale = 1;                                      // render pixels per arcade pixel
		bool hd_raster = false;
		float ext = 0;                                        // widescreen: extra arcade pixels each side
		float zoomx = 0, zoomy = 0, viewx = 0, viewy = 0;
		float a_bottom = 0, a_top = 0, a_left = 0, a_right = 0;
		float vxx = 0, vyy = 0, vzz = 0, ayy = 0, ayyc = 0, ayys = 0;
		float translation[12] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
		glm::vec3 light;
		lightparam_t lightparams[256];
		bool spec_enable = false;
	};

	std::unique_ptr<view_t> m_view;
	bool rt_gpu_enabled() const;
	std::optional<bool> m_rt_shadows_setting;
	std::optional<bool> m_rt_reflections_setting;
	bool m_rt_reflections_half = false;
	bool m_rt_shadows_half = false;
	glm::vec3 rt_light(view_t *view) const;
	bool m_rt_collect = false;
	std::vector<model1_raytrace::triangle> m_rt_triangles;
	std::vector<model1_raytrace::bvh> m_rt_scenes;
	size_t m_rt_scene_index = 0;
	model1_raytrace::bvh &rt_scene(std::optional<model1_raytrace::bvh> &temporary);
	template<typename T> class geometry_buffer {
	public:
		geometry_buffer() = default;
		geometry_buffer(const geometry_buffer &) = delete;
		geometry_buffer &operator=(const geometry_buffer &) = delete;
		~geometry_buffer()
		{
			if (data) {
				std::destroy_n(data, constructed);
				allocator.deallocate(data, capacity);
			}
		}
		void allocate(size_t count, bool lazy)
		{
			data = allocator.allocate(count);
			capacity = count;
			if (!lazy) ensure(count);
		}
		void ensure(size_t count) const
		{
			if (count > capacity) std::abort();
			while (constructed < count) {
				std::construct_at(data + constructed);
				++constructed;
			}
		}
		T *get() const { return data; }
		T &operator[](size_t index) const { ensure(index + 1); return data[index]; }
	private:
		std::allocator<T> allocator;
		T *data = nullptr;
		size_t capacity = 0;
		mutable size_t constructed = 0;
	};
	geometry_buffer<point_t> m_pointdb;
	point_t *m_pointpt = nullptr;
	geometry_buffer<quad_t> m_quaddb;
	quad_t      *m_quadpt = nullptr;
	// The current batch's first quad and point. A batch recorded for the GPU stays where it is until
	// the picture ends (its replay reads it there), so the next one starts after it.
	quad_t *m_quadbase = nullptr;
	point_t *m_pointbase = nullptr;
	void next_batch();
	std::unique_ptr<quad_t *[]> m_quadind;
	struct sort_item { uint32_t key, index; };       // (sort_quads: a quad's depth key and place, foreground in index's top bit)
	mutable std::vector<sort_item> m_quadsort[2];

	uint16_t  m_listctl[2]{};
	uint16_t  *m_glist = nullptr;
	bool    m_render_done = false;

	std::unique_ptr<uint16_t[]> m_tgp_ram;
	std::unique_ptr<uint32_t[]> m_poly_ram;

	uint32_t  readi(int adr) const;
	int16_t   readi16(int adr) const;
	float   readf(int adr) const;
	void    cross_product(point_t* o, const point_t* p, const point_t* q) const;
	float   view_determinant(const point_t *p1, const point_t *p2, const point_t *p3) const;

	static bool fclip_isc_bottom(view_t*, point_t*);
	static bool fclip_isc_top(view_t*, point_t*);
	static bool fclip_isc_left(view_t*, point_t*);
	static bool fclip_isc_right(view_t*, point_t*);
	static void fclip_clip_bottom(view_t*, point_t*, point_t*, point_t*);
	static void fclip_clip_top(view_t*, point_t*, point_t*, point_t*);
	static void fclip_clip_left(view_t*, point_t*, point_t*, point_t*);
	static void fclip_clip_right(view_t*, point_t*, point_t*, point_t*);

	enum render_pass { RENDER_BELOW_HUD, RENDER_ABOVE_HUD };
	void    tgp_render(bitmap_rgb32 &bitmap, const rectangle &cliprect, render_pass pass);
	void    tgp_scan();

	void        sort_quads() const;
	void        order_object_parts() const;
	void        unsort_quads() const;
	void        draw_quads(bitmap_rgb32 &bitmap, const rectangle &cliprect);
	void        raster_quads(bitmap_rgb32 &bitmap, view_t *view, int count, const glm::vec3 *light_override = nullptr);   // draw_quads' drawing (the CPU's)
	// the GPU's recording (draw_quads in GPU mode)
	gpu3d *m_gpu3d = nullptr;
	bool m_g3_target = false;
	int m_g3_next = 0;                                // the target the next picture's 3D goes into
	bool m_gpu3d_on = false, m_rec = false, m_rec_bad = false;
	struct rec_batch {
		int x1, x2, y1, y2;
		size_t first, count;
		glm::vec3 rt_light{};
		std::vector<model1_raytrace::triangle> rt_triangles;
	};
	std::vector<rec_batch> m_rec_batches;
	std::vector<quad_t *> m_rec_quads;   // (in drawing order, where their batches left them: next_batch)
	std::map<std::array<uint32_t, 12>, std::vector<uint32_t>> m_extra_colours;
	// A surface model's top edges that no other face of it shares and no wall of it stands on
	// (push_object, close_steps): a step down or up with no face between, in model space.
	struct open_edge { glm::vec3 a, b, centre, n; uint32_t face; };
	std::unordered_map<uint32_t, std::vector<open_edge>> m_open_edges;
	const std::vector<open_edge> &open_edges(const float *poly_data, uint32_t poly_adr, size_t polygon_words, uint32_t size, uint32_t object_polygon);
	// a picture's open edges, as drawn (view space), till the batch's quads are sorted
	struct seen_edge { glm::vec3 a, b, centre, up; float slack; int64_t col; uint32_t object, face; bool foreground; };
	std::vector<seen_edge> m_seen_edges;
	uint32_t m_seen_objects = 0;
	void close_steps();
	std::vector<gpu3d_poly> m_rec_polys;
	std::vector<gpu3d_span> m_rec_spans;
	bool m_rec_rt = false;
	std::vector<uint32_t> m_rec_rt_indices;
	std::vector<gpu3d_rt_receiver> m_rec_rt_receivers;
	std::vector<gpu3d_rt_batch> m_rec_rt_batches;
	std::vector<gpu3d_rt_node> m_rec_rt_nodes;
	std::vector<gpu3d_rt_triangle> m_rec_rt_triangles;
	int m_rec_y0 = 0, m_rec_y1 = -1, m_rec_m0 = 0, m_rec_m1 = -1;
	double m_raster_ms = 0, m_rec_ms = 0;
	uint32_t m_rec_rows = 0;
	bitmap_rgb32 m_check_cpu;
	void record_quads(view_t *view, int count);
	void gpu3d_begin(const bitmap_rgb32 &bitmap);
	int m_bitmap_rec_w = 0, m_bitmap_rec_h = 0;
	void gpu3d_end(bitmap_rgb32 &bitmap);
	void rec_replay(bitmap_rgb32 &bitmap);
	static void recompute_frustum(view_t *view);
	static void draw_hline(bitmap_rgb32 &bitmap, int x1, int x2, int y, int color);
	void draw_hline_moired(bitmap_rgb32 &bitmap, int x1, int x2, int y, int color) const;
	void fill_slope(bitmap_rgb32 &bitmap, view_t *view, int color, int32_t x1, int32_t x2, int32_t sl1, int32_t sl2, int32_t y1, int32_t y2, int32_t *nx1, int32_t *nx2) const;
	void fill_line(bitmap_rgb32 &bitmap, view_t *view, int color, int32_t y, int32_t x1, int32_t x2) const;
	void        fill_quad(bitmap_rgb32 &bitmap, view_t *view, const quad_t& q) const;
	void fill_quad_hd(bitmap_rgb32 &bitmap, view_t *view, const quad_t& q, int color) const;
	void        draw_line(bitmap_rgb32 &bitmap, view_t *view, int color, int x1, int y1, int x2, int y2) const;

	void    fclip_push_quad_next(int level, quad_t& q, point_t *p1, point_t *p2, point_t *p3, point_t *p4);
	unsigned fclip_classify(int &level, const quad_t &q) const;
	void    fclip_push_quad(int level, quad_t& q, unsigned out = 0);
	void require_geometry_space(int points, int quads) const;

	static float    min4f(float a, float b, float c, float d);
	static float    max4f(float a, float b, float c, float d);
	float   compute_specular(glm::vec3& normal, glm::vec3& light, float diffuse, int lmode);
	uint16_t scale_color(uint16_t color, float level) const;

	int push_direct(int list_offset);
	int draw_direct(bitmap_rgb32 &bitmap, const rectangle &cliprect, int list_offset);
	int skip_direct(int list_offset) const;
	void    push_object(uint32_t tex_adr, uint32_t poly_adr, uint32_t size, float &old_z, uint32_t owner = 0, const game::model_bounds *bounds = nullptr, bool rear = false, bool world = true);
	void free_cam_point(point_t *point, bool rear, bool world = true) const;
	void update_replay_camera();
	bool replay_camera_anchor(uint32_t owner, std::array<float, 12> &anchor, bool model_only = false);
	void update_rear_view_origin();
	void    draw_objects(bitmap_rgb32 &bitmap, const rectangle &cliprect);

	void set_current_render_list();
	int     get_list_number();
	void    end_frame();

	// What the picture last shown was drawn from, kept as the next frame starts (the shown picture
	// is then the current one): its lists, 2D, palette and lights. When frames run on without a new
	// picture shown, redraw() swaps these in to draw that same moment again (model1_interp.cpp).
	struct still_state
	{
		uint64_t frame = ~0ull;
		logic_frame logic[2], logic_prev;
		int cut_frame = -1;
		sky_sample sky_hist[SKY_HIST];
		tile_slide_scroll_sample tile_slide_hist[SKY_HIST];
		tile_slide_history tile_slides;
		std::vector<uint16_t> tile_ram, char_ram, palette, color_xlat;
		uint64_t char_gen = ~0ull;
		std::array<uint32_t, 0x2000> pens{};
		std::array<lightparam_t, 256> lightparams{};
		glm::vec3 light{};
		bool spec_enable = false;
		uint8_t camera[4]{};
		bool camera_wide = true;
		sky_art *sky_now = nullptr, *sky_last = nullptr;
		int sky_base = 0, sky_last_tx0 = 0;
	} m_still;

	uint16_t* m_display_list_current = nullptr;

	int m_overlay_stride = 0;
	std::unique_ptr<uint8_t[]>  m_overlay_block;
	std::unique_ptr<uint32_t[]> m_overlay_hud_snapshot;
	void build_overlay_mask(bitmap_rgb32 &bitmap, const rectangle &cliprect);
	void apply_overlay_stencil(bitmap_rgb32 &bitmap, const rectangle &cliprect);
	void add_overlay_parts(const rectangle &cliprect);
	void clear_moire_marks(bitmap_rgb32 &bitmap, const rectangle &cliprect);
	void screen_update(bitmap_rgb32 &bitmap, const rectangle &cliprect);

	// Framework bits the ported code calls
	struct palette_t
	{
		model1 &m;
		uint32_t pen(int i) const { return m.m_pens[i & 0x1fff]; }
		uint32_t black_pen() const { return 0; }
		void set_pen_color(int i, int r, int g, int b) {
			i &= 0x1fff;
			const uint32_t colour = (r << 16) | (g << 8) | b;
			if (i < 0x1000 && m.m_pens[i] != colour) ++m.m_tile_palette_revision;
			m.m_pens[i] = colour;
		}
	} m_palette_obj{*this};
	palette_t *m_palette = &m_palette_obj;
	struct screen_t
	{
		model1 &m;
		uint64_t frame_number() const { return m.m_frame; }
		int width() const { return SCREEN_W; }
		int height() const { return SCREEN_H; }
	} m_screen_obj{*this};
	screen_t *m_screen = &m_screen_obj;
public:
	// The game's own pictures still to check against the CPU's before the GPU's are trusted (one
	// every 60 with a fight's polygons): a difference is a failure (m_g3.failed: the CPU's then).
	// (last: the members before it where they were)
	int m_gpu3d_verify = 0;
	void cpu_3d_let_go();
	// When the GPU's picture differs from the CPU's, how wrong it is, not how many pixels: some
	// graphics cards' drivers (NVIDIA's on Direct3D 12) put pixels a hair off. Colours within
	// GPU_ROUNDING_COLOUR anywhere are rounding; past that, up to 1% of the pixels, and up to 5%
	// drawn on one and not the other (edges a hair apart), the GPU kept. When the player chose the
	// GPU (not Auto, m_gpu3d_chosen): 10% and 25%, only a picture mostly wrong (a GPU drawing
	// nothing, or garbage) putting the 3D on the CPU.
	static constexpr long long GPU_ROUNDING_PX = 64;
	static constexpr int GPU_ROUNDING_COLOUR = 8;
	static constexpr double GPU_WRONG_COLOUR = 0.01, GPU_WRONG_COVER = 0.05, GPU_WRONG_COLOUR_CHOSEN = 0.10, GPU_WRONG_COVER_CHOSEN = 0.25;
	bool m_gpu3d_chosen = false;
	struct gpu_diff { long long all = 0, cover = 0, big = 0; int most = 0; size_t first = 0; };
	static gpu_diff gpu_compare(const uint32_t *cpu, const uint32_t *gpu, size_t n)
	{
		gpu_diff d;
		for (size_t i = 0; i < n; i++) {
			const uint32_t a = cpu[i], g = gpu[i];
			if (a == g) continue;
			if (!d.all++) d.first = i;
			if ((a ^ g) >> 24 || !(a & 0xffffff) != !(g & 0xffffff)) { d.cover++; continue; }   // (drawn on one only, or marked apart)
			int off = 0;
			for (int sh = 0; sh < 24; sh += 8) off = std::max(off, std::abs(int((a >> sh) & 255) - int((g >> sh) & 255)));
			d.most = std::max(d.most, off);
			if (off > GPU_ROUNDING_COLOUR) d.big++;
		}
		return d;
	}
	bool gpu_diff_ok(const gpu_diff &d, long long px) const
	{
		const long long colour = std::max(GPU_ROUNDING_PX, (long long)(px * (m_gpu3d_chosen ? GPU_WRONG_COLOUR_CHOSEN : GPU_WRONG_COLOUR)));
		const long long cover = std::max(GPU_ROUNDING_PX, (long long)(px * (m_gpu3d_chosen ? GPU_WRONG_COVER_CHOSEN : GPU_WRONG_COVER)));
		return d.big <= colour && d.cover <= cover;
	}
	gpu_diff m_bench_diff;   // (bench3d's picture each way, compared)
	// tests: M1_GPU3D_TEST_DIFF=n, a check's picture counted n pixels more apart (-1: all of them)
	static long long gpu_test_diff(long long d, long long px) { const char *t = getenv("M1_GPU3D_TEST_DIFF"); if (!t) return d; const long long k = atoll(t); return k < 0 ? px : std::min(px, d + k); }
};
