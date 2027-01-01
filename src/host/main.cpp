// Desktop host: SDL3 window, keyboard and gamepads, frame pacing at the Model 1's 57.52 Hz,
// and the battery-backed RAM and EEPROM saved next to the regions.
#include "version.h"      // M1_VERSION, M1_DATE, M1_COMMIT (made by the Makefile from git)
#include "regions.h"
#include "game_host.h"
#include "../games/script.h"
#include <filesystem>
#include "png.h"
#include "menu.h"
#include "crt_colours.h"
#include "screen_composite.h"
#include "backgrounds.h"
#include "scene_sync.h"
#include "gpu_compose.h"
#include "controls.h"
#include "gamepads.h"
#include "audio_recovery.h"
#include "audio_frame_clock.h"
#include "background_saver.h"
#include "input_replay.h"
#include "race_replay.h"
#include "race_replay_file.h"
#ifdef REPLAY_DESKTOP_SHUTDOWN_TESTING
#include "../../tests/desktop_replay_shutdown_fixture.h"
#endif
#include "free_cam_path.h"
#include "frame_recorder.h"
#include "local_link.h"
#include "model1_lan.h"
#include "lan_name.h"
#include "cabinet_display.h"
#include "window_fullscreen.h"
#include "window_size.h"
#include "../machine/parallel.h"
#include "../rt/rec_rt.h"
#ifdef M1_NATIVE
#include "../rt/native.h"
#endif
#include <SDL3/SDL.h>
#ifdef _WIN32
#include <io.h>
#define isatty _isatty
#define fileno _fileno
#else
#include <unistd.h>
#endif
#if defined(_WIN32) || defined(__ANDROID__)
#include <SDL3/SDL_main.h>   // platform entry point (and UTF-8 argv on Windows)
#endif
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// A laptop with two graphics chips (NVIDIA Optimus, AMD switchable graphics): the game on the faster one, not the one
// in the processor, whatever Windows would pick. The drivers look for these two in the program's exports.
extern "C" {
__declspec(dllexport) unsigned long NvOptimusEnablement = 1;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}
#endif
#include <string>
#include <sstream>
#include <fstream>
#include <iomanip>
#include <chrono>
#include <algorithm>
#include <atomic>
#include <array>
#include <deque>
#include <optional>
#include <tuple>
#include <cmath>
#include <map>
#include <vector>
#include <set>
#include <cerrno>
#include <climits>
#include <cstring>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <functional>
#ifdef __APPLE__
#include <pthread.h>
#endif
#ifdef __ANDROID__
#include <android/performance_hint.h>
#include <sched.h>
#include "touch_controller.h"
#endif
#if defined(__ANDROID__) && defined(M1_ALWAYS_FRAME_TIMINGS)
#include <unistd.h>
#endif

#ifdef __ANDROID__
static void pin_render_thread()
{
	bool pin_render = true;
#if defined(M1_ALWAYS_FRAME_TIMINGS)
	if (FILE *f = fopen((std::string(SDL_GetAndroidInternalStoragePath()) + "/no-pin-render").c_str(), "r")) {
		fclose(f);
		pin_render = false;
		fprintf(stderr, "Render thread: not pinned (no-pin-render)\n");
	}
#endif
	if (cpu_set_t allowed; pin_render && sched_getaffinity(0, sizeof allowed, &allowed) == 0) {
		long fastest = 0;
		std::vector<long> freq(CPU_SETSIZE, 0);
		for (int cpu = 0; cpu < CPU_SETSIZE; cpu++) {
			if (!CPU_ISSET(cpu, &allowed)) continue;
			if (FILE *fq = fopen(("/sys/devices/system/cpu/cpu" + std::to_string(cpu) + "/cpufreq/cpuinfo_max_freq").c_str(), "r")) {
				if (fscanf(fq, "%ld", &freq[cpu]) == 1) fastest = std::max(fastest, freq[cpu]);
				fclose(fq);
			}
		}
		cpu_set_t target;
		CPU_ZERO(&target);
		for (int cpu = 0; cpu < CPU_SETSIZE; cpu++)
			if (fastest && freq[cpu] == fastest) CPU_SET(cpu, &target);
		if (CPU_COUNT(&target) && CPU_COUNT(&target) < CPU_COUNT(&allowed)) {
			if (sched_setaffinity(0, sizeof target, &target) == 0)
				fprintf(stderr, "Render thread pinned to the %d fastest core(s) (%ld kHz)\n", CPU_COUNT(&target), fastest);
			else
				perror("Render thread pin");
		}
	}
}
#endif

// Picture shapes F6 / View+RB cycle through; zero follows the window.
static constexpr float ASPECTS[] = { 0.0f, 4.0f / 3, 16.0f / 10, 16.0f / 9, 64.0f / 27, 32.0f / 9, 48.0f / 9 };
static constexpr const char *ASPECT_NAMES[] = { "auto", "4:3", "16:10", "16:9", "21:9", "32:9", "48:9" };
static constexpr int N_ASPECTS = sizeof(ASPECTS) / sizeof(ASPECTS[0]);
static_assert(sizeof(ASPECT_NAMES) / sizeof(ASPECT_NAMES[0]) == N_ASPECTS);

static SDL_Point initial_window_size(int scale, float aspect, float default_aspect, bool high_density)
{
	const SDL_DisplayID display = SDL_GetPrimaryDisplay();
	SDL_Rect usable{};
	if (!SDL_GetDisplayUsableBounds(display, &usable)) {
		fprintf(stderr, "display: couldn't get usable bounds for startup sizing: %s\n", SDL_GetError());
		usable = {};
	} else if (usable.w <= 0 || usable.h <= 0) {
		fprintf(stderr, "display: invalid usable bounds for startup sizing: %dx%d\n", usable.w, usable.h);
		usable = {};
	}
	float density = 1.0f;
	if (high_density) {
		const SDL_DisplayMode *mode = SDL_GetDesktopDisplayMode(display);
		if (!mode)
			fprintf(stderr, "display: couldn't get pixel density for startup sizing: %s\n", SDL_GetError());
		else if (!std::isfinite(mode->pixel_density) || mode->pixel_density <= 0)
			fprintf(stderr, "display: invalid pixel density for startup sizing: %g\n", double(mode->pixel_density));
		else density = mode->pixel_density;
	}
	return startup_window_size(scale, aspect > 0 ? aspect : default_aspect, {usable.w, usable.h}, density);
}

static void log_display_state(const char *stage, SDL_Window *window, SDL_Renderer *renderer)
{
	int w = 0, h = 0;
	SDL_GetWindowSizeInPixels(window, &w, &h);
	const char *name = SDL_GetRendererName(renderer);
	const char *driver = "n/a";
#if M1_GPU3D_SDL
	if (name && !strcmp(name, "gpu"))
		if (auto *device = SDL_GetGPURendererDevice(renderer)) driver = SDL_GetGPUDeviceDriver(device);
#endif
	fprintf(stderr, "display: %s: window=%u pixels=%dx%d flags=0x%llx renderer=%s gpu_driver=%s SDL=%d\n",
		stage, unsigned(SDL_GetWindowID(window)), w, h,
		static_cast<unsigned long long>(SDL_GetWindowFlags(window)), name ? name : "unknown",
		driver ? driver : "unknown", SDL_GetVersion());
	fflush(stderr);
}

struct display_frame_trace
{
	int remaining = 0;
	void arm() { remaining = 3; }
	void log(const char *stage, SDL_Window *window) const
	{
		if (!remaining) return;
		fprintf(stderr, "display frame: window=%u remaining=%d stage=%s\n",
			unsigned(SDL_GetWindowID(window)), remaining, stage);
		fflush(stderr);
	}
	void presented() { if (remaining) --remaining; }
};

static void log_display_event(const SDL_Event &event, SDL_Window *window, SDL_Renderer *renderer,
	display_frame_trace &trace)
{
	switch (event.type) {
	case SDL_EVENT_WINDOW_ENTER_FULLSCREEN:
	case SDL_EVENT_WINDOW_LEAVE_FULLSCREEN:
	case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
		if (event.window.windowID != SDL_GetWindowID(window)) return;
		fprintf(stderr, "display: event=%s data=%d,%d\n",
			event.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN ? "ENTER_FULLSCREEN" :
			event.type == SDL_EVENT_WINDOW_LEAVE_FULLSCREEN ? "LEAVE_FULLSCREEN" : "PIXEL_SIZE_CHANGED",
			event.window.data1, event.window.data2);
		break;
	case SDL_EVENT_RENDER_DEVICE_RESET:
	case SDL_EVENT_RENDER_TARGETS_RESET:
		fprintf(stderr, "display: event=%s\n",
			event.type == SDL_EVENT_RENDER_DEVICE_RESET ? "RENDER_DEVICE_RESET" : "RENDER_TARGETS_RESET");
		break;
	default:
		return;
	}
	trace.arm();
	log_display_state("event received", window, renderer);
}

static bool check_gpu_picture(model1 &machine, gpu3d &gpu, bool shared, long long *difference = nullptr)
{
	fprintf(stderr, "GPU startup check: begin backend=%s shared=%d size=%dx%d\n",
		gpu.name(), shared, machine.frame_w(), machine.frame_h());
	fflush(stderr);
	double cpu_ms = 0, gpu_ms = 0;
	long long differ = -1;
	SDL_ClearError();
	const bool ran = machine.bench3d(1, cpu_ms, gpu_ms, &differ);
	if (difference) *difference = ran ? differ : -1;
	const std::string error = SDL_GetError();
	const long long pixels = (long long)machine.frame_w() * machine.frame_h();
	const auto &diff = machine.m_bench_diff;
	const bool ok = ran && differ >= 0 && machine.gpu_diff_ok(diff, pixels);
	fprintf(stderr, "GPU startup check: %s backend=%s shared=%d completed=%d pixels=%lld "
		"differ=%lld coverage=%lld beyond_rounding=%lld max_channel_delta=%d "
		"rounding_limit=%d cpu_ms=%.3f gpu_ms=%.3f SDL_error=%s\n",
		ok ? "passed" : "FAILED", gpu.name(), shared, ran, pixels, differ,
		ran ? diff.cover : -1LL, ran ? diff.big : -1LL, ran ? diff.most : -1,
		model1::GPU_ROUNDING_COLOUR, cpu_ms, gpu_ms,
		error.empty() ? "none reported" : error.c_str());
	fflush(stderr);
	return ok;
}

struct display_menu_actions
{
	std::function<void(menu_page)> push_page;
	std::function<menu_item()> back_item;
	std::string picture_shape_help;
	std::function<std::string()> render_scale, antialiasing, renderer, graphics_driver;
	std::function<std::string()> picture_shape, frame_rate, fullscreen, background_filter, screen_filter;
	std::function<std::string()> crt_colours, brightness, gamma, show_fps, free_camera;
	std::function<void(int)> change_render_scale, change_antialiasing, change_renderer, change_graphics_driver;
	std::function<void(int)> change_picture_shape, change_frame_rate, change_fullscreen;
	std::function<void(int)> change_background_filter, change_screen_filter, change_crt_colours, change_brightness, change_gamma;
	std::function<void(int)> change_show_fps, change_free_camera;
	bool has_graphics_driver = false, has_background_filter = false;
	bool has_show_fps = true, has_free_camera = true;
	std::vector<menu_item> picture_items, quality_items;
	std::optional<menu_item> live_monitor;
};

static menu_page make_display_root(menu_page picture, menu_page quality, menu_page screen,
	std::function<void(menu_page)> push_page, std::function<menu_item()> back_item,
	std::function<std::string()> picture_summary, std::function<std::string()> quality_summary,
	std::function<std::string()> screen_summary, std::string picture_description)
{
	menu_page root{"Display", "", {}};
	root.items.push_back({"Picture", std::move(picture_description),
		std::move(picture_summary), {}, [push_page, picture] { push_page(picture); }});
	root.items.push_back({"Quality", "Render scale, antialiasing, renderer, LOD, draw distance, ray tracing and background filtering.",
		std::move(quality_summary), {}, [push_page, quality] { push_page(quality); }});
	root.items.push_back({"Screen filter and colours", "Screen filter, CRT colours, brightness and gamma.",
		std::move(screen_summary), {}, [push_page, screen] { push_page(screen); }});
	root.items.push_back(back_item());
	return root;
}

static menu_page make_display_menu(display_menu_actions actions)
{
	auto shared = std::make_shared<display_menu_actions>(std::move(actions));
	menu_page picture{"Picture", "", {}};
	picture.items.push_back({"Picture shape",
		std::string("Fit the window fills any screen shape. The other shapes add black bars to keep their shape; 4:3 is the original arcade screen. ") +
			shared->picture_shape_help + "(F6)",
		[shared] { return shared->picture_shape(); },
		[shared](int d) { shared->change_picture_shape(d); }});
	for (auto &item : shared->picture_items) picture.items.push_back(std::move(item));
	picture.items.push_back({"Frame rate",
		"30 FPS is original arcade motion, with no interpolation. 60 and 120 FPS add interpolated pictures without changing game speed or sound. Higher rates need more power and a fast enough display.",
		[shared] { return shared->frame_rate(); },
		[shared](int d) { shared->change_frame_rate(d); }});
	if (shared->has_show_fps)
		picture.items.push_back({"Show FPS", "Shows the frame rate beside the game's HUD.",
			[shared] { return shared->show_fps(); },
			[shared](int d) { shared->change_show_fps(d); }});
	picture.items.push_back({"Fullscreen", "Play fullscreen or in a window. (F11, F or Alt+Enter)",
		[shared] { return shared->fullscreen(); },
		[shared](int d) { shared->change_fullscreen(d); }});
	if (shared->live_monitor) picture.items.push_back(std::move(*shared->live_monitor));
	if (shared->has_free_camera)
		picture.items.push_back({"Free camera", "Fly around the picture without changing the game's state or controls. (F4)",
			[shared] { return shared->free_camera(); },
			[shared](int d) { shared->change_free_camera(d); }});
	picture.items.push_back(shared->back_item());

	menu_page quality{"Quality", "", {}};
	quality.items.push_back({"Render scale",
		"1x is arcade resolution. Higher makes 3D sharper but costs more. (F5)",
		[shared] { return shared->render_scale(); },
		[shared](int d) { shared->change_render_scale(d); }});
	quality.items.push_back({"Antialiasing",
		"Smooths 3D edges. Low costs little; 2x and 3x are cleaner but need more power. Lower render scale if needed.",
		[shared] { return shared->antialiasing(); },
		[shared](int d) { shared->change_antialiasing(d); }});
	quality.items.push_back({"3D renderer",
		"Draw 3D with the CPU or GPU. Auto uses the GPU when supported, otherwise the CPU.",
		[shared] { return shared->renderer(); },
		[shared](int d) { shared->change_renderer(d); }});
	if (shared->has_graphics_driver)
		quality.items.push_back({"Graphics driver",
			"Choose the GPU driver. Takes effect on the next launch.",
			[shared] { return shared->graphics_driver(); },
			[shared](int d) { shared->change_graphics_driver(d); }});
	for (auto &item : shared->quality_items) quality.items.push_back(std::move(item));
	if (shared->has_background_filter)
		quality.items.push_back({"Background filter",
			"Smooth softens enlarged backgrounds; Off keeps their pixels. Only affects scales above 1x.",
			[shared] { return shared->background_filter(); },
			[shared](int d) { shared->change_background_filter(d); }});
	quality.items.push_back(shared->back_item());

	menu_page screen{"Screen filter and colours", "", {}};
	screen.items.push_back({"Screen filter",
		"Scanlines adds the dark lines between the arcade monitor's rows. CRT adds those, the monitor's red, green and blue stripes, and slightly darker corners. The lines need a large window or fullscreen to show.",
		[shared] { return shared->screen_filter(); },
		[shared](int d) { shared->change_screen_filter(d); }});
	screen.items.push_back({"CRT colours",
		"The colours as an arcade monitor showed them. Off keeps the game's original colours.",
		[shared] { return shared->crt_colours(); },
		[shared](int d) { shared->change_crt_colours(d); }});
	screen.items.push_back({"Brightness",
		"The picture's brightness; 100% is the game's own.",
		[shared] { return shared->brightness(); },
		[shared](int d) { shared->change_brightness(d); }});
	screen.items.push_back({"Gamma",
		"The middle tones; 100% is the game's own.",
		[shared] { return shared->gamma(); },
		[shared](int d) { shared->change_gamma(d); }});
	screen.items.push_back(shared->back_item());

	return make_display_root(std::move(picture), std::move(quality), std::move(screen),
		shared->push_page, shared->back_item,
		[shared] { return shared->picture_shape() + ", " + shared->frame_rate() + ", " + shared->fullscreen(); },
		[shared] { return shared->render_scale() + ", AA " + shared->antialiasing() + ", " + shared->renderer(); },
		[shared] {
			std::string summary = shared->screen_filter();
			const std::string colours = shared->crt_colours();
			if (colours != "Off") summary += ", " + colours;
			if (shared->brightness() != "100%" || shared->gamma() != "100%") summary += ", tuned";
			return summary;
		}, shared->has_free_camera ? "Picture shape, frame rate, fullscreen and free camera." :
			"Picture shape, frame rate and fullscreen.");
}

// Every message box goes through here: a test run (M1_HIDDEN) never shows one (nor a file picker),
// the message goes to stderr (log.txt without a console) instead.
static bool message_box(SDL_MessageBoxFlags flags, const char *title, const std::string &msg)
{
	if (getenv("M1_HIDDEN")) { fprintf(stderr, "(hidden: no dialog) %s\n", msg.c_str()); return false; }
	return SDL_ShowSimpleMessageBox(flags, title, msg.c_str(), nullptr);
}

namespace {

// The game this binary runs (the one src/games/<game>/host.cpp linked in): its MAME set, read at
// launch, its controls, and its own settings and menu pages.
game_host &the_game()
{
	static const std::unique_ptr<game_host> g = make_game_host();
	return *g;
}

game::id host_game() { return the_game().romset().title; }

constexpr double FRAME_HZ = 16000000.0 / (656.0 * 424.0);

bool is_touch_gamepad(SDL_Gamepad *pad, SDL_JoystickID touch_pad)
{
	return pad && touch_pad && SDL_GetGamepadID(pad) == touch_pad;
}

bool race_replay_available(game_host &game)
{
	return game.replay() && game.replay()->replay_available();
}

bool completed_race_replay_available(game_host &game)
{
	auto *replay = game.replay();
	if (!replay || !replay->replay_enabled()) return false;
	const auto recording = replay->race_recording(true);
	return recording && !recording->frames.empty();
}

std::string replay_started_label(int64_t unix_seconds)
{
	using namespace std::chrono;
	const sys_seconds instant{seconds{unix_seconds}};
	const auto day = floor<days>(instant);
	const year_month_day date{day};
	if (!date.ok()) return "Unknown date";
	const hh_mm_ss time{instant - day};
	std::ostringstream label;
	label << std::setfill('0') << std::setw(4) << int(date.year()) << '-'
		<< std::setw(2) << unsigned(date.month()) << '-'
		<< std::setw(2) << unsigned(date.day()) << ' '
		<< std::setw(2) << time.hours().count() << ':'
		<< std::setw(2) << time.minutes().count() << ':'
		<< std::setw(2) << time.seconds().count() << " UTC";
	return label.str();
}

std::string replay_race_time(uint32_t ticks)
{
	const uint64_t centiseconds = (uint64_t(ticks) * 100 + 16) / 32;
	const std::string fraction = std::to_string(centiseconds % 100);
	return race_replay::time_label(centiseconds / 100) + "." +
		(fraction.size() == 1 ? "0" : "") + fraction;
}

menu_item replay_info_item(game_menu &menu, const race_replay::race_player &player)
{
	menu_page page{"Replay info", "", {}};
	const auto add_info = [&](std::string text) {
		// Selectable rows let controllers scroll through all details on small screens.
		page.items.push_back({std::move(text), "Recorded race detail."});
	};
	const auto *recording = player.recording();
	if (!recording) {
		add_info("Replay information is unavailable.");
	} else {
		if (recording->metadata) {
			const auto &race = *recording->metadata;
			static constexpr const char *courses[] = {"Beginner", "Medium", "Expert"};
			static constexpr const char *difficulties[] = {"Easy", "Normal", "Hard", "Hardest"};
			add_info("Date: " + replay_started_label(race.started_unix_seconds));
			add_info("Circuit: " + std::string(race.course < std::size(courses) ? courses[race.course] : "Unknown"));
			add_info("Difficulty: " + std::string(race.difficulty < std::size(difficulties) ? difficulties[race.difficulty] : "Unknown"));
			add_info("Total: " + replay_race_time(race.total_ticks));
			add_info("Best lap: " + replay_race_time(race.best_lap_ticks));
			add_info("Laps: " + std::to_string(race.laps));
		} else {
			add_info("Race details are unavailable until the race is finished.");
		}
		add_info(std::string("Cheats: ") + (recording->cheats_used ? "Used" : "None"));
	}
	page.items.push_back({"Back", "Return to the replay menu.", {}, {}, [&menu] { menu.pop(); }});
	return {"Replay info", "Show the recorded race details.", {}, {}, [&menu, page = std::move(page)] {
		menu.push(page);
	}};
}

menu_page replay_result_page(game_menu &menu, const std::string &message, const char *title = "Replay")
{
	menu_page page{title, "", {}};
	menu_item result{message};
	result.info = true;
	page.items.push_back(std::move(result));
	page.items.push_back({"Back", "Return to the previous page.", {}, {}, [&menu] { menu.pop(); }});
	return page;
}

void show_replay_result(game_menu &menu, const std::string &message)
{
	menu.push(replay_result_page(menu, message));
}

void show_replay_save_result(game_menu &menu, const std::string &message)
{
	if (!menu.is_open()) {
		menu.toast(message, 8);
	} else if (!menu.update_page(replay_result_page(menu, message, "Saving replay"))) {
		show_replay_result(menu, message);
	}
}

std::optional<menu_item> replay_save_item(game_menu &menu, model1 &machine,
	race_replay_file::background_save &save, std::shared_ptr<const race_replay::race_recording> recording,
	const std::filesystem::path &directory)
{
	if (!recording || !recording->metadata) return std::nullopt;
	bool already_saved = false;
	if (const auto error = save.saved(recording, already_saved); !error.empty()) {
		menu_item item{"Could not check replay: " + error};
		item.info = true;
		return item;
	}
	if (already_saved) return std::nullopt;
	if (save.saving()) {
		menu_item item{"Saving replay..."};
		item.info = true;
		return item;
	}
	return menu_item{"Save replay", "Save the completed race to disk.", {}, {},
		[&menu, &machine, &save, recording = std::move(recording), directory] {
			const auto error = save.start(machine, recording, directory);
			if (error.empty())
				menu.push(replay_result_page(menu, "Saving replay in the background.", "Saving replay"));
			else show_replay_result(menu, "Could not save replay: " + error);
		}};
}

void poll_replay_load(game_menu &menu, race_replay_file::background_load &load,
	const std::function<bool()> &can_play, std::shared_ptr<const race_replay::race_recording> &requested)
{
	race_replay_file::background_load::result result;
	if (!load.poll(result)) return;
	if (!result.error.empty()) {
		const auto message = "Could not load replay: " + result.error;
		if (!menu.update_page(replay_result_page(menu, message, "Loading replay"))) menu.toast(message, 8);
		return;
	}
	if (!menu.update_page(replay_result_page(menu, "Replay loaded.", "Loading replay"))) {
		menu.toast("Replay load finished. Select Play again to watch it.", 8);
		return;
	}
	if (!can_play()) {
		menu.update_page(replay_result_page(menu, "Saved replay playback is no longer available.", "Loading replay"));
		return;
	}
	requested = std::move(result.recording);
	menu.close();
}

class saved_replays_menu : public std::enable_shared_from_this<saved_replays_menu>
{
public:
	saved_replays_menu(game_menu &menu, std::filesystem::path directory,
		std::function<void(const std::filesystem::path &)> play,
		std::function<bool()> last_available, std::function<void()> watch_last)
		: menu(menu), directory(std::move(directory)), play(std::move(play)),
		  last_available(std::move(last_available)), watch_last(std::move(watch_last)) {}

	void refresh(std::function<std::optional<menu_item>()> save_item)
	{
		save = std::move(save_item);
		refresh();
	}

	void refresh()
	{
		dirty = true;
		if (catalog.valid()) {
			rescan = true;
			return;
		}
		start_catalog();
	}

	void start_catalog()
	{
		files.clear();
		errors.clear();
		catalog_error.clear();
		try {
			catalog = std::async(std::launch::async, [directory = directory] {
				catalog_result result;
				result.error = race_replay_file::list_files(directory, result.files, result.errors);
				return result;
			});
		} catch (const std::exception &error) {
			catalog_error = error.what();
		}
	}

	void poll()
	{
		if (!menu.page_visible("Replays")) return;
		if (catalog.valid()) {
			if (catalog.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
			try {
				auto result = catalog.get();
				files = std::move(result.files);
				errors = std::move(result.errors);
				catalog_error = std::move(result.error);
			} catch (const std::exception &error) {
				catalog_error = error.what();
			}
			if (rescan) {
				rescan = false;
				start_catalog();
			}
			dirty = true;
		}
		if (dirty) {
			dirty = false;
			menu.update_page(page());
		}
	}

	menu_page page()
	{
		auto self = shared_from_this();
		menu_page page{"Replays", "Choose Play or Delete with Left / Right.", {}};
		if (last_available())
			page.items.push_back({"Watch last race", "Watch the completed race from the beginning.",
				{}, {}, [self] { self->watch_last(); }});
		if (save) {
			auto item = save();
			if (item) page.items.push_back(std::move(*item));
		}
		if (catalog.valid()) {
			menu_item item{"Loading saved replays..."};
			item.info = true;
			page.items.push_back(std::move(item));
			page.items.push_back(back_item(self));
			return page;
		}
		if (!catalog_error.empty()) {
			menu_item item{"Could not list saved replays: " + catalog_error};
			item.info = true;
			page.items.push_back(std::move(item));
			page.items.push_back(back_item(self));
			return page;
		}
		for (const auto &file : files) {
			const auto &metadata = file.metadata;
			const std::string details = "Total: " + replay_race_time(metadata.race.total_ticks) +
				"   Best lap: " + replay_race_time(metadata.race.best_lap_ticks) +
				"   Laps: " + std::to_string(metadata.race.laps);
			menu_item entry{details};
			entry.actions = {
				{"Play", "Play this saved race. Use Left / Right to choose an action.",
					[self, path = file.path] { self->play(path); }},
				{"Delete", "Ask before permanently deleting this recording.",
					[self, path = file.path] { self->confirm_delete(path); }}
			};
			page.items.push_back(std::move(entry));
		}
		for (const auto &error : errors) {
			menu_item item{"Unavailable: " + error};
			item.info = true;
			page.items.push_back(std::move(item));
		}
		if (files.empty() && errors.empty()) {
			menu_item item{"No saved replays"};
			item.info = true;
			page.items.push_back(std::move(item));
		}
		page.items.push_back(back_item(self));
		return page;
	}

private:
	menu_item back_item(const std::shared_ptr<saved_replays_menu> &self)
	{
		return {"Back", "Return to the previous page.", {}, {}, [self] { self->menu.pop(); }};
	}

	void confirm_delete(const std::filesystem::path &path)
	{
		auto self = shared_from_this();
		menu_page page{"Delete replay", "This permanently removes " + path.filename().string() + ".", {}};
		page.items.push_back({"Cancel", "Keep this replay.", {}, {}, [self] { self->menu.pop(); }});
		menu_item remove{"Delete permanently", "Permanently remove this replay from disk.", {}, {},
			[self, path] {
				if (const auto error = replay_file_store::remove(path); !error.empty()) {
					show_replay_result(self->menu, "Could not delete replay: " + error);
					return;
				}
				self->menu.toast("Replay deleted: " + path.filename().string());
				self->menu.pop();
				self->refresh();
				self->menu.replace(self->page(), 0);
			}};
		remove.separated = true;
		page.items.push_back(std::move(remove));
		menu.push(std::move(page));
	}

	game_menu &menu;
	std::filesystem::path directory;
	std::function<void(const std::filesystem::path &)> play;
	std::function<bool()> last_available;
	std::function<void()> watch_last;
	std::function<std::optional<menu_item>()> save;
	bool dirty = false, rescan = false;
	struct catalog_result {
		std::vector<race_replay_file::catalog_entry> files;
		std::vector<std::string> errors;
		std::string error;
	};
	std::future<catalog_result> catalog;
	std::vector<race_replay_file::catalog_entry> files;
	std::vector<std::string> errors;
	std::string catalog_error;
};

menu_item quit_item(std::function<void()> action)
{
	menu_item item{"Quit", "Save and close the game.", {}, {}, std::move(action)};
	item.separated = true;
	return item;
}

void suppress_game_inputs(model1 &machine)
{
	std::fill_n(machine.m_inputs, 3, uint8_t(0xff));
	const auto &profile = game::get_io_profile(machine.title());
	for (int channel = 0; channel < 8; ++channel)
		if (!profile.analog_controls[channel].empty())
			machine.set_analog_input(channel, profile.analog_neutral[channel]);
}

// Bits in the I/O board's system input byte (active low); the players' are the game's (its
// control_profile)
enum : uint8_t {
	IN0_COIN1 = 0x01, IN0_COIN2 = 0x02, IN0_TEST = 0x04, IN0_SERVICE = 0x08,
	IN0_START1 = 0x10, IN0_START2 = 0x20,
};

// The cabinet's own buttons (the players' are in controls.h, set in the menu)
struct key_bind { SDL_Scancode key; int port; uint8_t bit; };
const key_bind SYS_KEYS[] = {
	{ SDL_SCANCODE_5, 0, IN0_COIN1 }, { SDL_SCANCODE_6, 0, IN0_COIN2 },
	{ SDL_SCANCODE_F2, 0, IN0_TEST }, { SDL_SCANCODE_9, 0, IN0_SERVICE },
};

// Gamepads (a Steam Deck under Steam Input looks like one), by default (the menu remaps them):
//   d-pad / left stick: move     X guard   A punch   B kick
//   Y guard+punch (throws)   RB punch+kick   LB guard+kick   RT guard+punch+kick
//   Start: starts (with --arcade: only with a credit, as the cabinet's start button)
//   Menu (View tapped, remappable), L3 + R3 or the touchpad click: the menu   View + Start: the menu too
//   View + LB: render scale   View + RB: picture shape   (View is a coin instead only when it's set as Coin)
// The PC build (the default; --arcade for the cabinet's behaviour): no boot screen, always free
// play with nothing said about it, and Start simply starts.
bool g_pc_mode = true;

const char *host_title()
{
	return game::get(host_game()).display_name.data();
}

std::string host_app_name()
{
	return std::string(host_title()) + " Recomp";
}

const char *host_window_title()
{
	return host_game().name == "vr" ? "Virtua Racing Refueled" : host_title();
}

std::string host_display_app_name()
{
	return host_game().name == "vr" ? host_window_title() : host_app_name();
}

struct pad_state
{
	bool back_was = false, back_combo = false, start_was = false;
	bool menu_was = false, touch_was = false, sticks_was = false;   // the menu's other buttons (edges)
	int coin_frames = 0, start_delay = -1, start_frames = 0;
	bool key_start_was = false, key_coin_was = false, pad_coin_was = false, key_menu_was = false;
	bool lb_was = false, rb_was = false, right_stick_was = false;
	gamepad_back_hold back_hold;
};

static bool back_combo_button(Uint8 button)
{
	return button == SDL_GAMEPAD_BUTTON_START || button == SDL_GAMEPAD_BUTTON_LEFT_SHOULDER ||
		button == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER || button == SDL_GAMEPAD_BUTTON_RIGHT_STICK;
}

enum class hotkey { none, menu, scale, aspect, free_cam, restart_race };

// The game's test menu, from our menu: the test button pressed for a moment, then, while the test
// menu is up, Down is the service button (move) and Start the test button (select). The game's mode
// is 3 in its test menu but also for a few frames of attract, so the test menu counts as up only
// when the test button was pressed in the last 3 s and the mode has stayed 3 for half a second.
struct input_service_state
{
	int test_frames = 0, service_frames = 0, test_ago = 1 << 20, mode3_frames = 0;
	bool test_pending = false, left_test_menu = false;
	bool down_was = false, start_was = false, in_test = false;
};
input_service_state g_service;

// Testing: M1_SCRIPT=file plays a model1script-style script of inputs (wait, press, hold, release,
// the game's bots (src/games/script.h), pokenv; rec and stop mark what M1_CAPTURE=dir saves: every picture shown, as the player sees it),
// one step per game frame, so the real game loop can be checked at a point deep in a play.
struct script_frame { uint8_t in[3] = { 0, 0, 0 }; std::vector<std::pair<uint32_t, uint8_t>> pokes, work_pokes; };
std::vector<script_frame> g_plan;
size_t g_plan_i = 0, g_rec_from = SIZE_MAX, g_rec_to = SIZE_MAX;
void load_script(const char *path)
{
	FILE *f = fopen(path, "r");
	if (!f) return;
	uint8_t held[3] = { 0, 0, 0 };
	std::vector<std::pair<uint32_t, uint8_t>> pokes, work_pokes;
	auto add = [&](int n, const uint8_t *extra) {
		for (int i = 0; i < n; i++) {
			script_frame fr;
			for (int p = 0; p < 3; p++) fr.in[p] = uint8_t(held[p] | (extra ? extra[p] : 0));
			fr.pokes.swap(pokes);
			fr.work_pokes.swap(work_pokes);
			g_plan.push_back(std::move(fr));
		}
	};
	char line[256];
	while (fgets(line, sizeof line, f)) {
		char cmd[32] = "";
		unsigned a = 0, b = 0, c = 0;
		const int k = sscanf(line, "%31s %x %x %u", cmd, &a, &b, &c);
		const std::string w = cmd;
		if (k < 1 || w[0] == '#') continue;
		if (w == "wait") { unsigned n = 0; sscanf(line, "%*s %u", &n); add(int(n), nullptr); }
		else if (w == "press") { unsigned port, mask, n; sscanf(line, "%*s %u %x %u", &port, &mask, &n); uint8_t e[3] = { 0, 0, 0 }; e[port % 3] = uint8_t(mask); add(int(n), e); add(8, nullptr); }
		else if (w == "hold") { unsigned port, mask; sscanf(line, "%*s %u %x", &port, &mask); held[port % 3] = uint8_t(mask); }
		else if (w == "release") { unsigned port; sscanf(line, "%*s %u", &port); held[port % 3] = 0; }
		else if (game::macro mac; [&] { std::istringstream args(line); std::string skip; args >> skip; return game::script_macro(host_game(), w, args, mac); }()) {
			for (const auto &in : mac.frames) add(1, in.data());   // the game's bots (VF: mash, brawl, fight), over what's held
		}
		else if (w == "pokenv") pokes.push_back({ a, uint8_t(b) });
		else if (w == "poke") work_pokes.push_back({ a, uint8_t(b) });   // poke ADDR VALUE (hex): a byte of work RAM (500000-53ffff)
		else if (w == "rec") g_rec_from = g_plan.size();
		else if (w == "stop") g_rec_to = g_plan.size();
	}
	fclose(f);
	fprintf(stderr, "script: %zu frames, recording %zu-%zu\n", g_plan.size(), g_rec_from, g_rec_to);
}
hotkey read_inputs(model1 &m, SDL_Gamepad *pads[2], pad_state ps[2], const player_controls ctl[2], const control_profile &prof, game_host &game_part, input_service_state &service, bool replay_camera_active = false)
{
	const auto &BITS = prof.bits;
	uint8_t in[3] = { 0, 0, 0 };  // pressed bits, inverted at the end
	const bool *ks = SDL_GetKeyboardState(nullptr);
	for (const auto &k : SYS_KEYS)
		if (ks[k.key]) in[k.port] |= k.bit;
	auto key = [&](SDL_Scancode k) { return k != SDL_SCANCODE_UNKNOWN && ks[k]; };
	hotkey hk = hotkey::none;
	for (int p = 0; p < 2; p++) {
		pad_state &st = ps[p];
		auto press = [&](int a) {
			if (!replay_camera_active || strcmp(prof.name(a), "camera")) prof.press(in, p, a);
		};
		// Start is the cabinet's start button: in Arcade mode it starts only with a credit (coins
		// come from the Coin binding or the 5 and 6 keys)
		auto press_start = [&] { st.start_delay = 0; };
		// a key set as Menu opens it too (Esc always does)
		const bool kmenu = key(ctl[p].key[C_MENU]);
		if (kmenu && !st.key_menu_was) hk = hotkey::menu;
		st.key_menu_was = kmenu;
		for (int a = 0; a < C_COUNT; a++)
			if (key(ctl[p].key[a])) press(a);
		const bool kstart = key(ctl[p].key[C_START]);
		bool start_held = kstart;
		if (kstart && !st.key_start_was) press_start();
		st.key_start_was = kstart;
		// Coin (a cabinet's coin slot, mapped in the menu): a coin for this player, in Arcade mode
		// (PC mode is free play: the game takes no coins)
		const bool kcoin = key(ctl[p].key[C_COIN]);
		if (kcoin && !st.key_coin_was && !g_pc_mode) st.coin_frames = 6;
		st.key_coin_was = kcoin;

		const uint8_t coin_bit = p ? IN0_COIN2 : IN0_COIN1;
		const uint8_t start_bit = prof.start_bits[p];
		if (SDL_Gamepad *g = pads[p]) {
			auto btn = [&](SDL_GamepadButton x) { return SDL_GetGamepadButton(g, x); };
			int lx = SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFTX), ly = SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFTY);
			const int dead = 12000;
			const bool back = btn(SDL_GAMEPAD_BUTTON_BACK);
			const bool start = player_controls::pad_down(g, ctl[p].pad[C_START]);
			// Coin and Menu on View are its tap (below), so View + LB and the like stay hotkeys
			const int coin_code = ctl[p].pad[C_COIN], menu_code = ctl[p].pad[C_MENU];
			const bool pcoin = coin_code != SDL_GAMEPAD_BUTTON_BACK && player_controls::pad_down(g, coin_code);
			if (pcoin && !st.pad_coin_was && !g_pc_mode) st.coin_frames = 6;
			st.pad_coin_was = pcoin;
			const bool pmenu = menu_code != SDL_GAMEPAD_BUTTON_BACK && player_controls::pad_down(g, menu_code);
			if (pmenu && !st.menu_was && !back) hk = hotkey::menu;   // (View held: LB and RB are its hotkeys)
			st.menu_was = pmenu;
			// L3 + R3 and the touchpad click (a PlayStation pad's) always open the menu as well, so a
			// pad without a View button, or with Menu moved, can't be locked out of it
			const bool sticks = btn(SDL_GAMEPAD_BUTTON_LEFT_STICK) && btn(SDL_GAMEPAD_BUTTON_RIGHT_STICK);
			if (sticks && !st.sticks_was) hk = hotkey::menu;
			st.sticks_was = sticks;
			bool touch_bound = false;
			for (int a : prof.pad_actions) touch_bound |= ctl[p].pad[a] == SDL_GAMEPAD_BUTTON_TOUCHPAD;
			const bool touch = !touch_bound && btn(SDL_GAMEPAD_BUTTON_TOUCHPAD);
			if (touch && !st.touch_was) hk = hotkey::menu;
			st.touch_was = touch;
			// the d-pad and left stick: the game's Up, Down, Left and Right (those it has as buttons)
			if (btn(SDL_GAMEPAD_BUTTON_DPAD_UP) || (prof.pad_stick_vertical && ly < -dead)) press(C_UP);
			if (btn(SDL_GAMEPAD_BUTTON_DPAD_DOWN) || (prof.pad_stick_vertical && ly > dead)) press(C_DOWN);
			if (btn(SDL_GAMEPAD_BUTTON_DPAD_LEFT) || lx < -dead) press(C_LEFT);
			if (btn(SDL_GAMEPAD_BUTTON_DPAD_RIGHT) || lx > dead) press(C_RIGHT);
			bool right_stick_y_bound = false;
			for (const game::host_axis axis : ctl[p].analog_axis)
				right_stick_y_bound |= axis == game::host_axis::right_y;
			if (!right_stick_y_bound)
				prof.right_stick_input(in, p, SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_RIGHTY));
			if (back) {
				// View held: hotkeys on Start, LB, RB and R3, not moves
				const bool pstart = btn(SDL_GAMEPAD_BUTTON_START);
				const bool lb = btn(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER), rb = btn(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER);
				const bool right_stick = btn(SDL_GAMEPAD_BUTTON_RIGHT_STICK);
				if (pstart && !st.start_was) { hk = hotkey::menu; st.back_combo = true; }
				if (lb && !st.lb_was) { hk = hotkey::scale; st.back_combo = true; }
				if (rb && !st.rb_was) { hk = hotkey::aspect; st.back_combo = true; }
				if (right_stick && (!st.right_stick_was || !st.back_was) &&
					(m.title().name == "vr" || m.title().name == "swa" || m.title().name == "wingwar")) {
					hk = hotkey::free_cam;
					st.back_combo = true;
				}
				st.lb_was = lb; st.rb_was = rb;
				if (game_part.supports_quick_restart_race() &&
					st.back_hold.restart(back, st.back_was, st.back_combo, SDL_GetTicks())) {
					hk = hotkey::restart_race;
					st.back_combo = true;
				}
			} else {
				for (int a : prof.pad_actions)
					if (player_controls::pad_down(g, ctl[p].pad[a])) press(a);
				if (start && !st.start_was) press_start();
				start_held |= start;
			}
			st.right_stick_was = btn(SDL_GAMEPAD_BUTTON_RIGHT_STICK);
			// View tapped on its own: whichever of Menu and Coin it's set as
			if (!back && st.back_was && !st.back_combo) {
				if (menu_code == SDL_GAMEPAD_BUTTON_BACK) hk = hotkey::menu;
				else if (coin_code == SDL_GAMEPAD_BUTTON_BACK && !g_pc_mode) st.coin_frames = 6;
			}
			if (!back) st.back_combo = false;
			st.back_was = back;
			st.start_was = back ? btn(SDL_GAMEPAD_BUTTON_START) : start;
		}
		if (st.coin_frames > 0) { in[0] |= coin_bit; st.coin_frames--; }
		if (st.start_delay >= 0 && st.start_delay-- == 0) st.start_frames = 6;
		if (st.start_frames > 0) { in[0] |= start_bit; st.start_frames--; }
		if (prof.hold_start && start_held) in[0] |= start_bit;
	}
	auto &[test_frames, service_frames, test_ago, mode3_frames, test_pending, left_test_menu, down_was, start_was, in_test] = service;
	const bool mode3 = m.in_test_menu_mode();
	mode3_frames = mode3 ? mode3_frames + 1 : 0;
	if (!in_test && test_ago < 180 && mode3_frames >= 30) in_test = true;
	if (in_test && !mode3) { in_test = false; left_test_menu = true; }
	if (in_test) {
		const bool down = (in[1] | in[2]) & BITS[C_DOWN], start = in[0] & (IN0_START1 | IN0_START2);
		if (down && !down_was) service_frames = 6;
		if (start && !start_was) test_frames = 6;
		down_was = down; start_was = start;
	}
	if (service_frames > 0) { in[0] |= IN0_SERVICE; service_frames--; }
	if (test_pending && m.past_boot()) { test_pending = false; test_frames = 10; }
	if (test_frames > 0) { in[0] |= IN0_TEST; test_frames--; }
	test_ago = (in[0] & IN0_TEST) ? 0 : test_ago + 1;
	if (g_plan_i < g_plan.size()) {
		const script_frame &fr = g_plan[g_plan_i++];
		for (int i = 0; i < 3; i++) in[i] |= fr.in[i];
		for (auto [addr, v] : fr.pokes) m.nvram()[(addr - 0x400000) & 0xffff] = v;
		for (auto [addr, v] : fr.work_pokes) m.work_ram()[(addr - 0x500000) % m.work_ram().size()] = v;
	}
	if (hk == hotkey::free_cam && !replay_camera_active) m.set_free_cam(!m.free_cam());
	if (m.free_cam()) {
		in[1] = in[2] = 0;
		in[0] &= uint8_t(~(IN0_COIN1 | IN0_COIN2 | IN0_START1 | IN0_START2));
	}
	for (int i = 0; i < 3; i++)
		m.m_inputs[i] = uint8_t(~in[i]);
	if (m.real_ioboard()) {
		const auto &profile = game::get_io_profile(m.title());
		auto dpad_button = [](int action) {
			switch (action) {
			case C_UP: return SDL_GAMEPAD_BUTTON_DPAD_UP;
			case C_DOWN: return SDL_GAMEPAD_BUTTON_DPAD_DOWN;
			case C_LEFT: return SDL_GAMEPAD_BUTTON_DPAD_LEFT;
			case C_RIGHT: return SDL_GAMEPAD_BUTTON_DPAD_RIGHT;
			default: return SDL_GAMEPAD_BUTTON_INVALID;
			}
		};
		for (size_t channel = 0; channel < profile.analog_controls.size(); channel++) {
			if (profile.analog_controls[channel].empty()) continue;
			const int p = profile.analog_player[channel] ? 1 : 0;
			SDL_Gamepad *pad = pads[p];
			// the host's 0-255 (io_profile::analog_port maps it onto the channel's range)
			const uint8_t neutral = profile.analog_host(channel, profile.analog_neutral[channel]);
			const game::host_axis axis = ctl[p].analog_axis[channel];
			uint8_t value = m.free_cam() || axis == game::host_axis::none || !pad
				? neutral
				: player_controls::analog_value(player_controls::axis_value(pad, axis),
												profile.analog_kinds[channel], neutral,
												axis == game::host_axis::left_x ||
												axis == game::host_axis::left_y ||
												axis == game::host_axis::right_x ||
												axis == game::host_axis::right_y);
			if (!m.free_cam()) {
				for (const auto &k : prof.analog_keys) {
					if (k.channel != int(channel)) continue;
					auto held = [&](int action) {
						if (action < 0) return false;
						if (key(ctl[p].key[action])) return true;
						const SDL_GamepadButton b = dpad_button(action);
						return k.dpad && pad && b != SDL_GAMEPAD_BUTTON_INVALID && SDL_GetGamepadButton(pad, b);
					};
					value = game_part.analog_key_input(m, int(channel), held(k.low), held(k.high), value,
						ctl[p].standard_steering);
				}
			}
			m.set_analog_input(int(channel), profile.analog_port(channel, value));
		}
	}
	return hk;
}

// A save is used only if it's the right size (a short one, from a power cut mid-write in an old
// version, would leave the game's backup half old data).
bool load_blob(const std::string &path, uint8_t *dst, size_t n)
{
	FILE *f = fopen(path.c_str(), "rb");
	if (!f) return false;
	std::vector<uint8_t> buf(n + 1);
	const size_t got = fread(buf.data(), 1, n + 1, f);
	fclose(f);
	if (got != n) return false;
	memcpy(dst, buf.data(), n);
	return true;
}

// Saves are written beside the old file and then swapped in, so a crash or power-off mid-save
// leaves the previous one whole.
// Writes a file's data through to the disk before it replaces the old one: a rename alone can reach
// the disk first, and a power cut (the Deck's button) would then leave an empty file.
bool flush_to_disk(FILE *f)
{
	if (fflush(f) != 0) return false;
#ifdef _WIN32
	return _commit(_fileno(f)) == 0;
#else
	return fsync(fileno(f)) == 0;
#endif
}

bool replace_file(const std::string &path, const std::string &tmp)
{
	std::error_code ec;
	std::filesystem::rename(tmp, path, ec);
	if (ec) { std::filesystem::remove(tmp, ec); return false; }
	return true;
}

bool save_blob(const std::string &path, const uint8_t *src, size_t n)
{
	const std::string tmp = path + ".tmp";
	FILE *f = fopen(tmp.c_str(), "wb");
	if (!f) return false;
	const bool ok = fwrite(src, 1, n, f) == n && flush_to_disk(f);
	if (fclose(f) != 0 || !ok) { std::error_code ec; std::filesystem::remove(tmp, ec); return false; }
	return replace_file(path, tmp);
}

bool load_additional_saves(game_host &game, const std::string &dir, const std::string &fallback = {})
{
	for (const auto &name : game.additional_save_names()) {
		std::string path = dir + "/" + name;
		std::error_code ec;
		bool exists = std::filesystem::exists(path, ec);
		if (!ec && !exists && !fallback.empty()) {
			path = fallback + "/" + name;
			exists = std::filesystem::exists(path, ec);
		}
		if (ec) {
			fprintf(stderr, "cannot inspect save %s: %s\n", path.c_str(), ec.message().c_str());
			return false;
		}
		if (!exists) continue;
		std::ifstream input(path, std::ios::binary);
		if (!input) {
			fprintf(stderr, "cannot read save %s\n", path.c_str());
			return false;
		}
		std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
		if (input.bad() || !game.load_additional_save(name, bytes)) {
			fprintf(stderr, "invalid or unreadable save %s\n", path.c_str());
			return false;
		}
	}
	return true;
}

// Written in place and flushed so a driver crash cannot lose the marker at a pending rename.
bool write_marker(const std::string &path, const char *text)
{
	FILE *f = fopen(path.c_str(), "wb");
	if (!f) {
		fprintf(stderr, "couldn't write GPU start marker %s: %s\n", path.c_str(), strerror(errno));
		return false;
	}
	const size_t n = strlen(text);
	const bool ok = fwrite(text, 1, n, f) == n && flush_to_disk(f);
	const bool closed = fclose(f) == 0;
	if (!ok || !closed) fprintf(stderr, "couldn't flush GPU start marker %s: %s\n", path.c_str(), strerror(errno));
	return ok && closed;
}

// The menu's choices and the controls, kept in settings.ini next to the saves ("key = value"),
// with the game's own (its game_host's).
struct settings
{
	int scale = 2, aspect = 0, volume = 100, music = 100, effects = 100, aa = 1, filter = 0;
	int crt_colours = 0, brightness = 100, gamma = 100;   // the picture's colours: an arcade monitor's (crt::PRESETS), the player's brightness and gamma (%)
	int renderer3d = 2;     // the 3D's renderer: 0 the CPU, 1 the GPU, 2 Auto (whichever is quicker here)
	int graphics = 0;   // Windows GPU driver, from the next start: Auto or Direct3D 12
	int fps = 120;
	int live_monitor = 0; // 0 off, 1 above players, 2 spectator window
	static constexpr const char *BUILD = M1_VERSION " " M1_DATE " " M1_COMMIT;
	std::string auto_3d;    // Auto's findings, per render scale and antialiasing ("3x1:g,2x0:c")
	std::string roms_folder;   // where the player keeps the game's zip (vf.zip, vr.zip) (roms_folder = ...; read before the game starts, kept as written)
	std::string lan_name;
	bool fullscreen = false, timings = false, arcade = false, smooth_bg = false, show_fps = false;
	player_controls ctl[2];

	// (game: its own settings too)
	void load(const std::string &path, const control_profile &controls, game_host *game = nullptr)
	{
		FILE *f = fopen(path.c_str(), "r");
		if (!f) return;
		settings_map kv;
		char line[1100], key[64], val[1024];
		while (fgets(line, sizeof line, f))
			if (sscanf(line, " %63[a-z0-9_] = %1023[^\r\n]", key, val) == 2) kv[key] = val;
		fclose(f);
		auto num = [&](const char *k, int &v, int lo, int hi) {
			auto it = kv.find(k);
			if (it != kv.end()) v = std::clamp(atoi(it->second.c_str()), lo, hi);
		};
		auto flag = [&](const char *k, bool &v) { int i = v; num(k, i, 0, 1); v = i; };
		num("scale", scale, 1, 6);
		num("picture_shape", aspect, 0, N_ASPECTS - 1);
		num("volume", volume, 0, 100);
		num("antialiasing", aa, 0, 3);   // 1 off, 0 Low (the 3D's edges smoothed), 2 and 3 drawn larger
		num("music_volume", music, 0, 100);
		num("effects_volume", effects, 0, 100);
		num("screen_filter", filter, 0, 2);
		num("crt_colours", crt_colours, 0, crt::N_PRESETS - 1);
		num("brightness", brightness, crt::BRIGHT_MIN, crt::BRIGHT_MAX);
		num("gamma", gamma, crt::GAMMA_MIN, crt::GAMMA_MAX);
		flag("fullscreen", fullscreen);
		flag("frame_timings", timings);
		flag("arcade_mode", arcade);
		flag("background_filter", smooth_bg);
		flag("show_fps", show_fps);
		num("renderer_3d", renderer3d, 0, 2);
		num("graphics", graphics, 0, 1);
		num("live_monitor", live_monitor, 0, 2);
		if (auto it = kv.find("fps"); it != kv.end()) {
			if (it->second == "30" || it->second == "60" || it->second == "120") fps = atoi(it->second.c_str());
			else fprintf(stderr, "Invalid fps '%s'; expected 30, 60 or 120 (keeping %d)\n", it->second.c_str(), fps);
		}
		if (auto it = kv.find("auto_3d"); it != kv.end()) auto_3d = it->second;
		if (auto it = kv.find("auto_3d_build"); !auto_3d.empty() && (it == kv.end() || it->second != BUILD)) {
			fprintf(stderr, "settings: Auto's findings (%s) by %s forgotten: this build looks again\n", auto_3d.c_str(), it == kv.end() ? "an older build" : it->second.c_str());
			auto_3d.clear();
		}
		if (auto it = kv.find("roms_folder"); it != kv.end()) roms_folder = it->second;
		if (auto it = kv.find("lan_name"); it != kv.end()) {
			if (valid_lan_name(it->second)) lan_name = it->second;
			else fprintf(stderr, "settings: invalid LAN name; a new name will be generated\n");
		}
		for (int p = 0; p < 2; p++) ctl[p].load(kv, p, controls);
		if (game) game->load_settings(kv);
		// settings from before the Menu button: Arcade mode's View tapped was a coin. It stays one
		// (as Coin, so the menu is L3 + R3, the touchpad, View + Start or Esc), so a cabinet's coin
		// button keeps working after the update
		if (arcade && !kv.count("p1_pad_menu"))
			for (auto &c : ctl)
				if (c.pad[C_COIN] == PAD_NONE && c.pad[C_MENU] == SDL_GAMEPAD_BUTTON_BACK) {
					c.pad[C_COIN] = SDL_GAMEPAD_BUTTON_BACK;
					c.pad[C_MENU] = PAD_NONE;
				}
	}

	// False when the settings could not be written; the caller retries later.
	bool save(const std::string &path, const game_host &game) const
	{
		const std::string tmp = path + ".tmp";
		std::error_code ec;
		if (const auto dir = std::filesystem::path(path).parent_path(); !dir.empty()) std::filesystem::create_directories(dir, ec);
		FILE *f = fopen(tmp.c_str(), "w");
		static bool said = false;
		if (!f) {
			if (!said) fprintf(stderr, "couldn't save the settings to %s: %s\n", path.c_str(), strerror(errno));
			said = true;
			return false;
		}
		fprintf(f, "# Game settings (the in-game menu writes these)\n");
		fprintf(f, "scale = %d\npicture_shape = %d\nfullscreen = %d\nframe_timings = %d\nvolume = %d\narcade_mode = %d\n"
				"background_filter = %d\nmusic_volume = %d\neffects_volume = %d\nantialiasing = %d\nshow_fps = %d\nscreen_filter = %d\n", scale, aspect,
				int(fullscreen), int(timings), volume, int(arcade), int(smooth_bg), music, effects, aa, int(show_fps), filter);
		fprintf(f, "renderer_3d = %d\n", renderer3d);
		fprintf(f, "fps = %d\n", fps);
		fprintf(f, "live_monitor = %d\n", live_monitor);
		if (graphics) fprintf(f, "graphics = %d\n", graphics);
		game.save_settings(f);
		fprintf(f, "crt_colours = %d\nbrightness = %d\ngamma = %d\n", crt_colours, brightness, gamma);
		if (!auto_3d.empty()) fprintf(f, "auto_3d = %s\nauto_3d_build = %s\n", auto_3d.c_str(), BUILD);
		if (!roms_folder.empty()) fprintf(f, "roms_folder = %s\n", roms_folder.c_str());
		if (!lan_name.empty()) fprintf(f, "lan_name = %s\n", lan_name.c_str());
		for (int p = 0; p < 2; p++) ctl[p].save(f, p, game.controls());
		const bool flushed = flush_to_disk(f);
		if (fclose(f) == 0 && flushed && replace_file(path, tmp)) return true;
		std::filesystem::remove(tmp, ec);
		if (!said) fprintf(stderr, "couldn't save the settings to %s\n", path.c_str());
		said = true;
		return false;
	}
};

// The player's own game, the first time: there are no ROMs in their data folder yet (or not a
// complete set), so ask for the game's MAME set (vf.zip, vr.zip) with a file picker, copy it in
// and check it. The matching I/O board BIOS archive beside it comes along too when required.
// Only those two zips are ever read, so a roms folder shared with other games, or a wrong pick,
// can't get in the way. Returns false if they cancel (or there's no way to pick a file).
// A folder of its own (a "roms" folder next to the program: the Steam Deck's, a portable Windows
// one) is new with each update unpacked somewhere new, so the zips are kept in the player's data
// folder too (`keep`: SDL's pref path) and looked for there when the folder's own roms/ has none:
// an update no longer asks for the game again.
// A file copied whole: to a temporary name, then renamed (std::filesystem::copy_file left an empty
// file in Valve's container on a shared folder, and a cut-short copy mustn't look like a set)
static bool copy_whole(const std::filesystem::path &from, const std::filesystem::path &to, std::string &why)
{
	FILE *in = fopen(from.string().c_str(), "rb");
	if (!in) { why = "can't read " + from.string(); return false; }
	const std::filesystem::path tmp = to.string() + ".tmp";
	FILE *out = fopen(tmp.string().c_str(), "wb");
	if (!out) { fclose(in); why = "can't write " + tmp.string(); return false; }
	std::vector<char> buf(1 << 20);
	bool ok = true;
	for (size_t n; (n = fread(buf.data(), 1, buf.size(), in)) > 0;)
		if (fwrite(buf.data(), 1, n, out) != n) { ok = false; break; }
	ok = ok && !ferror(in);
	fclose(in);
	ok = (fclose(out) == 0) && ok;
	if (ok) ok = replace_file(to.string(), tmp.string());
	else { std::error_code ec; std::filesystem::remove(tmp, ec); }
	if (!ok) why = "couldn't write " + to.string();
	return ok;
}

// The player's ROM folder (--roms, M1_ROMS or settings.ini's roms_folder: `folder`) is looked in
// first and only read: nothing is copied out of it or kept elsewhere. Without the set there, the
// usual places are tried next; a set chosen with the picker then is copied into that folder (where
// the next start looks), not into the data folder.
bool first_launch(const romset::definition &set, const std::string &data, const std::string &keep, const std::string &folder, model1::regions &out)
{
	namespace fs = std::filesystem;
	const fs::path own = fs::path(data) / "roms";
	const fs::path roms = folder.empty() ? own : fs::path(folder);       // (where a picked set is copied)
	const fs::path kept = !folder.empty() || keep.empty() ? own : fs::path(keep) / "roms";
	auto zips_in = [&](const fs::path &dir) {
		std::vector<std::string> z;
		std::error_code ec;
		if (fs::is_regular_file(dir / set.zip, ec)) z.push_back((dir / set.zip).string());
		const char *io_zip = set.use_advanced_ioboard ? "model1io2.zip" : "model1io.zip";
		if (fs::is_regular_file(dir / io_zip, ec)) z.push_back((dir / io_zip).string());
		return z;
	};
	auto zips_here = [&] { return zips_in(roms); };
	// a copy kept for the next update (when it isn't there already, or is another set)
	auto keep_copy = [&] {
		if (kept == roms || !folder.empty()) return;
		std::error_code ec;
		fs::create_directories(kept, ec);
		const char *io_zip = set.use_advanced_ioboard ? "model1io2.zip" : "model1io.zip";
		for (const char *name : { set.zip, io_zip }) {
			if (!fs::is_regular_file(roms / name, ec)) continue;
			if (fs::is_regular_file(kept / name, ec) && fs::file_size(kept / name, ec) == fs::file_size(roms / name, ec)) continue;
			std::string why;
			if (!copy_whole(roms / name, kept / name, why)) fprintf(stderr, "couldn't keep a copy of %s: %s\n", name, why.c_str());
		}
	};
	std::vector<std::string> have = zips_here();
	std::string problem;
	if (!folder.empty()) {
		if (have.empty()) {
			std::error_code ec;
			fprintf(stderr, "ROM folder: no %s in %s%s: looking in %s next\n", set.zip, roms.string().c_str(),
					fs::is_directory(roms, ec) ? "" : " (no such folder)", own.string().c_str());
			if (!(have = zips_in(own)).empty()) fprintf(stderr, "the game from %s\n", own.string().c_str());
		} else fprintf(stderr, "the game from the ROM folder %s\n", roms.string().c_str());
	}
	// where a picked set goes: the ROM folder, but never over the player's own set there (one that
	// failed the check goes on failing; the picked one in the data folder's roms, looked in next time)
	fs::path dest = roms;
	if (!have.empty()) {
		romset::result r = romset::load(set, have);
		if (r.ok) { keep_copy(); out = std::move(r.regions); return true; }
		problem = r.error + "\n\n";
		if (!folder.empty() && fs::path(have[0]).parent_path() == roms) {
			dest = own;
			if (std::vector<std::string> o = zips_in(own); !o.empty()) {
				romset::result r2 = romset::load(set, o);
				if (r2.ok) { fprintf(stderr, "the ROM folder's set: %s; the game from %s\n", r.error.c_str(), own.string().c_str()); out = std::move(r2.regions); return true; }
			}
		}
	} else if (kept != roms) {
		// an update in a new folder: the set kept from before
		std::vector<std::string> before = zips_in(kept);
		if (!before.empty()) {
			romset::result r = romset::load(set, before);
			if (r.ok) { fprintf(stderr, "the game from %s\n", kept.string().c_str()); out = std::move(r.regions); return true; }
			fprintf(stderr, "the game kept in %s: %s\n", kept.string().c_str(), r.error.c_str());
		}
	}
	if (getenv("M1_HIDDEN")) { fprintf(stderr, "%sno game found in %s (hidden: no picker)\n", problem.c_str(), roms.string().c_str()); return false; }   // testing
	SDL_Init(SDL_INIT_VIDEO);
#ifdef __ANDROID__
	const std::string android_note = problem + "Import both " + set.zip + " and " +
		(set.use_advanced_ioboard ? "model1io2.zip" : "model1io.zip") +
		" from the launcher, then try again.";
	message_box(SDL_MESSAGEBOX_ERROR, set.display_name, android_note);
	return false;
#else
	const std::string where = "It's copied into " + dest.string() + ", so you only do this once.";
	const char *title = set.display_name;
	const std::string zip = set.zip, mame = std::string("MAME's \"") + set.mame_name + "\" set (" + zip + ")";
	const char *io_name = set.use_advanced_ioboard ? "model1io2.zip" : "model1io.zip";
	const std::string io_note = "Keep " + std::string(io_name) + " beside " + zip + "; both are required.";
	std::string note = problem + "Choose your copy of " + std::string(title) + ": " + mame + ".\n\n" + io_note + "\n\n" + where;
	for (;;) {
		if (!message_box(SDL_MESSAGEBOX_INFORMATION, title, note)) return false;
		struct pick { std::atomic<bool> done{ false }; bool failed = false; std::vector<std::string> files; } chosen;
		static const SDL_DialogFileFilter filters[] = { { "MAME ROM sets (zip)", "zip" } };
		SDL_ShowOpenFileDialog([](void *ud, const char *const *list, int) {
			auto *c = static_cast<pick *>(ud);
			if (!list) c->failed = true;                  // no picker here (e.g. Steam Deck Game Mode)
			else for (; *list; list++) c->files.push_back(*list);
			c->done.store(true, std::memory_order_release);
		}, &chosen, nullptr, filters, 1, nullptr, false);
		while (!chosen.done.load(std::memory_order_acquire)) { SDL_Event e; while (SDL_PollEvent(&e)) {} SDL_Delay(10); }
		if (chosen.failed) {
			const std::string msg = "There's no file picker here. Put your " + zip + " and " + io_name + " in this folder, then start the game again:\n\n"
									+ dest.string();
			std::error_code ec;
			fs::create_directories(dest, ec);
			message_box(SDL_MESSAGEBOX_INFORMATION, title, msg);
			return false;
		}
		if (chosen.files.empty()) return false;
		const std::string f = chosen.files[0];
		if (!romset::is_game_set(set, f)) {
			note = fs::path(f).filename().string() + " isn't MAME's " + std::string(title) + " set.\n\nChoose your " + zip + ".\n\n" + where;
			continue;
		}
		std::error_code ec;
		fs::create_directories(dest, ec);
		std::string why;
		if (!copy_whole(f, dest / zip, why)) {
			note = "Couldn't copy it into " + dest.string() + ": " + why + "\n\nChoose your " + zip + ".";
			continue;
		}
		const fs::path io = fs::path(f).parent_path() / io_name;    // its neighbour, if any
		if (fs::exists(io, ec) && !copy_whole(io, dest / io_name, why)) {
			note = "Couldn't copy " + std::string(io_name) + " into " + dest.string() + ": " + why + "\n\n" + io_note;
			continue;
		}
		romset::result r = romset::load(set, zips_in(dest));
		if (r.ok) { keep_copy(); out = std::move(r.regions); return true; }
		note = r.error + "\n\n" + io_note + "\n\nChoose " + mame + ".";
	}
#endif
}

// A folder as the player writes it: "~" (or "~/...") is their home folder; quotes around it are
// dropped; a relative one is taken from `base` (settings.ini's folder) or the current folder.
std::string player_folder(std::string f, const std::string &base = std::string())
{
	while (!f.empty() && (f.back() == ' ' || f.back() == '\t')) f.pop_back();
	if (f.size() >= 2 && (f[0] == '"' || f[0] == '\'') && f.back() == f[0]) f = f.substr(1, f.size() - 2);
	if (f.empty()) return f;
	if (f[0] == '~' && (f.size() == 1 || f[1] == '/' || f[1] == '\\')) {
		const char *h = getenv("HOME");
		if (!h || !*h) h = getenv("USERPROFILE");
		if (h && *h) f = std::string(h) + f.substr(1);
	}
	std::filesystem::path p(f);
	std::error_code ec;
	if (p.is_relative()) p = base.empty() ? std::filesystem::absolute(p, ec) : std::filesystem::path(base) / p;
	p = p.lexically_normal();
	if (!p.has_filename() && p.has_relative_path()) p = p.parent_path();   // (no separator at the end)
	return p.string();
}

// The program's folder, with a separator at the end: a Mac app's is the folder the .app is in (SDL's
// base path in an app is its Contents/Resources)
std::string program_folder()
{
	const char *base = SDL_GetBasePath();
	std::string b = base ? base : "";
	const std::string in_app = ".app/Contents/Resources/";
	if (b.size() > in_app.size() && b.compare(b.size() - in_app.size(), in_app.size(), in_app) == 0) {
		b.resize(b.size() - in_app.size());   // (".../Virtua Fighter Recomp")
		b.resize(b.find_last_of('/') + 1);
	}
	return b;
}
// Portable mode, as the player asks for it: a file named portable.txt beside the program, or in the
// folder above it (its name as found, else null). Any contents; "portable" and Windows' portable.txt.txt (a New Text Document
// renamed with its extension hidden) count too.
const char *portable_marker(const std::string &folder)
{
	if (folder.empty()) return nullptr;
	// beside the program, or the folder above it: the download unzips into a folder of its own,
	// and a portable.txt put in the folder it was unzipped to ("the main folder") went unseen
	// (2026-10-16, a player's report). Looked for with SDL (UTF-8 names, as on a drive whose
	// folders have accents), not std::filesystem (Windows' code page there).
	std::string up = folder;
	while (!up.empty() && (up.back() == '/' || up.back() == '\\')) up.pop_back();
	const size_t cut = up.find_last_of("/\\");
	up = cut == std::string::npos ? std::string() : up.substr(0, cut + 1);
	static const char *const NAMES[] = { "portable.txt", "portable", "portable.txt.txt" };
	static const char *const BESIDE[] = { "portable.txt beside the program", "portable beside the program", "portable.txt.txt beside the program" };
	static const char *const ABOVE[] = { "portable.txt in the folder above", "portable in the folder above", "portable.txt.txt in the folder above" };
	for (int above = 0; above < 2; above++) {
		const std::string &dir = above ? up : folder;
		if (dir.empty()) continue;
		for (int k = 0; k < 3; k++) {
			SDL_PathInfo info;
			if (SDL_GetPathInfo((dir + NAMES[k]).c_str(), &info) && info.type == SDL_PATHTYPE_FILE) return above ? ABOVE[k] : BESIDE[k];
		}
	}
	return nullptr;
}

// The menu's files: next to the program in a package, else the source tree's assets/.
std::string find_assets()
{
#ifdef __ANDROID__
	if (const char *base = SDL_GetAndroidInternalStoragePath()) return std::string(base) + "/assets";
#endif
	const char *base = SDL_GetBasePath();
	std::string b = base ? base : "";
	for (std::string d : { b + "assets", b + "../../assets", std::string("assets") })
		if (FILE *f = fopen((d + "/ui/menu.rml").c_str(), "rb")) { fclose(f); return d; }
	return "assets";
}

std::string credits_recording_path()
{
	const std::filesystem::path assets = find_assets();
	const auto packaged = assets / "games/swa/manual-complete-game.inputs";
	std::error_code ec;
	if (std::filesystem::exists(packaged, ec)) return packaged.string();
	return (assets / "../tests/games/swa/recordings/manual-complete-game.inputs").string();
}

bool set_window_icon(SDL_Window *win)
{
#ifdef __ANDROID__
	(void)win;
	return true;   // Android uses the application's icon, not an SDL window icon.
#else
	int w = 0, h = 0, comp = 0;
	const std::string packaged_icon = program_folder() + "icon.png";
	unsigned char *pixels = stbi_load(packaged_icon.c_str(), &w, &h, &comp, 4);
	std::string path = packaged_icon;
	if (!pixels) {
		path = find_assets() + "/games/" + std::string(host_game().name) + "/icon/icon.png";
		pixels = stbi_load(path.c_str(), &w, &h, &comp, 4);
	}
	if (!pixels) {
		fprintf(stderr, "window icon: couldn't load %s: %s\n", path.c_str(), stbi_failure_reason());
		return false;
	}
	if (w <= 0 || h <= 0 || w > INT_MAX / 4) {
		fprintf(stderr, "window icon: invalid image dimensions in %s\n", path.c_str());
		stbi_image_free(pixels);
		return false;
	}
	SDL_Surface *surface = SDL_CreateSurfaceFrom(w, h, SDL_PIXELFORMAT_RGBA32, pixels, w * 4);
	if (!surface) {
		fprintf(stderr, "window icon: couldn't create surface: %s\n", SDL_GetError());
		stbi_image_free(pixels);
		return false;
	}
	const bool ok = SDL_SetWindowIcon(win, surface);
	if (!ok)
		fprintf(stderr, "window icon: couldn't set icon: %s\n", SDL_GetError());
	SDL_DestroySurface(surface);
	stbi_image_free(pixels);
	return ok;
#endif
}

#ifdef M1_NATIVE
struct local_display
{
	~local_display()
	{
		crt_paint.release();
		screen_picture.release();
		for (auto *texture : glass) if (texture) SDL_DestroyTexture(texture);
		if (renderer) SDL_DestroyRenderer(renderer);
		if (window) SDL_DestroyWindow(window);
	}
	SDL_Window *window = nullptr;
	SDL_Renderer *renderer = nullptr;
	window_fullscreen fullscreen;
	crt::Colours crt_paint;
	screen_composite screen_picture;
	bool icon_set = false;
	bool renderer_vulkan = false;
	// A cabinet set up its compositor on this renderer. Then the textures and GPU handles of that cabinet (and the
	// glass and CRT textures above) belong to the renderer, so a cabinet that joins the display must keep it.
	bool compositor_set_up = false;
	int vsync = 0;
	std::array<SDL_Texture *, 5> glass{};
	std::array<int, 5> glass_w{}, glass_h{}, glass_kind{};
};

struct local_cabinet
{
	explicit local_cabinet(model1::regions regions) : machine(std::move(regions)), game(make_game_host()) {}
	~local_cabinet()
	{
		replay_session.reset();
		if (texture) SDL_DestroyTexture(texture);
		compose.set_3d_targets(gpu_textures.data(), 0);
		for (auto *&target : gpu_textures) {
			if (target) SDL_DestroyTexture(target);
			target = nullptr;
		}
		machine.set_gpu3d(nullptr);
		gpu.reset();
		compose.release();
	}
	model1 machine;
	std::unique_ptr<gpu3d> gpu;
	gpu_compose compose;
	model1::gpu_parts parts;
	rec::context runtime;
	std::unique_ptr<game_host> game;
	std::unique_ptr<::replay_session> replay_session;
	model1 *replay_machine = nullptr;
	const race_replay::race_player *replay_player = nullptr;
	settings config;
	std::unique_ptr<host_context> host;
	std::string dir;
	std::string sidecar_path;
	std::shared_ptr<local_display> display;
	SDL_Texture *texture = nullptr;
	std::array<SDL_Texture *, model1::G3_TARGETS> gpu_textures{};
	int texture_w = 0, texture_h = 0;
	uint64_t gpu_wrapped = 0;
	int gpu_texture_w = 0, gpu_texture_h = 0;
	pad_state pad;
	input_service_state service;
	bool settings_dirty = false;
	bool settings_save_failed = false;   // the two-cabinet loop: the last save of the changed settings failed (one message)
	bool gpu_enabled = false, gpu_shared = false, compose_enabled = false, composed = false;
	bool display_guest = false;  // set up on a display that another cabinet set up first
	bool gpu_crashed = false, gpu_retry_pending = false, gpu_marker_owned = false;
	bool replay_active = false;
	size_t replay_audio_cursor = 0;
	int replay_audio_direction = 1;
	bool replay_camera_was = false;
	bool replay_live_was = false, replay_vr_was = false;
	int replay_target_was = 0;
	bool arcade_picture_pending = false;
	int next_arcade_frame = 0;
	std::string gpu_notice;
	uint64_t gpu_failed = 0, replay_gpu_failed = 0;
};

int run_two_cabinets(model1::regions regions, const std::string &data_dir, const std::string &assets,
					 int arg_scale, int arg_aspect, bool interp, cabinet_layout layout, int fullscreen, bool bitmap_fonts)
{
	constexpr int monitor_slot = 4;
	std::array<std::unique_ptr<local_cabinet>, 5> cabinets;
	std::vector<std::unique_ptr<local_cabinet>> retired_cabinets;
	const auto *local_info = the_game().local_multiplayer();
	if (!local_info) {
		fprintf(stderr, "two cabinets: local multiplayer is not supported by %s\n", host_title());
		return 2;
	}
	lan_session lan(the_game().local_lan_config());
	model1_lan network_cabinet;
	uint32_t lan_fingerprint = 2166136261u;
	for (const auto *rom : {&regions.maincpu, &regions.copro_tables, &regions.copro_data, &regions.polygons,
			&regions.sndcpu, &regions.pcm1, &regions.pcm2, &regions.ioboard})
		for (uint8_t byte : *rom) lan_fingerprint = (lan_fingerprint ^ byte) * 16777619u;
	for (const unsigned char byte : std::string(M1_VERSION " " M1_COMMIT))
		lan_fingerprint = (lan_fingerprint ^ byte) * 16777619u;
	fprintf(stderr, "LAN: local game fingerprint %08x\n", lan_fingerprint);
	std::vector<uint8_t> lan_saved_eeprom;
	std::vector<uint8_t> lan_saved_nvram_settings;
	bool lan_leave_requested = false, lan_start_requested = false, lan_open_requested = false;
	bool lan_open_plays_attract = false;
	const bool on_demand = layout != cabinet_layout::windows;
	int cabinet_count = on_demand ? 1 : 2;
	const int max_players = local_info->max_players;
	auto player_name = [](int player) { return "Player " + std::to_string(player + 1); };
	auto local_controls_defaults = [](int player, const control_profile &profile) {
		auto controls = player_controls::defaults(player, profile);
		if (player >= 2) std::fill(std::begin(controls.key), std::end(controls.key), SDL_SCANCODE_UNKNOWN);
		return controls;
	};
	auto instance_count = [&] { return cabinets[monitor_slot] ? 5 : cabinet_count; };
	bool pc_mode = true;
	const bool hidden = getenv("M1_HIDDEN") != nullptr;
	const int quit_after = getenv("M1_QUIT_AFTER") ? atoi(getenv("M1_QUIT_AFTER")) : -1;
	fprintf(stderr, "two cabinets: build %s\n", settings::BUILD);
	rec::hints map;
	const std::string map_path = assets + "/" + std::string(game::get(host_game()).recompiler_map);
	if (!interp && !map.read(map_path)) {
		fprintf(stderr, "two cabinets: could not read recompiler map %s\n", map_path.c_str());
		return 1;
	}
	auto create_cabinet = [&](int p) {
		cabinets[p] = std::make_unique<local_cabinet>(regions);
		auto &c = *cabinets[p];
		if (!c.machine.real_ioboard()) {
			fprintf(stderr, "two cabinets: the Model 1 I/O-board ROM is required for independent controls\n");
			return false;
		}
		c.dir = p == 0 ? data_dir : p == monitor_slot ? data_dir + "/live-monitor" :
			data_dir + "/two-cabinets/" + std::to_string(p + 1);
		std::error_code ec;
		std::filesystem::create_directories(c.dir, ec);
		if (ec) { fprintf(stderr, "two cabinets: cannot create %s: %s\n", c.dir.c_str(), ec.message().c_str()); return false; }
		for (int slot = 0; slot < 2; slot++) c.config.ctl[slot] = player_controls::defaults(slot, c.game->controls());
		c.config.fps = game::get_video(host_game()).default_fps;
		if (getenv("SteamDeck")) { c.config.fullscreen = true; c.config.aspect = 2; }
		// Additional players use controllers or explicitly assigned keys, not duplicate defaults.
		c.config.ctl[0] = local_controls_defaults(p, c.game->controls());
		c.config.load(p == 0 ? data_dir + "/settings.ini" : c.dir + "/settings.ini",
			c.game->controls(), c.game.get());
		if (p != 0) {
			const auto &shared = cabinets[0]->config;
			c.game->load_settings(cabinets[0]->game->shared_display_settings());
			c.config.scale = shared.scale; c.config.aspect = shared.aspect; c.config.fps = shared.fps;
			c.config.aa = shared.aa; c.config.smooth_bg = shared.smooth_bg; c.config.filter = shared.filter;
			c.config.crt_colours = shared.crt_colours;
			c.config.brightness = shared.brightness; c.config.gamma = shared.gamma;
			c.config.renderer3d = shared.renderer3d;
			c.config.graphics = shared.graphics;
			c.config.arcade = shared.arcade;
			c.config.volume = shared.volume; c.config.music = shared.music; c.config.effects = shared.effects;
			c.config.show_fps = shared.show_fps; c.config.timings = shared.timings;
			c.config.fullscreen = shared.fullscreen;
			c.gpu_retry_pending = cabinets[0]->gpu_retry_pending;
		}
		c.config.ctl[1] = {};
		c.config.ctl[1].pad_choice = "none";
		if (p == monitor_slot) {
			for (auto &controls : c.config.ctl) { controls = {}; controls.pad_choice = "none"; }
		}
		if (p == 0) pc_mode = g_pc_mode = !c.config.arcade;
		if (fullscreen >= 0) c.config.fullscreen = fullscreen != 0;
		if (arg_scale) c.config.scale = std::clamp(arg_scale, 1, 6);
		if (arg_aspect >= 0) c.config.aspect = arg_aspect;
		c.machine.set_render_scale(c.config.scale * std::max(1, std::min(c.config.aa, 8 / c.config.scale)));
		c.machine.set_edge_aa(c.config.aa == 0);
		c.machine.set_smooth(c.config.fps != 30);
		c.machine.set_sky_filter(c.config.smooth_bg);
		c.machine.set_aspect(c.config.aspect ? ASPECTS[c.config.aspect] : 4.0f / 3);
		c.machine.enable_sound();
		c.machine.set_volumes(p == 0 ? c.config.music / 100.0f : 0.0f, p == monitor_slot ? 0.0f : c.config.effects / 100.0f);
		auto load_save = [&](const char *name, uint8_t *destination, size_t size, bool eeprom = false) {
			std::string path = c.dir + "/" + name;
			bool exists = std::filesystem::exists(path, ec);
			if (!ec && !exists && p == 0) {
				path = data_dir + "/two-cabinets/1/" + name;
				exists = std::filesystem::exists(path, ec);
			}
			if (ec) {
				fprintf(stderr, "two cabinets: cannot inspect save %s: %s\n", path.c_str(), ec.message().c_str());
				return false;
			}
			if (!exists) {
				if (eeprom) {
					const auto fresh = c.game->new_eeprom(c.machine);
					if (!fresh.empty() && fresh.size() != size) {
						fprintf(stderr, "two cabinets: invalid default EEPROM size for cabinet %d\n", p + 1);
						return false;
					}
					if (!fresh.empty()) memcpy(destination, fresh.data(), size);
				}
				return true;
			}
			if (!load_blob(path, destination, size)) {
				fprintf(stderr, "two cabinets: could not read save %s (expected %zu bytes)\n", path.c_str(), size);
				return false;
			}
			return true;
		};
		if (!load_save("nvram.sav", c.machine.nvram().data(), c.machine.nvram().size()) ||
			!load_save(c.machine.real_ioboard() ? "eeprom_93c46.sav" : "eeprom.sav",
				c.machine.eeprom(), model1::EEPROM_SIZE, true)) return false;
		c.host = std::make_unique<host_context>(host_context{
			c.machine, c.dir, assets, pc_mode, [&c] { c.settings_dirty = true; }, {}, {}, {}});
		c.host->link_player = p == monitor_slot ? 3 : cabinet_count > 1 ? (p ? 2 : 1) : 0;
		c.host->standalone_cabinet = cabinet_count == 1 && p != monitor_slot;
		c.host->race_replay_enabled = c.game->replay() != nullptr;
		c.game->start(*c.host);
		if (!load_additional_saves(*c.game, c.dir, p == 0 ? data_dir + "/two-cabinets/1" : ""))
			return false;
		if (*c.game->save_sidecar_name()) {
			c.sidecar_path = c.dir + "/" + c.game->save_sidecar_name();
			const bool exists = std::filesystem::exists(c.sidecar_path, ec);
			if (ec) {
				fprintf(stderr, "two cabinets: cannot inspect save %s: %s\n", c.sidecar_path.c_str(), ec.message().c_str());
				return false;
			}
			if (exists) {
				std::ifstream input(c.sidecar_path, std::ios::binary);
				if (!input) {
					fprintf(stderr, "two cabinets: cannot read save %s\n", c.sidecar_path.c_str());
					return false;
				}
				std::string contents((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
				if (input.bad()) {
					fprintf(stderr, "two cabinets: error reading save %s\n", c.sidecar_path.c_str());
					return false;
				}
				c.game->load_sidecar(contents);
			}
		}
		c.game->set_picture_shape(ASPECTS[c.config.aspect]);
		c.game->before_boot();
		c.game->play_style_changed();
		load_backgrounds(c.machine, assets + "/games/" + std::string(host_game().name) + "/backgrounds");
		load_backgrounds(c.machine, c.dir + "/backgrounds");
		if (!interp) {
			c.runtime.attach(c.machine.cpu(), host_game().name);
			rec::native_stats stats;
			if (!rec::build_native(c.machine.maincpu_rom(), map, &stats)) {
				fprintf(stderr, "two cabinets: could not compile cabinet %d\n", p + 1);
				return false;
			}
			fprintf(stderr, "two cabinets: cabinet %d compiled %zu functions (%zu KB)\n", p + 1, stats.functions, stats.code_bytes / 1024);
			c.machine.run_cpu = [&c](int n) { c.runtime.run(n); };
			c.host->restart_cpu_runtime = [&c] { c.runtime.reset_run_state(); };
		}
		if (cabinet_count == 1 && p == 0) return true;
		// A fresh EEPROM must initialize standalone before a master can wait for this peer.
		c.host->standalone_cabinet = true;
		c.game->booted();
		bool initialized = false;
		for (int attempt = 0; attempt < 3; attempt++) {
			c.game->begin_local_boot();
			c.machine.reset();
			if (!interp) c.runtime.attach(c.machine.cpu(), host_game().name);
			c.machine.forget_camera();
			c.machine.set_drawing(false);
			for (int frame = 0; frame < 900 && !c.game->local_boot_complete(c.machine); frame++) c.machine.run_frame();
			if (!c.game->local_boot_complete(c.machine)) break;
			if (!c.game->booted()) { initialized = true; break; }
		}
		c.machine.set_drawing(true);
		c.machine.m_audio_out.clear();
		if (!initialized) { fprintf(stderr, "two cabinets: could not initialize cabinet %d standalone\n", p + 1); return false; }
		c.host->standalone_cabinet = false;
		c.game->booted();
		return true;
	};
	for (int p = 0; p < cabinet_count; p++) if (!create_cabinet(p)) return 1;
	auto make_pair = [&]() {
		std::array<model1 *, 4> players{};
		for (int p = 0; p < cabinet_count; p++) players[p] = &cabinets[p]->machine;
		auto session = cabinets[0]->game->make_local_link(std::span(players.data(), cabinet_count),
			cabinets[monitor_slot] ? &cabinets[monitor_slot]->machine : nullptr);
		if (!session) fprintf(stderr, "two cabinets: %s did not provide a local link implementation\n", host_title());
		return session;
	};
	std::unique_ptr<local_cabinet_link> pair;
	if (cabinet_count == 2) {
		pair = make_pair();
		if (!pair) return 1;
	}
	int paired_racers = pair ? cabinet_count : 0;
	for (int p = 1; p < cabinet_count; p++)
		cabinets[p]->game->sync_shared_settings(cabinets[0]->machine);
	const bool trace_attract = getenv("M1_ATTRACT_TRACE") != nullptr;
	std::array<int, 5> trace_phase{-1, -1, -1, -1, -1};
	std::array<uint32_t, 5> trace_camera{};
	auto run_frame = [&] {
		if (network_cabinet.active()) network_cabinet.run_frame(cabinets[0]->machine);
		else if (pair) pair->run_frame();
		else cabinets[0]->machine.run_frame();
		for (auto &c : retired_cabinets) c->machine.m_audio_out.clear();
		if (trace_attract)
			for (int p = 0; p < instance_count(); p++) {
				if (!cabinets[p]) continue;
				auto &m = cabinets[p]->machine;
				const int phase = cabinets[p]->game->local_status(m).phase;
				if (phase != trace_phase[p] || m.camera() != trace_camera[p]) {
					fprintf(stderr, "attract trace: frame=%llu cabinet=%d phase=%02x mode=%u camera=%08x\n",
						(unsigned long long)m.frame_number(), p + 1, phase, m.game_mode(), m.camera());
					trace_phase[p] = phase;
					trace_camera[p] = m.camera();
				}
			}
	};
	auto boot = [&] {
		for (int p = 0; p < instance_count(); p++) {
			if (!cabinets[p]) continue;
			auto &c = cabinets[p];
			c->game->booted();   // Apply a saved cabinet role before boot can wait for its old link.
			c->game->begin_local_boot();
			std::fill_n(c->machine.m_inputs, 3, uint8_t(0xff));
			c->machine.reset();
			if (!interp) c->runtime.attach(c->machine.cpu(), host_game().name);
			c->machine.forget_camera();
			c->machine.set_drawing(false);
		}
		bool complete = false;
		for (int f = 0; f < 900; f++) {
			run_frame();
			complete = true;
			for (int p = 0; p < instance_count(); p++)
				if (cabinets[p] && !cabinets[p]->game->local_boot_complete(cabinets[p]->machine))
					complete = false;
			if (complete) break;
		}
		for (int p = 0; p < instance_count(); p++) {
			if (!cabinets[p]) continue;
			auto &c = cabinets[p];
			c->machine.set_drawing(true);
			c->machine.m_audio_out.clear();
		}
		if (!complete)
			for (int p = 0; p < instance_count(); p++) if (cabinets[p]) {
				const auto status = cabinets[p]->game->local_status(cabinets[p]->machine);
				fprintf(stderr, "two cabinets: cabinet %d boot incomplete (phase=%u role=%u participants=%u)\n",
					p + 1, status.phase, status.role, status.participants);
			}
		return complete;
	};
	if (!boot()) { fprintf(stderr, "two cabinets: initial boot did not complete\n"); return 1; }
	bool reboot = false;
	for (int p = 0; p < cabinet_count; p++) reboot = cabinets[p]->game->booted() || reboot;
	if (reboot && !boot()) {
		fprintf(stderr, "two cabinets: linked boot did not complete\n");
		return 1;
	}
	auto show_arcade_boot = [&] {
		if (pc_mode) return;
		for (int p = 0; p < instance_count(); p++) {
			if (!cabinets[p]) continue;
			auto &c = *cabinets[p];
			c.machine.reset();
			if (!interp) c.runtime.attach(c.machine.cpu(), host_game().name);
			c.machine.forget_camera();
			c.machine.m_audio_out.clear();
		}
	};
	show_arcade_boot();
	SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
	if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
		fprintf(stderr, "two cabinets: SDL initialization: %s\n", SDL_GetError());
		return 1;
	}
	// The cabinets and their SDL resources must be destroyed before SDL_Quit.
	struct sdl_cleanup {
		std::array<std::unique_ptr<local_cabinet>, 5> &cabinets;
		std::vector<std::unique_ptr<local_cabinet>> &retired;
		std::unique_ptr<local_cabinet_link> &pair;
		~sdl_cleanup() { pair.reset(); retired.clear(); for (auto &c : cabinets) c.reset(); SDL_Quit(); }
	} cleanup{cabinets, retired_cabinets, pair};
	std::unique_ptr<SDL_AudioStream, decltype(&SDL_DestroyAudioStream)> audio(nullptr, SDL_DestroyAudioStream);
	audio_recovery sound_recovery;
	const SDL_AudioSpec sound_spec{SDL_AUDIO_S16, 2, m1audio::OUT_RATE};
	if (SDL_InitSubSystem(SDL_INIT_AUDIO)) {
		SDL_AudioSpec spec{SDL_AUDIO_S16, 2, m1audio::OUT_RATE};
		audio.reset(SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr));
		if (audio) {
			SDL_SetAudioStreamGain(audio.get(), hidden ? 0 : 1);
			SDL_ResumeAudioStreamDevice(audio.get());
		} else fprintf(stderr, "two cabinets: no audio: %s\n", SDL_GetError());
	} else fprintf(stderr, "two cabinets: no audio: %s\n", SDL_GetError());
	auto prepare_gpu = [&](local_cabinet &c) {
		if (!c.config.renderer3d || c.gpu_marker_owned) return true;
		const std::string path = c.dir + "/gpu-start.crashed";
		std::error_code ec;
		const bool exists = std::filesystem::exists(path, ec);
		if (ec) { fprintf(stderr, "two cabinets: GPU marker: %s\n", ec.message().c_str()); return false; }
		if (exists) {
			size_t size = 0;
			void *data = SDL_LoadFile(path.c_str(), &size);
			if (!data) { fprintf(stderr, "two cabinets: read GPU marker: %s\n", SDL_GetError()); return false; }
			const std::string build(static_cast<const char *>(data), size);
			SDL_free(data);
			if (build == settings::BUILD) {
#if M1_GPU3D_SDL && defined(_WIN32)
				if (!getenv("SDL_GPU_DRIVER") && !c.config.graphics && gpu3d_prefer_vulkan()) {
					c.config.graphics = 1;
					if (!c.config.save(c.dir + "/settings.ini", *c.game)) return false;
					fprintf(stderr, "two cabinets: Vulkan crashed; trying Direct3D 12\n");
				} else
#endif
				{
					c.gpu_crashed = true;
					c.gpu_notice = "The graphics driver closed the game while starting the GPU. Drawing on the CPU. "
						"Choose Display > 3D renderer to retry on the next launch.";
					fprintf(stderr, "two cabinets: %s\n", c.gpu_notice.c_str());
					return true;
				}
			} else fprintf(stderr, "two cabinets: an older build's GPU marker; retrying with this build\n");
		}
		c.gpu_marker_owned = write_marker(path, settings::BUILD);
		return c.gpu_marker_owned;
	};
	auto finish_gpu_start = [&](local_cabinet &c) {
		if (!c.gpu_marker_owned) return true;
		if (!SDL_RemovePath((c.dir + "/gpu-start.crashed").c_str())) {
			fprintf(stderr, "two cabinets: remove GPU marker: %s\n", SDL_GetError());
			return false;
		}
		c.gpu_marker_owned = false;
		return true;
	};
	for (int p = 0; p < cabinet_count; p++) {
		auto &c = *cabinets[p];
		if (p && layout != cabinet_layout::windows) { c.display = cabinets[0]->display; continue; }
		c.display = std::make_shared<local_display>();
		const bool split = layout != cabinet_layout::windows;
		const std::string title = split ? host_window_title() :
			std::string(host_window_title()) + " - Cabinet " + std::to_string(p + 1) + " (P/Esc pause both, F3 reset both)";
		const float default_aspect = layout == cabinet_layout::side_by_side ? 8.0f / 3.0f : 4.0f / 3.0f;
		const auto size = initial_window_size(c.config.scale, ASPECTS[c.config.aspect], default_aspect, split);
		const bool start_fullscreen = fullscreen > 0 || (fullscreen < 0 && c.config.fullscreen);
		c.display->window = SDL_CreateWindow(title.c_str(), size.x, size.y, SDL_WINDOW_RESIZABLE |
			(split ? SDL_WINDOW_HIGH_PIXEL_DENSITY : 0) | (hidden ? SDL_WINDOW_HIDDEN : 0) |
			window_fullscreen::creation_flags(start_fullscreen));
		if (!c.display->window) { fprintf(stderr, "two cabinets: window: %s\n", SDL_GetError()); return 1; }
		if (window_fullscreen::borderless && start_fullscreen &&
			!c.display->fullscreen.set(c.display->window, true)) {
			fprintf(stderr, "two cabinets: initial fullscreen: %s\n", SDL_GetError());
			return 1;
		}
		c.display->icon_set = set_window_icon(c.display->window);
		if (!prepare_gpu(c)) return 1;
		if (c.gpu_crashed && !getenv("SDL_RENDER_DRIVER"))
			c.display->renderer = SDL_CreateRenderer(c.display->window, "software");
#if M1_GPU3D_SDL
		else if (c.config.renderer3d && !getenv("SDL_RENDER_DRIVER") && !getenv("M1_NO_GPU_RENDERER")) {
			const bool vulkan_first = !getenv("SDL_GPU_DRIVER") && !c.config.graphics && gpu3d_prefer_vulkan();
			if (vulkan_first) {
				SDL_SetHint(SDL_HINT_GPU_DRIVER, "vulkan");
				c.display->renderer = SDL_CreateRenderer(c.display->window, "gpu");
				c.display->renderer_vulkan = c.display->renderer != nullptr;
				if (c.display->renderer)
					fprintf(stderr, "two cabinets: SDL's gpu renderer: Vulkan (Windows, first): started\n");
				SDL_ResetHint(SDL_HINT_GPU_DRIVER);
			}
			if (!c.display->renderer) c.display->renderer = SDL_CreateRenderer(c.display->window, "gpu");
			if (!c.display->renderer)
				fprintf(stderr, "two cabinets: SDL's gpu renderer unavailable (%s); trying SDL's usual renderer\n", SDL_GetError());
		}
#endif
		if (!c.display->renderer) c.display->renderer = SDL_CreateRenderer(c.display->window, nullptr);
		if (!c.display->renderer) { fprintf(stderr, "two cabinets: renderer: %s\n", SDL_GetError()); return 1; }
		// One refresh wait per loop, even when the cabinets have separate windows.
		if (!SDL_SetRenderVSync(c.display->renderer, p == 0 ? 1 : 0))
			fprintf(stderr, "two cabinets: could not set cabinet %d vsync: %s\n", p + 1, SDL_GetError());
		c.display->vsync = p == 0 ? 1 : 0;
		int vsync = 0;
		if (!SDL_GetRenderVSync(c.display->renderer, &vsync))
			fprintf(stderr, "two cabinets: could not read cabinet %d vsync: %s\n", p + 1, SDL_GetError());
		else fprintf(stderr, "two cabinets: cabinet %d vsync %d\n", p + 1, vsync);
	}
	auto setup_composition = [&](local_cabinet &c) {
		c.display_guest = c.display->compositor_set_up;
		auto check = [&] {
			// testing: M1_TEST_FAIL_COMPOSE, the compositor of a cabinet that joins a display fails
			if (c.display_guest && getenv("M1_TEST_FAIL_COMPOSE")) return false;
			if (getenv("M1_CPU_2D") || !c.compose.init(c.display->renderer)) return false;
			std::string why;
			if (c.compose.self_check(why)) return true;
			fprintf(stderr, "two cabinets: compositor rejected %s (%s)\n",
				SDL_GetRendererName(c.display->renderer) ? SDL_GetRendererName(c.display->renderer) : "renderer",
				why.c_str());
			return false;
		};
		c.compose_enabled = check();
		if (!c.compose_enabled && c.display_guest) {
			// Never replace a renderer that another cabinet uses: its resources would go with it.
			c.compose.release();
			if (!getenv("M1_CPU_2D"))
				fprintf(stderr, "two cabinets: the compositor failed on a shared display; the joining cabinet keeps "
					"its renderer and draws on the CPU\n");
		}
#if M1_GPU3D_SDL
		if (!c.compose_enabled && !c.display_guest && c.display->renderer_vulkan &&
			!getenv("SDL_GPU_DRIVER") && !getenv("M1_CPU_2D")) {
			c.compose.release();
			SDL_DestroyRenderer(c.display->renderer);
			SDL_SetHint(SDL_HINT_GPU_DRIVER, "direct3d12");
			c.display->renderer = SDL_CreateRenderer(c.display->window, "gpu");
			SDL_ResetHint(SDL_HINT_GPU_DRIVER);
			if (!c.display->renderer) c.display->renderer = SDL_CreateRenderer(c.display->window, nullptr);
			c.display->renderer_vulkan = false;
			if (c.display->renderer) SDL_SetRenderVSync(c.display->renderer, c.display->vsync);
			c.compose_enabled = c.display->renderer && check();
		}
		if (!c.compose_enabled && !c.display_guest && c.display->renderer && SDL_GetRendererName(c.display->renderer) &&
			!strcmp(SDL_GetRendererName(c.display->renderer), "gpu") && !getenv("M1_CPU_2D")) {
			c.compose.release();
			SDL_DestroyRenderer(c.display->renderer);
			c.display->renderer = SDL_CreateRenderer(c.display->window, nullptr);
			if (!c.display->renderer) {
				fprintf(stderr, "two cabinets: compositor fallback renderer: %s\n", SDL_GetError());
				return false;
			}
			SDL_SetRenderVSync(c.display->renderer, c.display->vsync);
			c.compose_enabled = check();
		}
#endif
		if (c.compose_enabled) {
			fprintf(stderr, "two cabinets: pictures put together on the GPU (renderer: %s)\n",
				SDL_GetRendererName(c.display->renderer) ? SDL_GetRendererName(c.display->renderer) : "?");
			if (c.compose.init_edge()) c.machine.set_gpu_edge(true);
		} else if (getenv("M1_CPU_2D"))
			fprintf(stderr, "two cabinets: pictures drawn on the CPU (M1_CPU_2D)\n");
		else fprintf(stderr, "two cabinets: pictures drawn on the CPU (renderer can't compose them)\n");
		if (c.display->renderer) c.display->compositor_set_up = true;
		return c.display->renderer != nullptr;
	};
	for (int p = 0; p < cabinet_count; p++)
		if (!setup_composition(*cabinets[p])) return 1;
	auto unwrap_gpu_targets = [&](local_cabinet &c) {
		c.compose.set_3d_targets(c.gpu_textures.data(), 0);
		for (auto *&target : c.gpu_textures) {
			if (target) SDL_DestroyTexture(target);
			target = nullptr;
		}
		c.gpu_wrapped = 0;
		c.gpu_texture_w = c.gpu_texture_h = 0;
	};
	auto configure_3d = [&](local_cabinet &c, int requested) {
		unwrap_gpu_targets(c);
		c.machine.set_gpu3d(nullptr);
		c.machine.set_gpu3d_on(false);
		c.machine.set_gpu3d_target(false);
		c.gpu.reset();
		c.gpu_enabled = false;
		c.gpu_shared = false;
		if (!requested) { c.gpu_notice.clear(); return true; }
		if (c.display_guest && !c.compose_enabled) {
			// Without the compositor the 3D needs a GPU device of its own, and the GPU renderer crashed in the
			// driver when that device was destroyed. On a shared display the 3D stays on the CPU.
			c.gpu_notice.clear();
			fprintf(stderr, "two cabinets: cabinet %s 3D renderer: CPU (shared display, no compositor)\n", c.dir.c_str());
			return true;
		}
		if (c.gpu_retry_pending) return true;
		if (!prepare_gpu(c)) return false;
		if (c.gpu_crashed) return true;
		c.gpu_notice.clear();
		auto check = [&] {
			if (!c.gpu) return false;
			c.machine.set_gpu3d(c.gpu.get());
			c.machine.m_gpu3d_chosen = requested == 1;
			if (!check_gpu_picture(c.machine, *c.gpu, c.gpu_shared)) {
				c.machine.set_gpu3d(nullptr);
				c.gpu.reset();
				return false;
			}
			// Match the single-cabinet host: readback timing can overestimate hardware GPU cost.
			c.gpu_enabled = requested == 1 || !c.gpu->software();
			return true;
		};
		bool checked = false;
#if M1_GPU3D_METAL
		if (c.compose_enabled && SDL_GetRendererName(c.display->renderer) &&
			!strcmp(SDL_GetRendererName(c.display->renderer), "metal")) {
			c.gpu = gpu3d_create_metal_layer(SDL_GetRenderMetalLayer(c.display->renderer));
			checked = check();
		}
		if (!checked) { c.gpu = gpu3d_create_metal(); checked = check(); }
#elif M1_GPU3D_SDL
		const bool vulkan_first = !getenv("SDL_GPU_DRIVER") && !c.config.graphics && gpu3d_prefer_vulkan();
		if (c.compose_enabled && SDL_GetRendererName(c.display->renderer) &&
			!strcmp(SDL_GetRendererName(c.display->renderer), "gpu") && !getenv("M1_G3_OWN_DEVICE")) {
			auto *device = SDL_GetGPURendererDevice(c.display->renderer);
			if (device) {
				c.gpu = gpu3d_create_sdlgpu_on(device);
				c.gpu_shared = c.gpu != nullptr;
				checked = check();
				if (!checked) c.gpu_shared = false;
			}
		}
		if (vulkan_first) {
			if (!checked) {
				c.gpu = gpu3d_create_sdlgpu("vulkan");
				checked = check();
			}
			if (!checked) fprintf(stderr, "two cabinets: Vulkan failed startup or its picture check; trying Direct3D 12\n");
		}
		if (!checked) {
			c.gpu = gpu3d_create_sdlgpu(
#ifdef _WIN32
				!getenv("SDL_GPU_DRIVER") ? "direct3d12" :
#endif
				nullptr);
			checked = check();
		}
#endif
		if (!finish_gpu_start(c)) return false;
		if (!checked) {
			c.gpu_notice = "The GPU is unavailable or failed its picture check. Drawing on the CPU. "
				"Updating the graphics driver may help; the next launch tries again.";
			fprintf(stderr, "two cabinets: %s\n", c.gpu_notice.c_str());
			c.machine.set_gpu3d(nullptr);
			c.gpu.reset();
			c.gpu_shared = false;
			return true;
		}
#if M1_GPU3D_SDL
		c.machine.m_gpu3d_verify = 3;
#endif
		if (requested == 2 && !c.gpu_enabled) {
			fprintf(stderr, "two cabinets: Auto chose CPU for %s (its GPU is drawn on the CPU)\n", c.dir.c_str());
			c.machine.set_gpu3d(nullptr);
			c.gpu.reset();
			c.gpu_shared = false;
		}
		c.machine.set_gpu3d_on(c.gpu_enabled);
		c.machine.set_gpu3d_target(c.gpu_shared && c.compose_enabled);
		c.gpu_failed = c.machine.m_g3.failed;
		fprintf(stderr, "two cabinets: cabinet %s 3D renderer: %s\n", c.dir.c_str(),
			c.gpu_enabled ? c.gpu->name() : "CPU (Auto)");
		if (c.gpu_shared && c.compose_enabled)
			fprintf(stderr, "two cabinets: cabinet %s 3D draws directly into renderer textures\n", c.dir.c_str());
		return true;
	};
	auto prepare_gpu_targets = [&](local_cabinet &c) {
		if (!c.gpu || !c.gpu_shared || !c.compose_enabled || !c.machine.gpu3d_target()) return;
		const int w = c.machine.frame_w(), h = c.machine.frame_h();
		if (c.gpu_textures[0] && c.gpu_texture_w == w && c.gpu_texture_h == h &&
			c.gpu_wrapped == c.gpu->targets_made()) return;
		unwrap_gpu_targets(c);
		bool ok = c.gpu->make_targets(w, h, model1::G3_TARGETS);
		for (int i = 0; ok && i < model1::G3_TARGETS; i++) {
			SDL_PropertiesID properties = SDL_CreateProperties();
			if (!properties) { ok = false; break; }
			ok = SDL_SetNumberProperty(properties, SDL_PROP_TEXTURE_CREATE_FORMAT_NUMBER, SDL_PIXELFORMAT_ABGR8888) &&
				SDL_SetNumberProperty(properties, SDL_PROP_TEXTURE_CREATE_ACCESS_NUMBER, SDL_TEXTUREACCESS_STATIC) &&
				SDL_SetNumberProperty(properties, SDL_PROP_TEXTURE_CREATE_WIDTH_NUMBER, w) &&
				SDL_SetNumberProperty(properties, SDL_PROP_TEXTURE_CREATE_HEIGHT_NUMBER, h) &&
				SDL_SetPointerProperty(properties, SDL_PROP_TEXTURE_CREATE_GPU_TEXTURE_POINTER, c.gpu->target_handle(i));
			if (ok) c.gpu_textures[i] = SDL_CreateTextureWithProperties(c.display->renderer, properties);
			SDL_DestroyProperties(properties);
			ok = ok && c.gpu_textures[i] != nullptr;
		}
		if (ok) ok = c.compose.set_3d_targets(c.gpu_textures.data(), model1::G3_TARGETS);
		if (!ok) {
			fprintf(stderr, "two cabinets: no %dx%d renderer textures for the GPU's 3D (%s); using readback\n",
				w, h, SDL_GetError());
			unwrap_gpu_targets(c);
			c.machine.set_gpu3d_target(false);
			c.gpu_shared = false;
			return;
		}
		c.gpu_wrapped = c.gpu->targets_made();
		c.gpu_texture_w = w;
		c.gpu_texture_h = h;
	};
	for (int p = 0; p < cabinet_count; p++)
		if (!configure_3d(*cabinets[p], cabinets[p]->config.renderer3d)) return 1;
	auto monitor_above = [&] {
		return cabinets[monitor_slot] && cabinets[monitor_slot]->display == cabinets[0]->display;
	};
	auto monitor_display = [&] {
		if (!cabinets[monitor_slot]) return true;
		auto &c = *cabinets[monitor_slot];
		const bool shared = (cabinets[0]->config.live_monitor == 1 || cabinet_count == 3) &&
			layout != cabinet_layout::windows;
		if (c.display && (c.display == cabinets[0]->display) == shared) return true;
		if (c.gpu) configure_3d(c, 0);
		c.compose.release();
		c.compose_enabled = false;
		c.machine.set_gpu_edge(false);
		c.composed = false;
		if (c.texture) { SDL_DestroyTexture(c.texture); c.texture = nullptr; }
		if (shared) c.display = cabinets[0]->display;
		else {
			c.display = std::make_shared<local_display>();
			const std::string title = std::string(host_window_title()) + " - Live Monitor";
			const auto size = initial_window_size(c.config.scale, ASPECTS[c.config.aspect], 4.0f / 3.0f, true);
			c.display->window = SDL_CreateWindow(title.c_str(), size.x, size.y,
				SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | (hidden ? SDL_WINDOW_HIDDEN : 0));
			if (!c.display->window) { fprintf(stderr, "Live Monitor: window: %s\n", SDL_GetError()); return false; }
			c.display->icon_set = set_window_icon(c.display->window);
#if M1_GPU3D_SDL
			if (c.config.renderer3d && !getenv("SDL_RENDER_DRIVER") && !getenv("M1_NO_GPU_RENDERER"))
			{
				const bool vulkan_first = !getenv("SDL_GPU_DRIVER") && !c.config.graphics && gpu3d_prefer_vulkan();
				if (vulkan_first) {
					SDL_SetHint(SDL_HINT_GPU_DRIVER, "vulkan");
					c.display->renderer = SDL_CreateRenderer(c.display->window, "gpu");
					SDL_ResetHint(SDL_HINT_GPU_DRIVER);
				}
				if (!c.display->renderer) c.display->renderer = SDL_CreateRenderer(c.display->window, "gpu");
			}
#endif
			if (!c.display->renderer) c.display->renderer = SDL_CreateRenderer(c.display->window, nullptr);
			if (!c.display->renderer || !SDL_SetRenderVSync(c.display->renderer, 0)) {
				fprintf(stderr, "Live Monitor: renderer: %s\n", SDL_GetError());
				return false;
			}
		}
		if (!setup_composition(c)) return false;
		if (!configure_3d(c, c.config.renderer3d)) return false;
		fprintf(stderr, "Live Monitor: %s, player audio only (monitor muted)\n", shared ? "above players" : "spectator window");
		return true;
	};
	auto sync_monitor = [&] {
		const bool wanted = local_info->live_monitor && cabinet_count < 4 && cabinets[0]->config.live_monitor != 0;
		const bool rebuild = !retired_cabinets.empty() || wanted != bool(cabinets[monitor_slot]) ||
			(pair ? paired_racers != cabinet_count : cabinet_count > 1 || wanted);
		// Rebuild the transport when racers join or leave, even if the monitor stays enabled.
		if (rebuild) { pair.reset(); retired_cabinets.clear(); }
		if (wanted != bool(cabinets[monitor_slot])) {
			if (wanted) {
				if (!create_cabinet(monitor_slot)) return false;
				cabinets[monitor_slot]->game->sync_shared_settings(cabinets[0]->machine);
			} else cabinets[monitor_slot].reset();
		}
		cabinets[0]->host->link_player = cabinet_count > 1 || wanted ? 1 : 0;
		cabinets[0]->host->standalone_cabinet = cabinet_count == 1 && !wanted;
		if (rebuild && (cabinet_count > 1 || wanted)) {
			pair = make_pair();
			if (!pair) return false;
		}
		paired_racers = pair ? cabinet_count : 0;
		return monitor_display();
	};
	if (!sync_monitor()) return 1;
	if (cabinets[monitor_slot] && !boot()) { fprintf(stderr, "Live Monitor: initial linked boot failed\n"); return 1; }
	auto draw_filter = [&](SDL_Renderer *renderer, int player, SDL_Rect viewport, float aspect) {
		const int kind = cabinets[player]->config.filter;
		if (!kind) return true;
		const SDL_FRect dst = screen_filter_rect(cabinet_picture_rect(viewport, aspect));
		const int w = int(dst.w), h = int(dst.h);
		if (w < 1 || h < 1) return true;
		auto &display = *cabinets[player]->display;
		auto *&glass = display.glass[player];
		if (!glass || w != display.glass_w[player] || h != display.glass_h[player] ||
			kind != display.glass_kind[player]) {
			if (glass) SDL_DestroyTexture(glass);
			glass = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, w, h);
			if (!glass) {
				fprintf(stderr, "two cabinets: screen filter texture: %s\n", SDL_GetError());
				return false;
			}
			display.glass_w[player] = w;
			display.glass_h[player] = h;
			display.glass_kind[player] = kind;
			const bool crt = kind == 2;
			const float per_line = h / 384.0f;
			const float depth = (crt ? 0.45f : 0.6f) *
				std::clamp((per_line - 1.5f) / 1.5f, 0.0f, 1.0f);
			const int period = std::max(1, int(std::lround(per_line)));
			std::vector<float> rows(h);
			for (int y = 0; y < h; y++) {
				const float f = period == 2 ? float(y % 2) * 0.5f :
					(float(y % period) + 0.5f) / float(period);
				rows[y] = 1 - depth * (1 - std::sin(f * 3.14159265f));
			}
			auto glass_at = [&](int x, int y, float rgb[3]) {
				rgb[0] = rgb[1] = rgb[2] = rows[y];
				if (!crt) return;
				for (int c = 0; c < 3; c++) if (c != x % 3) rgb[c] *= 0.78f;
				const float dx = (x + 0.5f) / w * 2 - 1, dy = (y + 0.5f) / h * 2 - 1;
				const float d = std::min(1.0f, (dx * dx + dy * dy) / 2);
				for (int c = 0; c < 3; c++) rgb[c] *= 1 - 0.22f * d * d;
			};
			const SDL_BlendMode times2 = SDL_ComposeCustomBlendMode(SDL_BLENDFACTOR_DST_COLOR,
				SDL_BLENDFACTOR_SRC_COLOR, SDL_BLENDOPERATION_ADD, SDL_BLENDFACTOR_ZERO,
				SDL_BLENDFACTOR_ONE, SDL_BLENDOPERATION_ADD);
			const bool doubled = SDL_SetTextureBlendMode(glass, times2);
			if (!doubled && !SDL_SetTextureBlendMode(glass, SDL_BLENDMODE_MOD)) {
				fprintf(stderr, "two cabinets: screen filter blend mode: %s\n", SDL_GetError());
				SDL_DestroyTexture(glass);
				glass = nullptr;
				return false;
			}
			float gain = 1;
			if (doubled) {
				double sum = 0;
				int count = 0;
				for (int y = 0; y < h; y += 3)
					for (int x = 0; x < w; x += 7) {
						float v[3];
						glass_at(x, y, v);
						sum += v[0] + v[1] + v[2];
						count += 3;
					}
				gain = std::min(1.4f, float(count / sum));
			}
			const float scale = 255 * gain / (doubled ? 2 : 1);
			std::vector<uint32_t> pixels(size_t(w) * h);
			parallel_rows(h, [&](int y0, int y1) {
				for (int y = y0; y < y1; y++)
					for (int x = 0; x < w; x++) {
						float v[3];
						glass_at(x, y, v);
						uint32_t c[3];
						for (int i = 0; i < 3; i++)
							c[i] = uint32_t(std::min(255.0f, v[i] * scale + 0.5f));
						pixels[size_t(y) * w + x] = 0xff000000u | c[0] << 16 | c[1] << 8 | c[2];
					}
			}, 4);
			if (!SDL_UpdateTexture(glass, nullptr, pixels.data(), w * 4) ||
				!SDL_SetTextureScaleMode(glass, SDL_SCALEMODE_NEAREST)) {
				fprintf(stderr, "two cabinets: screen filter upload: %s\n", SDL_GetError());
				SDL_DestroyTexture(glass);
				glass = nullptr;
				return false;
			}
		}
		if (!SDL_RenderTexture(renderer, glass, nullptr, &dst)) {
			fprintf(stderr, "two cabinets: screen filter draw: %s\n", SDL_GetError());
			return false;
		}
		return true;
	};
	if (layout != cabinet_layout::windows)
		fprintf(stderr, "two cabinets: on-demand split-screen %s, one cabinet running\n",
			layout == cabinet_layout::side_by_side ? "side-by-side" : "top-bottom");
	SDL_Gamepad *pads[4]{};
	std::array<settings, 4> waiting_config;
	std::array<player_controls, 4> bindings{};
	bindings[0] = cabinets[0]->config.ctl[0];
	for (int p = 1; p < max_players; p++) {
		auto waiting_game = make_game_host();
		waiting_config[p].ctl[0] = local_controls_defaults(p, waiting_game->controls());
		waiting_config[p].load(data_dir + "/two-cabinets/" + std::to_string(p + 1) + "/settings.ini",
			waiting_game->controls(), waiting_game.get());
		bindings[p] = p < cabinet_count ? cabinets[p]->config.ctl[0] : waiting_config[p].ctl[0];
	}
	for (int p = max_players; p < 4; p++) bindings[p].pad_choice = "none";
	std::array<SDL_JoystickID, 4> claimed_pads{};
#ifdef __ANDROID__
	SDL_JoystickID touch_pad_id = android_touch_update();
	struct touch_cleanup {
		~touch_cleanup() { android_touch_shutdown(); }
	} touch_guard;
	bool touch_menu_open = false;
	bool touch_replay_open = false;
	std::optional<bool> touch_pc_mode;
#else
	constexpr SDL_JoystickID touch_pad_id = 0;
#endif
	auto open_local_pads = [&] {
#ifdef __ANDROID__
		auto preferred = claimed_pads;
		if (touch_pad_id) preferred[0] = touch_pad_id;
		return refresh_gamepad_slots(pads, bindings.data(), false, preferred);
#else
		return refresh_gamepad_slots(pads, bindings.data(), false, claimed_pads);
#endif
	};
	auto pad_binding = [&](int player, int action) {
#ifdef __ANDROID__
		if (player == 0 && touch_pad_id && pads[0] && SDL_GetGamepadID(pads[0]) == touch_pad_id)
			return player_controls::defaults(0, cabinets[0]->game->controls()).pad[action];
#endif
		return bindings[player].pad[action];
	};
	struct pad_cleanup {
		SDL_Gamepad **pads;
		std::array<SDL_JoystickID, 4> test_pads{};
		SDL_Joystick *test_joystick = nullptr;
		SDL_Gamepad *test_gamepad = nullptr;
		~pad_cleanup()
		{
			for (int p = 0; p < 4; p++) if (pads[p]) SDL_CloseGamepad(pads[p]);
			if (test_gamepad) SDL_CloseGamepad(test_gamepad);
			if (test_joystick) SDL_CloseJoystick(test_joystick);
			for (auto id : test_pads)
				if (id && !SDL_DetachVirtualJoystick(id))
					fprintf(stderr, "two cabinets: detach test controller: %s\n", SDL_GetError());
		}
	} close_pads{pads};
	open_local_pads();
	uint64_t next_pad_scan = SDL_GetTicks() + 1000;
	game_menu join_overlay;
	if (on_demand) {
		if (!join_overlay.init(cabinets[0]->display->window, cabinets[0]->display->renderer, assets,
			cabinets[0]->game->replay_wheel_image(),
			bitmap_fonts ? cabinets[0]->game->menu_titles() : menu_title_images{})) {
			fprintf(stderr, "two cabinets: could not initialize join overlay from %s\n", assets.c_str());
			return 1;
		}
		join_overlay.set_footer(host_display_app_name() + " " + M1_VERSION + (*M1_DATE ? std::string(" \u00b7 ") + M1_DATE : ""));
	}
	bool running = true, paused = false, menu_failed = false;
	std::array<uint64_t, 5> next_picture{};
	lan_picture_grace lan_picture_wait;
	bool shape_restart = false;
	bool join_pending = false, join_start_was = false;
	bool player1_started = !on_demand;
	const bool trace_input = getenv("M1_INPUT_TRACE") != nullptr;
	SDL_JoystickID queued_controller = 0;
	std::array<SDL_JoystickID, 4> joined_controllers{};
	const SDL_JoystickID test_controller = SDL_JoystickID(0x7ffffffe);
	if (!join_overlay.ready() && on_demand) {
		fprintf(stderr, "two cabinets: settings menu unavailable because its UI assets could not be loaded\n");
	}
	auto wrap_choice = [](int value, int count) { return (value % count + count) % count; };
	auto apply_shared_settings = [&] {
		for (int p = 0; p < instance_count(); p++) {
			if (!cabinets[p]) continue;
			auto &c = *cabinets[p];
			if (p == monitor_slot) {
				const auto &source = cabinets[0]->config;
				c.config.scale = source.scale; c.config.aa = source.aa; c.config.fps = source.fps;
				c.config.filter = source.filter; c.config.smooth_bg = source.smooth_bg;
			}
			c.machine.set_render_scale(c.config.scale * std::max(1, std::min(c.config.aa, 8 / c.config.scale)));
			c.machine.set_edge_aa(c.config.aa == 0);
			c.machine.set_smooth(c.config.fps != 30);
			c.machine.set_sky_filter(c.config.smooth_bg);
			c.machine.set_volumes(p == 0 ? c.config.music / 100.0f : 0.0f, p == monitor_slot ? 0.0f : c.config.effects / 100.0f);
			c.settings_dirty = true;
		}
		next_picture = {};
		if (audio) SDL_ClearAudioStream(audio.get());
	};
	auto back_item = [&] { return menu_item{ "Back", "Return to the previous menu.", {}, {}, [&] { join_overlay.pop(); } }; };
	int service_menu_player = -1;
	auto connect_game_menu = [&](int player) {
		auto &context = *cabinets[player]->host;
		context.push_page = [&](menu_page page) { join_overlay.push(std::move(page)); };
		context.back_item = back_item;
		context.replace_page = [&](menu_page page, int selected) { join_overlay.replace(std::move(page), selected); };
		context.capture = [&](const std::string &hint, std::function<bool(const SDL_Event &)> input,
			std::function<void()> cancel) { join_overlay.capture(hint, std::move(input), std::move(cancel)); };
		context.refresh_menu = [&] { join_overlay.refresh(); };
		context.service_menu = [&, player] {
			service_menu_player = player;
			join_overlay.close();
		};
	};
	for (int p = 0; p < cabinet_count; p++) connect_game_menu(p);
	auto sync_display_settings = [&] {
		const auto shared = cabinets[0]->game->shared_display_settings();
		for (int p = 1; p < instance_count(); p++) {
			if (!cabinets[p]) continue;
			cabinets[p]->game->load_settings(shared);
			cabinets[p]->settings_dirty = true;
		}
	};
	auto set_shape = [&](int aspect) {
		for (int p = 0; p < instance_count(); p++) {
			if (!cabinets[p]) continue;
			cabinets[p]->config.aspect = aspect;
			shape_restart = cabinets[p]->game->set_picture_shape(ASPECTS[aspect]) || shape_restart;
		}
		apply_shared_settings();
	};
	auto free_camera_machine = [&](int p) -> model1& {
		auto &cabinet = *cabinets[p];
		return cabinet.replay_active && cabinet.replay_machine ? *cabinet.replay_machine : cabinet.machine;
	};
	display_frame_trace display_trace;
	auto set_fullscreen = [&](bool enabled) {
		display_trace.arm();
		log_display_state(enabled ? "enter fullscreen: request" : "leave fullscreen: request",
			cabinets[0]->display->window, cabinets[0]->display->renderer);
		if (!cabinets[0]->display->fullscreen.set(cabinets[0]->display->window, enabled)) {
			fprintf(stderr, "two cabinets: fullscreen: %s\n", SDL_GetError());
			fflush(stderr);
			return false;
		}
		log_display_state("fullscreen change returned", cabinets[0]->display->window,
			cabinets[0]->display->renderer);
		for (int p = 0; p < cabinet_count; p++) {
			cabinets[p]->config.fullscreen = enabled;
			cabinets[p]->settings_dirty = true;
		}
		next_picture = {};
		return true;
	};
	auto set_free_camera = [&](bool enabled) {
		for (int p = 0; p < instance_count(); p++) {
			if (!cabinets[p]) continue;
			auto &camera = free_camera_machine(p);
			camera.set_free_cam(enabled);
			camera.redraw();
		}
		next_picture = {};
		join_overlay.toast(enabled ? "Free camera on (WASD, Q/E, arrow keys; R resets)" : "Free camera off");
	};
	auto fullscreen_key = [&](const SDL_KeyboardEvent &key) {
		if (key.scancode == SDL_SCANCODE_F11 ||
			(key.scancode == SDL_SCANCODE_RETURN && (key.mod & SDL_KMOD_ALT))) return true;
		if (key.scancode != SDL_SCANCODE_F || (key.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI))) return false;
		for (const auto &binding : bindings)
			for (auto assigned : binding.key) if (assigned == SDL_SCANCODE_F) return false;
		return true;
	};
	bool monitor_change_requested = false;
	auto display_page = [&] {
		display_menu_actions actions;
		bool replay_active = false, racing = false;
		for (int p = 0; p < cabinet_count; ++p) {
			replay_active |= cabinets[p]->replay_active;
			racing |= cabinets[p]->game->in_active_race();
		}
		actions.push_page = [&](menu_page page) { join_overlay.push(std::move(page)); };
		actions.back_item = back_item;
		actions.picture_shape_help = cabinets[0]->game->picture_shape_help();
		actions.render_scale = [&] { return std::to_string(cabinets[0]->config.scale) + "x"; };
		actions.change_render_scale = [&](int direction) {
			for (int p = 0; p < cabinet_count; p++)
				cabinets[p]->config.scale = std::clamp(cabinets[p]->config.scale + direction, 1, 6);
			apply_shared_settings();
		};
		actions.antialiasing = [&] {
			const int aa = cabinets[0]->config.aa;
			return aa == 0 ? std::string("Low") : aa == 1 ? std::string("Off") : std::to_string(aa) + "x";
		};
		actions.change_antialiasing = [&](int direction) {
			constexpr int values[] = {1, 0, 2, 3};
			int index = 0;
			while (index < 3 && values[index] != cabinets[0]->config.aa) ++index;
			const int aa = values[wrap_choice(index + direction, 4)];
			for (int p = 0; p < cabinet_count; p++) cabinets[p]->config.aa = aa;
			apply_shared_settings();
		};
		actions.renderer = [&] {
			const auto &c = *cabinets[0];
			if (c.gpu_crashed) return std::string("CPU (GPU crashed: choose to retry)");
			if (c.gpu_retry_pending)
				return c.config.renderer3d == 2 ? std::string("Auto (next launch)") :
					c.config.renderer3d == 1 ? std::string("GPU (next launch)") : std::string("CPU");
			if (c.config.renderer3d == 0) return std::string("CPU");
			if (c.config.renderer3d == 1)
				return c.gpu_enabled ? std::string("GPU (") + c.gpu->name() + ")" : std::string("GPU (CPU fallback)");
			return c.gpu_enabled ? std::string("Auto (GPU)") : std::string("Auto (CPU)");
		};
		actions.change_renderer = [&](int direction) {
			bool retry = false;
			for (int p = 0; p < instance_count(); p++) if (cabinets[p]) retry = retry || cabinets[p]->gpu_crashed;
			if (retry) {
				for (int p = 0; p < instance_count(); p++) {
					if (!cabinets[p]) continue;
					auto &c = *cabinets[p];
					std::error_code ec;
					std::filesystem::remove(c.dir + "/gpu-start.crashed", ec);
					if (ec) { fprintf(stderr, "two cabinets: clear GPU marker: %s\n", ec.message().c_str()); menu_failed = true; return; }
					c.gpu_crashed = false;
					c.gpu_retry_pending = true;
					c.gpu_notice.clear();
				}
				join_overlay.toast("GPU retry scheduled for the next launch.");
				return;
			}
			const int renderer = wrap_choice(cabinets[0]->config.renderer3d + direction, 3);
			for (int p = 0; p < instance_count(); p++) {
				if (!cabinets[p]) continue;
				cabinets[p]->config.renderer3d = renderer;
				if (!configure_3d(*cabinets[p], renderer)) { menu_failed = true; return; }
				cabinets[p]->settings_dirty = true;
			}
			next_picture = {};
		};
#ifdef _WIN32
		actions.has_graphics_driver = true;
		actions.graphics_driver = [&] { return cabinets[0]->config.graphics ? "Direct3D 12" : "Auto (Vulkan first)"; };
		actions.change_graphics_driver = [&](int) {
			const int graphics = !cabinets[0]->config.graphics;
			for (int p = 0; p < instance_count(); p++) {
				if (!cabinets[p]) continue;
				auto &c = *cabinets[p];
				c.config.graphics = graphics;
				c.settings_dirty = true;
				std::error_code ec;
				std::filesystem::remove(c.dir + "/gpu-start.crashed", ec);
				if (ec) { fprintf(stderr, "two cabinets: clear GPU marker: %s\n", ec.message().c_str()); menu_failed = true; return; }
				c.gpu_retry_pending = c.gpu_retry_pending || c.gpu_crashed;
				c.gpu_crashed = false;
				c.gpu_notice.clear();
			}
			join_overlay.toast("Graphics driver change takes effect on the next launch.");
		};
#endif
		actions.picture_shape = [&] {
			const int aspect = cabinets[0]->config.aspect;
			return std::string(aspect ? ASPECT_NAMES[std::clamp(aspect, 0, N_ASPECTS - 1)] : "Fit window");
		};
		actions.change_picture_shape = [&](int direction) {
			set_shape(wrap_choice(cabinets[0]->config.aspect + direction, N_ASPECTS));
		};
		actions.frame_rate = [&] { return std::to_string(cabinets[0]->config.fps) + " FPS"; };
		actions.change_frame_rate = [&](int direction) {
			constexpr int rates[] = {30, 60, 120};
			const int index = cabinets[0]->config.fps == 30 ? 0 : cabinets[0]->config.fps == 60 ? 1 : 2;
			const int fps = rates[wrap_choice(index + direction, 3)];
			for (int p = 0; p < cabinet_count; p++) cabinets[p]->config.fps = fps;
			apply_shared_settings();
		};
		actions.fullscreen = [&] {
			return std::string(cabinets[0]->display->fullscreen.active(cabinets[0]->display->window) ? "On" : "Off");
		};
		actions.change_fullscreen = [&](int) {
			const bool enabled = !cabinets[0]->display->fullscreen.active(cabinets[0]->display->window);
			set_fullscreen(enabled);
		};
		if (local_info->live_monitor && !replay_active && !racing) actions.live_monitor = menu_item{"Live Monitor",
			"Off, above the players, or a spectator window. Works with up to three players; with three, the shared monitor is top left. "
			"Enabling/disabling restarts the linked session. Player audio only; the monitor is muted and has no controls.",
			[&] {
				if (cabinet_count == 4) return std::string("Unavailable with 4 players");
				static const char *names[] = {"Off", "Above players", "Spectator window"};
				return std::string(names[cabinets[0]->config.live_monitor]);
			},
			[&](int direction) {
				if (cabinet_count == 4) {
					join_overlay.toast("Live Monitor is unavailable with four players.");
					return;
				}
				if (lan.role() != LAN_OFF) {
					join_overlay.toast("Leave LAN before enabling the Live Monitor.");
					return;
				}
				cabinets[0]->config.live_monitor = wrap_choice(cabinets[0]->config.live_monitor + direction, 3);
				cabinets[0]->settings_dirty = true;
				monitor_change_requested = true;
			}};
		actions.background_filter = [&] { return std::string(cabinets[0]->config.smooth_bg ? "Smooth" : "Off"); };
		actions.change_background_filter = [&](int) {
			const bool enabled = !cabinets[0]->config.smooth_bg;
			for (int p = 0; p < cabinet_count; p++) cabinets[p]->config.smooth_bg = enabled;
			apply_shared_settings();
		};
		actions.screen_filter = [&] {
			static const char *names[] = {"Off", "Scanlines", "CRT"};
			return std::string(names[std::clamp(cabinets[0]->config.filter, 0, 2)]);
		};
		actions.change_screen_filter = [&](int direction) {
			const int filter = wrap_choice(cabinets[0]->config.filter + direction, 3);
			for (int p = 0; p < instance_count(); p++) {
				if (!cabinets[p]) continue;
				cabinets[p]->config.filter = filter;
				cabinets[p]->settings_dirty = true;
			}
		};
		actions.crt_colours = [&] {
			const auto &c = *cabinets[0];
			return std::string(crt::PRESETS[c.config.crt_colours].name) +
				(c.display->crt_paint.failed() && (c.config.crt_colours || c.config.brightness != 100 || c.config.gamma != 100)
					? " (not with this renderer)" : "");
		};
		actions.change_crt_colours = [&](int direction) {
			const int choice = wrap_choice(cabinets[0]->config.crt_colours + direction, crt::N_PRESETS);
			for (int p = 0; p < instance_count(); p++) {
				if (!cabinets[p]) continue;
				cabinets[p]->config.crt_colours = choice;
				cabinets[p]->settings_dirty = true;
			}
		};
		actions.brightness = [&] {
			const auto &c = *cabinets[0];
			return std::to_string(c.config.brightness) + "%" +
				(c.display->crt_paint.failed() && (c.config.crt_colours || c.config.brightness != 100 || c.config.gamma != 100)
					? " (not with this renderer)" : "");
		};
		actions.change_brightness = [&](int direction) {
			const int value = std::clamp(cabinets[0]->config.brightness + 5 * direction, crt::BRIGHT_MIN, crt::BRIGHT_MAX);
			for (int p = 0; p < instance_count(); p++) {
				if (!cabinets[p]) continue;
				cabinets[p]->config.brightness = value;
				cabinets[p]->settings_dirty = true;
			}
		};
		actions.gamma = [&] {
			const auto &c = *cabinets[0];
			return std::to_string(c.config.gamma) + "%" +
				(c.display->crt_paint.failed() && (c.config.crt_colours || c.config.brightness != 100 || c.config.gamma != 100)
					? " (not with this renderer)" : "");
		};
		actions.change_gamma = [&](int direction) {
			const int value = std::clamp(cabinets[0]->config.gamma + 5 * direction, crt::GAMMA_MIN, crt::GAMMA_MAX);
			for (int p = 0; p < instance_count(); p++) {
				if (!cabinets[p]) continue;
				cabinets[p]->config.gamma = value;
				cabinets[p]->settings_dirty = true;
			}
		};
		actions.show_fps = [&] { return std::string(cabinets[0]->config.show_fps ? "On" : "Off"); };
		actions.change_show_fps = [&](int) {
			const bool enabled = !cabinets[0]->config.show_fps;
			for (int p = 0; p < cabinet_count; p++) cabinets[p]->config.show_fps = enabled;
			if (!enabled) join_overlay.set_fps("");
			apply_shared_settings();
		};
		actions.free_camera = [&] { return std::string(free_camera_machine(0).free_cam() ? "On" : "Off"); };
		actions.change_free_camera = [&](int) {
			set_free_camera(!free_camera_machine(0).free_cam());
			join_overlay.refresh();
		};
		actions.has_graphics_driver =
#ifdef _WIN32
			true;
#else
			false;
#endif
		const game::video_traits *video = game::get_definition(host_game()).video;
		actions.has_background_filter = video && !video->skies.empty();
		actions.has_show_fps = true;
		actions.has_free_camera = true;
		auto add_game_items = [&](std::vector<menu_item> items) {
			for (auto &item : items) {
				if (item.change) {
					auto change = item.change;
					item.change = [&, change](int direction) {
						change(direction);
						sync_display_settings();
						next_picture = {};
					};
				}
			}
			return items;
		};
		actions.picture_items = add_game_items(cabinets[0]->game->display_picture_menu_items());
		actions.quality_items = add_game_items(cabinets[0]->game->display_quality_menu_items());
		return make_display_menu(std::move(actions));
	};
	auto sound_page = [&] {
		menu_page page{"Sound", local_info->live_monitor ? "Live Monitor is always muted. Only player audio is mixed." : "", {}};
		page.items.push_back({"Volume", "Overall game volume.",
			[&] { return std::to_string(cabinets[0]->config.volume) + "%"; },
			[&](int direction) {
				const int volume = std::clamp(cabinets[0]->config.volume + direction * 10, 0, 100);
				for (int p = 0; p < cabinet_count; p++) cabinets[p]->config.volume = volume;
				apply_shared_settings();
			}});
		page.items.push_back({"Music", "Music volume; only one cabinet supplies music.",
			[&] { return std::to_string(cabinets[0]->config.music) + "%"; },
			[&](int direction) {
				const int volume = std::clamp(cabinets[0]->config.music + direction * 10, 0, 100);
				for (int p = 0; p < cabinet_count; p++) cabinets[p]->config.music = volume;
				apply_shared_settings();
			}});
		page.items.push_back({"Effects and voices", "Volume for effects and voices from all players.",
			[&] { return std::to_string(cabinets[0]->config.effects) + "%"; },
			[&](int direction) {
				const int volume = std::clamp(cabinets[0]->config.effects + direction * 10, 0, 100);
				for (int p = 0; p < cabinet_count; p++) cabinets[p]->config.effects = volume;
				apply_shared_settings();
			}});
		if (cabinet_count == 1) {
			for (auto &item : cabinets[0]->game->sound_menu_items()) page.items.push_back(std::move(item));
		} else {
			for (int p = 0; p < cabinet_count; p++)
				if (!cabinets[p]->game->sound_menu_items().empty())
					page.items.push_back({player_name(p), "This player's sound settings.", {}, {},
						[&, p] {
							menu_page player_page{player_name(p) + " sound", "",
								cabinets[p]->game->sound_menu_items()};
							player_page.items.push_back(back_item());
							join_overlay.push(std::move(player_page));
						}});
		}
		page.items.push_back(back_item());
		return page;
	};
	const control_profile &controls = cabinets[0]->game->controls();
	auto pad_name = [&](int player) {
		const auto &choice = bindings[player].pad_choice;
		if (choice == "none") return std::string("None");
		if (choice == "auto") {
			const char *name = pads[player] ? SDL_GetGamepadName(pads[player]) : nullptr;
			return name && *name ? std::string("Any pad: ") + name : "Any pad (none connected)";
		}
		if (pads[player]) {
			const char *name = SDL_GetGamepadName(pads[player]);
			if (gamepad_guid(SDL_GetGamepadID(pads[player])) == choice)
				return name && *name ? std::string(name) : "Chosen pad";
		}
		return std::string("Chosen pad (not connected)");
	};
	auto controls_changed = [&](int player) {
		if (player < cabinet_count) {
			cabinets[player]->config.ctl[0] = bindings[player];
			cabinets[player]->settings_dirty = true;
		}
		open_local_pads();
		join_overlay.refresh();
		return true;
	};
	auto cycle_pad = [&](int player, int direction) {
		std::vector<std::string> choices{"auto"};
		int count = 0;
		SDL_JoystickID *ids = SDL_GetGamepads(&count);
		if (!ids) {
			fprintf(stderr, "two cabinets: could not enumerate controllers: %s\n", SDL_GetError());
			return;
		}
		for (int i = 0; i < count; i++) choices.push_back(gamepad_guid(ids[i]));
		SDL_free(ids);
		choices.push_back("none");
		auto it = std::find(choices.begin(), choices.end(), bindings[player].pad_choice);
		const int index = it == choices.end() ? 0 : int(it - choices.begin());
		bindings[player].pad_choice = choices[wrap_choice(index + direction, int(choices.size()))];
		const auto &choice = bindings[player].pad_choice;
		for (int p = 0; p < max_players; p++)
			if (p != player && choice != "auto" && choice != "none" && bindings[p].pad_choice == choice)
				bindings[p].pad_choice = "auto";
		claimed_pads = {};
		controls_changed(player);
		for (int p = 0; p < max_players; p++) if (p != player) controls_changed(p);
	};
	auto keyboard_page = [&](int player) {
		menu_page page{player_name(player) + " keyboard", "", {}};
		for (int action = 0; action < C_COUNT; action++) {
			if (!controls.visible(action)) continue;
			page.items.push_back({controls.label(action),
				"Select, then press the key to use. Delete clears it. Esc keeps the current binding.",
				[&, player, action] {
					const auto key = bindings[player].key[action];
					return key == SDL_SCANCODE_UNKNOWN ? std::string("-") : SDL_GetScancodeName(key);
				}, {},
				[&, player, action] {
					join_overlay.capture(std::string("Press a key for ") + controls.label(action) +
						" (" + player_name(player) + ")." +
						" Backspace or Delete clears it; Esc keeps it.",
						[&, player, action](const SDL_Event &event) {
							if (event.type != SDL_EVENT_KEY_DOWN) return false;
							const SDL_Scancode key = event.key.scancode == SDL_SCANCODE_BACKSPACE ||
								event.key.scancode == SDL_SCANCODE_DELETE ? SDL_SCANCODE_UNKNOWN : event.key.scancode;
							static const SDL_Scancode reserved[] = {
								SDL_SCANCODE_P, SDL_SCANCODE_TAB, SDL_SCANCODE_F3, SDL_SCANCODE_F5,
								SDL_SCANCODE_F6, SDL_SCANCODE_F9, SDL_SCANCODE_F11,
								SDL_SCANCODE_F12, SDL_SCANCODE_SPACE
							};
							for (const auto keycode : reserved) if (key == keycode) return false;
							for (const auto &system_key : SYS_KEYS) if (key == system_key.key) return false;
							if (key != SDL_SCANCODE_UNKNOWN)
								for (auto &other : bindings)
									for (auto &assigned : other.key)
										if (assigned == key) assigned = SDL_SCANCODE_UNKNOWN;
							bindings[player].key[action] = key;
							for (int p = 0; p < max_players; p++) if (!controls_changed(p)) return false;
							return true;
						});
				}, false,
				[&, player, action] {
					bindings[player].key[action] = SDL_SCANCODE_UNKNOWN;
					controls_changed(player);
				}});
		}
		page.items.push_back(back_item());
		return page;
	};
	auto pad_buttons_page = [&](int player) {
		menu_page page{player_name(player) + " pad buttons", "", {}};
		for (int action : controls.pad_actions) {
			if (!controls.visible(action)) continue;
			page.items.push_back({controls.label(action),
				"Select, then press a controller button or trigger. Y or Delete clears it.",
				[&, player, action] { return player_controls::pad_label(bindings[player].pad[action]); }, {},
				[&, player, action] {
					join_overlay.capture(std::string("Press a controller button for ") + controls.label(action) +
						" (" + player_name(player) + "). Delete clears it; Esc keeps it.",
						[&, player, action](const SDL_Event &event) {
							int code = PAD_NONE;
							if (event.type == SDL_EVENT_KEY_DOWN) {
								if (event.key.scancode != SDL_SCANCODE_DELETE &&
									event.key.scancode != SDL_SCANCODE_BACKSPACE) return false;
							} else if (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
								if (event.gbutton.button == SDL_GAMEPAD_BUTTON_BACK && action < C_COIN) return true;
								code = event.gbutton.button;
							} else if (event.type == SDL_EVENT_GAMEPAD_AXIS_MOTION &&
								event.gaxis.value > 16000 &&
								(event.gaxis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER ||
								 event.gaxis.axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER)) {
								code = event.gaxis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER ? PAD_LT : PAD_RT;
							} else return false;
							for (int other : controls.pad_actions)
								if (bindings[player].pad[other] == code) bindings[player].pad[other] = PAD_NONE;
							bindings[player].pad[action] = code;
							return controls_changed(player);
						});
				}, false,
				[&, player, action] {
					bindings[player].pad[action] = PAD_NONE;
					controls_changed(player);
				}});
		}
		page.items.push_back(back_item());
		return page;
	};
	auto analog_axes_page = [&](int player) {
		const auto &io = game::get_io_profile(controls.title);
		menu_page page{player_name(player) + " analog axes", "", {}};
		if (controls.steering_curve)
			page.items.push_back({"Steering curve",
				"Arcade keeps the original response. Standard (default) softens small stick movements, ramps keyboard/D-pad steering up and back to center, and progressively limits steering range and sudden changes as speed rises. Pedals and course/initials selection are unchanged.",
				[&, player] { return bindings[player].standard_steering ? "Standard" : "Arcade"; },
				[&, player](int direction) {
					if (direction % 2) bindings[player].standard_steering = !bindings[player].standard_steering;
					controls_changed(player);
				}});
		for (size_t channel = 0; channel < io.analog_controls.size(); channel++) {
			if (io.analog_controls[channel].empty()) continue;
			page.items.push_back({std::string(io.analog_controls[channel]), "Select and move a stick axis or squeeze a trigger.",
				[&, player, channel] {
					return player_controls::axis_label(bindings[player].analog_axis[channel]);
				}, {},
				[&, player, channel] {
					join_overlay.capture("Move the desired stick axis or squeeze a trigger. Esc keeps the current binding.",
						[&, player, channel](const SDL_Event &event) {
							if (event.type == SDL_EVENT_KEY_DOWN) {
								if (event.key.scancode != SDL_SCANCODE_DELETE &&
									event.key.scancode != SDL_SCANCODE_BACKSPACE) return false;
								bindings[player].analog_axis[channel] = game::host_axis::none;
								return controls_changed(player);
							}
							if (event.type != SDL_EVENT_GAMEPAD_AXIS_MOTION) return false;
							const auto axis = player_controls::axis_from_event(
								static_cast<SDL_GamepadAxis>(event.gaxis.axis));
							if (axis == game::host_axis::none) return false;
							const bool trigger = axis == game::host_axis::left_trigger ||
								axis == game::host_axis::right_trigger;
							if (trigger ? event.gaxis.value < 16000 : std::abs(int(event.gaxis.value)) < 16000)
								return false;
							for (size_t other = 0; other < bindings[player].analog_axis.size(); other++)
								if (other != channel && bindings[player].analog_axis[other] == axis)
									bindings[player].analog_axis[other] = game::host_axis::none;
							bindings[player].analog_axis[channel] = axis;
							return controls_changed(player);
						});
				}, false,
				[&, player, channel] {
					bindings[player].analog_axis[channel] = game::host_axis::none;
					controls_changed(player);
				}});
		}
		page.items.push_back(back_item());
		return page;
	};
	auto player_controls_page = [&](int player) {
		menu_page page{player_name(player), "", {}};
		page.items.push_back({"Controller", "Choose any free controller, a specific controller, or none.",
			[&, player] { return pad_name(player); },
			[&, player](int direction) { cycle_pad(player, direction); }});
		page.items.push_back({"Keyboard", "Change this player's keyboard bindings.", {}, {},
			[&, player] { join_overlay.push(keyboard_page(player)); }});
		page.items.push_back({"Pad buttons", "Change this player's controller buttons.", {}, {},
			[&, player] { join_overlay.push(pad_buttons_page(player)); }});
		const auto &io = game::get_io_profile(controls.title);
		const bool has_analog = std::any_of(io.analog_controls.begin(), io.analog_controls.end(),
			[](std::string_view name) { return !name.empty(); });
		if (has_analog)
			page.items.push_back({"Analog axes", local_info->analog_help, {}, {},
				[&, player] { join_overlay.push(analog_axes_page(player)); }});
		page.items.push_back({"Reset to defaults", "Restore this player's original controller and keyboard bindings.", {}, {},
			[&, player] {
				bindings[player] = local_controls_defaults(player, controls);
				for (const auto key : bindings[player].key)
					if (key != SDL_SCANCODE_UNKNOWN)
						for (int p = 0; p < max_players; p++) if (p != player)
							for (auto &assigned : bindings[p].key)
								if (assigned == key) assigned = SDL_SCANCODE_UNKNOWN;
				for (int p = 0; p < max_players; p++) controls_changed(p);
			}});
		page.items.push_back(back_item());
		return page;
	};
	auto controls_page = [&] {
		menu_page page{"Controls", "", {}};
		for (int p = 0; p < max_players; p++)
			page.items.push_back({player_name(p), "This player's controller, keys, buttons and axes.",
				[&, p] { return pad_name(p); }, {}, [&, p] { join_overlay.push(player_controls_page(p)); }});
		page.items.push_back({"Swap controllers", "Swap Player 1 and Player 2's connected controllers.", {}, {},
			[&] {
				std::swap(bindings[0].pad_choice, bindings[1].pad_choice);
				std::swap(pads[0], pads[1]);
				for (int p = 0; p < 2; p++)
					claimed_pads[p] = pads[p] ? SDL_GetGamepadID(pads[p]) : 0;
				if (joined_controllers[1]) joined_controllers[1] = claimed_pads[1];
				if (queued_controller && cabinet_count == 1) queued_controller = claimed_pads[1];
				controls_changed(0);
				controls_changed(1);
			}});
		page.items.push_back(back_item());
		return page;
	};
	bool game_reset_requested = false;
	bool remove_player2_requested = false;
	bool play_style_restart = false;
	std::array<bool, 5> code_restart{};
	auto cabinet_game_page = [&](int player) {
		auto &c = *cabinets[player];
		menu_page page{player_name(player) + " game", "", c.game->cabinet_game_menu_items()};
		page.items.push_back(back_item());
		return page;
	};
	auto game_page = [&] {
		menu_page page{"Game", cabinet_count == 1 ? "" : local_info->shared_game_help, {}};
		if (lan.in_room()) {
			page.note = "Leave the LAN room before changing game settings.";
			page.items.push_back(back_item());
			return page;
		}
		if (cabinets[0]->game->has_play_style()) page.items.push_back({"Play style",
			"PC skips the boot screen and uses free play. Arcade shows the boot screen and uses coins. "
			"Changing this restarts all active players together, keeping the local session.",
			[&] { return pc_mode ? "PC" : "Arcade"; },
			[&](int) {
				for (int p = 0; p < cabinet_count; p++) cabinets[p]->game->keep_arcade_settings();
				pc_mode = g_pc_mode = !pc_mode;
				for (int p = 0; p < cabinet_count; p++) {
					cabinets[p]->config.arcade = !pc_mode;
					cabinets[p]->settings_dirty = true;
					cabinets[p]->game->play_style_changed();
				}
				play_style_restart = game_reset_requested = true;
				join_overlay.close();
			}});
		if (cabinet_count == 1) {
			for (auto &item : cabinets[0]->game->game_menu_items())
				page.items.push_back(std::move(item));
		} else {
			for (int player = 0; player < cabinet_count; player++) {
				if (cabinets[player]->game->cabinet_game_menu_items().empty()) continue;
				page.items.push_back({player_name(player),
					local_info->cabinet_game_help, {}, {},
					[&, player] { join_overlay.push(cabinet_game_page(player)); }});
			}
			for (auto &item : cabinets[0]->game->shared_game_menu_items())
				page.items.push_back(std::move(item));
		}
		if (cabinets[0]->game->has_reset_game_menu())
			page.items.push_back({"Reset game", "Restart the active cabinets, keeping all players and their settings.",
				{}, {}, [&] { game_reset_requested = true; join_overlay.close(); }});
		page.items.push_back(back_item());
		return page;
	};
	const int configured_lan_capacity = the_game().local_lan_config().max_devices;
	const int lan_capacity = configured_lan_capacity ? configured_lan_capacity : LAN_DEVICES;
	const bool lan_two_players = lan_capacity == 2;
	auto &lan_name = cabinets[0]->config.lan_name;
	lan_name_editor name_editor;
	bool editing_lan_name = false, invalid_lan_input = false;
	std::string lan_name_error;
	auto persist_lan_name = [&](const std::string &name) {
		auto &c = *cabinets[0];
		const std::string old = c.config.lan_name;
		c.config.lan_name = name;
		c.config.ctl[0] = bindings[0];
		if (c.config.save(data_dir + "/settings.ini", *c.game)) return true;
		c.config.lan_name = old;
		lan_name_error = "Could not save your LAN name. Check the settings folder.";
		return false;
	};
	auto ensure_lan_name = [&] {
		if (!lan_name.empty()) return true;
		const std::string generated = std::string(lan_two_players ? "PILOT-" : "RACER-") + std::to_string(SDL_rand(10000));
		if (persist_lan_name(generated)) return true;
		lan.fail(lan_name_error);
		return false;
	};
	auto lan_eligible = [&] {
		if (!pc_mode || cabinet_count != 1 || cabinets[monitor_slot] || join_pending) {
			join_overlay.toast(local_info->live_monitor ?
				"LAN needs PC play, one local player and Live Monitor off." :
				"LAN needs PC play and one local player.");
			return false;
		}
		if (!cabinets[0]->game->can_join_local_cabinet()) {
			join_overlay.toast("Finish the current game before joining a LAN room.");
			return false;
		}
		return true;
	};
	auto lan_page = [&] {
		menu_page page{"LAN", lan_two_players ? "Two computers on the same local network; one player on each." :
			"Two to four computers on the same local network; one racer on each.", {}};
		if (!lan.error().empty()) page.items.push_back({lan.error(), "", {}, {}, {}, true});
		if (network_cabinet.active()) {
			page.items.push_back({network_cabinet.running() ? (lan_two_players ? "Linked game" : "Linked race") : "Preparing linked cabinets",
				"Only the host can pause. Resume counts down 3, 2, 1.", {}, {}, {}, true});
		}
		if (lan.in_room()) {
			for (const auto &member : lan.members()) {
				const std::string state = member.own ? " (you)" : !member.heard ? " (waiting)" :
					member.status == 1 ? " (ready)" : " (busy)";
				page.items.push_back({std::string(member.name) + state, "", {}, {}, {}, true});
			}
			if (lan.hosting() && !network_cabinet.active())
				page.items.push_back({lan_two_players ? "Start linked game" : "Start linked race",
					lan_two_players ? "Two players, both ready. Start the linked session, then press Start to play." :
					"Two to four racers, all ready. Start the linked session, then use Start to race.",
					{}, {}, [&] { lan_start_requested = true; }});
			else if (!network_cabinet.active())
				page.items.push_back({"Waiting for host to start", "", {}, {}, {}, true});
			page.items.push_back({"Leave room", lan_two_players ? "End the linked game and return to solo play." :
				"End the linked race and return to solo play.", {}, {},
				[&] { lan_leave_requested = true; }});
		} else if (lan.role() == LAN_JOINING) {
			page.items.push_back({"Joining room...", "", {}, {}, {}, true});
			page.items.push_back({"Cancel", "", {}, {}, [&] { lan_leave_requested = true; }});
		} else {
			page.items.push_back({"Create room", "Other computers on this network can find your room automatically.", {}, {}, [&] {
				if (lan_eligible() && ensure_lan_name() && lan.open(lan_name)) { lan.clear_error(); lan.host(); }
			}});
			page.items.push_back({"Find rooms", "Search this local network. No IP address is needed.", {}, {}, [&] {
				if (lan_eligible() && ensure_lan_name() && lan.open(lan_name)) { lan.clear_error(); lan.search(); }
			}});
			if (lan.role() == LAN_SEARCHING) {
				auto rooms = lan.rooms();
				std::sort(rooms.begin(), rooms.end(), [](const auto &a, const auto &b) { return a.room < b.room; });
				if (rooms.empty()) page.items.push_back({"Searching for rooms...", "", {}, {}, {}, true});
				for (const auto &room : rooms) {
					page.items.push_back({room.name, "Join this room.",
						[room, lan_capacity] { return std::to_string(room.devices) + "/" + std::to_string(lan_capacity); },
						{}, [&, room] { if (lan_eligible()) lan.join(room); }});
				}
				page.items.push_back({"Stop searching", "", {}, {}, [&] { lan.close(); }});
			}
			menu_item name{"Your name", "Up to 10 letters, numbers, spaces, dots or hyphens. Changing it stops a room search.",
				[&] { return editing_lan_name ? name_editor.text + "|" : lan_name; }, {}, [&] {
					name_editor = {lan_name, true};
					lan_name_error.clear();
					invalid_lan_input = false;
					editing_lan_name = true;
					if (!join_overlay.capture_text("Typing replaces the name. Enter saves, Esc cancels. A-Z, 0-9, space, . and - (10 characters).",
						[&](const SDL_Event &event) {
							bool done = false;
							if (event.type == SDL_EVENT_TEXT_INPUT) {
								invalid_lan_input = !name_editor.append(event.text.text);
								if (invalid_lan_input)
									lan_name_error = "Use up to 10 letters, numbers, spaces, dots or hyphens.";
								else lan_name_error.clear();
							} else if (event.type == SDL_EVENT_KEY_DOWN) {
								if (event.key.scancode == SDL_SCANCODE_BACKSPACE) { name_editor.backspace(); invalid_lan_input = false; lan_name_error.clear(); }
								else if (!event.key.repeat && (event.key.scancode == SDL_SCANCODE_RETURN || event.key.scancode == SDL_SCANCODE_KP_ENTER)) done = true;
							} else if (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
								if (event.gbutton.button == SDL_GAMEPAD_BUTTON_EAST) { editing_lan_name = false; lan_name_error.clear(); return true; }
								if (event.gbutton.button == SDL_GAMEPAD_BUTTON_SOUTH) done = true;
							}
							if (done && !invalid_lan_input) {
								if (!valid_lan_name(name_editor.text)) lan_name_error = "Enter a name without leading or trailing spaces.";
								else {
									const bool changed = name_editor.text != lan_name;
									if (!persist_lan_name(name_editor.text)) { join_overlay.refresh(); return false; }
									if (changed && lan.role() == LAN_SEARCHING) lan.close();
									lan.clear_error();
									editing_lan_name = false;
									lan_name_error.clear();
									return true;
								}
							}
							join_overlay.refresh();
							return false;
						}, [&] { editing_lan_name = false; lan_name_error.clear(); })) {
						editing_lan_name = false;
						lan_name_error = "Cannot open text input. Check your keyboard settings.";
					}
				}};
			name.below = [&] { return lan_name_error; };
			page.items.push_back(std::move(name));
		}
		page.items.push_back(back_item());
		return page;
	};
	bool resume_requested = false;
	bool prepare_pause_replay = false;
	bool watch_replay_requested = false;
	std::shared_ptr<const race_replay::race_recording> saved_replay_requested;
	race_replay_file::background_save replay_save;
	race_replay_file::background_load replay_load;
	std::shared_ptr<saved_replays_menu> replays;
	bool quit_race_requested = false;
	bool restart_race_requested = false;
	bool menu_plays_attract = false;
	auto restart_race_item = [&] {
		return menu_item{"Restart race", "Restart the solo race from the countdown.", {}, {}, [&] {
			restart_race_requested = true;
			join_overlay.close();
		}};
	};
	auto solo_race_replay = [&] {
		return cabinet_count == 1 && !network_cabinet.active() && lan.role() == LAN_OFF &&
			cabinets[0]->replay_active && cabinets[0]->replay_session->instant() &&
			cabinets[0]->game->in_active_race();
	};
	auto main_page = [&] {
		menu_page page{"", "", {}};
		bool replay_active = false;
		for (int p = 0; p < cabinet_count; ++p) replay_active |= cabinets[p]->replay_active;
		if (replay_active) {
			const bool solo_replay = solo_race_replay();
			if (!solo_replay)
				page.items.push_back({"Back to replay", "Close the menu and return to replay.", {}, {}, [&] { join_overlay.close(); }});
			page.items.push_back({solo_replay ? "Resume race" : "Exit replay",
				"Exit replay and return to the live game.", {}, {}, [&] {
				resume_requested = true;
				join_overlay.close();
			}});
			if (solo_replay)
				page.items.push_back({"Back to replay", "Close the menu and return to replay.", {}, {}, [&] { join_overlay.close(); }});
			for (int p = 0; p < cabinet_count; ++p) {
				if (cabinets[p]->replay_active && cabinets[p]->replay_session->player()) {
					page.items.push_back(replay_info_item(join_overlay, *cabinets[p]->replay_session->player()));
					break;
				}
			}
			if (!solo_replay) page.items.push_back(quit_item([&] { running = false; }));
			return page;
		}
		bool racing = false;
		for (int p = 0; p < cabinet_count; ++p) racing |= cabinets[p]->game->in_active_race();
		const bool solo_race = racing && cabinet_count == 1 && !network_cabinet.active() &&
			lan.role() == LAN_OFF && cabinets[0]->game->replay();
		if (!menu_plays_attract)
			page.items.push_back({solo_race ? "Resume race" : "Resume", "Return to the live game.", {}, {}, [&] {
				resume_requested = host_game().name == "vr" && cabinet_count == 1 && !network_cabinet.active();
				join_overlay.close();
			}});
		if (solo_race && !cabinets[0]->machine.free_cam() &&
			cabinets[0]->game->replay()->instant_replay_available() && race_replay_available(*cabinets[0]->game))
			page.items.push_back({"Replay", "Watch the recorded race so far.", {}, {}, [&] {
				prepare_pause_replay = true;
				join_overlay.close();
			}});
		if (racing) {
			page.items.push_back({"Settings", "Display, sound and controls.", {}, {}, [&] {
				menu_page settings{"Settings", "", {}};
				settings.items.push_back({"Display", "Picture, quality, screen filter and colours.",
					{}, {}, [&] { join_overlay.push(display_page()); }});
				settings.items.push_back({"Sound", "Overall volume, music and effects.", {}, {},
					[&] { join_overlay.push(sound_page()); }});
				settings.items.push_back({"Controls", "Configure each player's controller and keyboard.", {}, {},
					[&] { join_overlay.push(controls_page()); }});
				settings.items.push_back(back_item());
				join_overlay.push(std::move(settings));
			}});
			if (solo_race && on_demand && !join_pending && cabinets[0]->game->supports_quick_restart_race())
				page.items.push_back(restart_race_item());
			page.items.push_back({"Quit race", "End the race and return to attract mode.", {}, {}, [&] {
				quit_race_requested = true;
				join_overlay.close();
			}});
			return page;
		}
		page.items.push_back({"Display", "Picture, quality, screen filter and colours.",
			{}, {}, [&] { join_overlay.push(display_page()); }});
		page.items.push_back({"Sound", "Overall volume, music and effects.", {}, {}, [&] { join_overlay.push(sound_page()); }});
		page.items.push_back({"Controls", "Configure each player's controller and keyboard.", {}, {},
			[&] { join_overlay.push(controls_page()); }});
		page.items.push_back({"Game", local_info->game_help, {}, {},
			[&] { join_overlay.push(game_page()); }});
		if (cabinets[0]->machine.title().name == "vr")
			page.items.push_back({"Replays", "Browse saved Virtua Racing races and their results.", {}, {},
				[&] {
					const auto directory = std::filesystem::path(data_dir) / "replays";
					std::function<std::optional<menu_item>()> save;
					bool racing = false;
					for (int p = 0; p < cabinet_count; ++p) racing |= cabinets[p]->game->in_active_race();
					if (!racing && !cabinets[0]->replay_active && completed_race_replay_available(*cabinets[0]->game)) {
						const auto recording = cabinets[0]->game->replay()->race_recording(true);
						if (recording && recording->metadata)
							save = [&, recording, directory] {
								return replay_save_item(join_overlay, cabinets[0]->machine, replay_save, recording, directory);
							};
					}
					if (!replays) replays = std::make_shared<saved_replays_menu>(join_overlay, directory,
						[&](const std::filesystem::path &path) {
							if (cabinet_count != 1 || network_cabinet.active() || lan.role() != LAN_OFF) {
								show_replay_result(join_overlay, "Saved replay playback requires solo play.");
								return;
							}
							if (const auto error = replay_load.start(cabinets[0]->machine, path); !error.empty()) {
								show_replay_result(join_overlay, "Could not load replay: " + error);
								return;
							}
							join_overlay.push(replay_result_page(join_overlay,
								"Loading replay in the background.", "Loading replay"));
						},
						[&] {
							for (int p = 0; p < cabinet_count; ++p)
								if (cabinets[p]->replay_active || cabinets[p]->game->in_active_race() ||
									!completed_race_replay_available(*cabinets[p]->game)) return false;
							return true;
						},
						[&] { watch_replay_requested = true; join_overlay.close(); });
					replays->refresh(std::move(save));
					join_overlay.push(replays->page());
				}});
		if (cabinet_count == 1) {
			for (auto &item : cabinets[0]->game->menu_items_after_controls())
				page.items.push_back(std::move(item));
			for (auto &item : cabinets[0]->game->menu_items())
				page.items.push_back(std::move(item));
		} else {
			for (int p = 0; p < cabinet_count; p++) {
				auto after_controls = cabinets[p]->game->menu_items_after_controls();
				auto extras = cabinets[p]->game->menu_items();
				if (!after_controls.empty() || !extras.empty())
					page.items.push_back({player_name(p) + " options",
						"This player's game-specific options.", {}, {}, [&, p] {
							menu_page options{player_name(p) + " options", "", {}};
							for (auto &item : cabinets[p]->game->menu_items_after_controls())
								options.items.push_back(std::move(item));
							for (auto &item : cabinets[p]->game->menu_items())
								options.items.push_back(std::move(item));
							options.items.push_back(back_item());
							join_overlay.push(std::move(options));
						}});
			}
		}
		if (cabinet_count == 1 && cabinets[0]->game->supports_lan())
			page.items.push_back({"LAN", "Create or find a local-network room. No IP addresses required.", {}, {},
				[&] { lan_open_requested = true; lan_open_plays_attract = menu_plays_attract; join_overlay.close(); }});
		if (on_demand && cabinet_count > 1)
			page.items.push_back({cabinet_count == 2 ? "Remove Player 2" : "Return to solo play",
				"Save all players' settings and restart in single-player mode. Other players can join again with Start.",
				{}, {}, [&] { remove_player2_requested = true; join_overlay.close(); }});
		page.items.push_back(quit_item([&] { running = false; }));
		return page;
	};
	auto open_menu = [&](bool pause_into_replay = true) {
		if (join_overlay.ready() && !join_overlay.is_open()) {
			prepare_pause_replay = pause_into_replay && cabinet_count == 1 &&
				!network_cabinet.active() && !cabinets[0]->machine.free_cam() &&
				race_replay_available(*cabinets[0]->game);
			if (prepare_pause_replay && !cabinets[0]->replay_active) return;
			menu_plays_attract = !paused && (!network_cabinet.active() || host_game().name == "vr");
			for (int p = 0; p < cabinet_count; ++p)
				menu_plays_attract &= !cabinets[p]->replay_active && cabinets[p]->game->in_attract_mode();
			join_overlay.open(main_page(), !menu_plays_attract);
			if (network_cabinet.active() && network_cabinet.host() && !menu_plays_attract) {
				network_cabinet.pause(true, SDL_GetTicks());
				paused = true;
			}
		}
	};
	uint64_t last = SDL_GetTicksNS(), next_save = last + 60000000000ull;
	uint64_t free_cam_last = last;
	uint64_t fps_started = last;
	int fps_presents = 0;
	audio_frame_clock frame_clock(FRAME_HZ);
	std::array<bool, 5> replay_picture_due{};
	double replay_screen_hz = 0;
	uint64_t replay_screen_hz_checked = 0;
	double cabinet_screen_hz = 0;
	uint64_t cabinet_screen_hz_checked = 0;
	double cabinet_pass_avg = 0, cabinet_even_real = 0, cabinet_even_shown = 0;
	double cabinet_measured_hz = 0;
	const char *cabinet_trace_path = getenv("M1_CABINET_TRACE");
	const bool late_picture_time = getenv("M1_CABINET_PICTURE_NOW") != nullptr;
	if (late_picture_time)
		fprintf(stderr, "two cabinets: experimental late picture interpolation enabled for offline solo play\n");
	std::unique_ptr<FILE, decltype(&fclose)> cabinet_trace(nullptr, fclose);
	if (cabinet_trace_path) {
		cabinet_trace.reset(fopen(cabinet_trace_path, "w"));
		if (!cabinet_trace) {
			fprintf(stderr, "two cabinets: cannot open timing trace '%s': %s\n", cabinet_trace_path, strerror(errno));
			return 1;
		}
		if (fprintf(cabinet_trace.get(), "loop_ns,clock_ns,elapsed_ns,paced_ns,nominal_hz,pacing_hz,measured_hz,audio_frames,"
			"picture_ns,old_deadline_ns,new_deadline_ns,picture_frame,render_done_ns,present_begin_ns,"
			"present_end_ns,vsync,visible,fps,paused,fast_forward,picture_sample_ns,base_picture_frame\n") < 0) {
			fprintf(stderr, "two cabinets: cannot write timing trace '%s': %s\n", cabinet_trace_path, strerror(errno));
			return 1;
		}
	}
	int test_stall_ms = 0, test_stall_every = 0, test_stall_count = 0;
	if (const char *stall = getenv("M1_CABINET_TEST_STALL")) {
		char *middle = nullptr, *end = nullptr;
		errno = 0;
		const long ms = strtol(stall, &middle, 10);
		const long every = *middle == ':' ? strtol(middle + 1, &end, 10) : 0;
		if (errno == ERANGE || middle == stall || *middle != ':' || end == middle + 1 || *end ||
			ms < 1 || ms > 1000 || every < 1 || every > INT_MAX) {
			fprintf(stderr, "two cabinets: M1_CABINET_TEST_STALL must be milliseconds:picture_interval (1-1000 ms)\n");
			return 1;
		}
		test_stall_ms = int(ms);
		test_stall_every = int(every);
	}
	double test_refresh_hz = 0;
	if (const char *refresh = getenv("M1_CABINET_TEST_REFRESH_HZ")) {
		char *end = nullptr;
		test_refresh_hz = strtod(refresh, &end);
		if (!hidden || end == refresh || *end || !std::isfinite(test_refresh_hz) ||
			test_refresh_hz < 1 || test_refresh_hz > 1000) {
			fprintf(stderr, "two cabinets: M1_CABINET_TEST_REFRESH_HZ requires a hidden window and a rate from 1 to 1000\n");
			return 1;
		}
	}
	int frames = 0;
	bool perf_enabled = cabinets[0]->config.timings || getenv("M1_PERF") != nullptr;
#if defined(__ANDROID__) && defined(M1_ALWAYS_FRAME_TIMINGS)
	perf_enabled = true;
#endif
	uint64_t perf_started = SDL_GetTicksNS(), perf_last_frame = 0;
	int perf_frames = 0, perf_interval_late = 0, perf_sim_late = 0;
	uint64_t perf_sim_total = 0, perf_mix_total = 0, perf_present_total = 0, perf_idle_total = 0;
	uint64_t perf_loops = 0;
	std::array<uint64_t, 5> perf_render_total{}, perf_render_count{};
	std::vector<uint64_t> perf_frame_intervals, perf_sim_samples, perf_present_samples;
	std::array<std::vector<uint64_t>, 5> perf_render_samples;
	auto percentile_ms = [](std::vector<uint64_t> values, double percentile) {
		if (values.empty()) return 0.0;
		std::sort(values.begin(), values.end());
		const size_t index = std::min(values.size() - 1, size_t(std::ceil(percentile * values.size())) - 1);
		return values[index] / 1e6;
	};
	auto reset_perf = [&] {
		if (!perf_enabled) return;
		perf_started = SDL_GetTicksNS();
		perf_last_frame = 0;
		perf_frames = perf_interval_late = perf_sim_late = 0;
		perf_sim_total = perf_mix_total = perf_present_total = perf_idle_total = perf_loops = 0;
		perf_render_total = perf_render_count = {};
		perf_frame_intervals.clear(); perf_sim_samples.clear(); perf_present_samples.clear();
		for (auto &samples : perf_render_samples) samples.clear();
	};
	bg_saver saver(save_blob);
	auto sync_local_game_data = [&] {
		if (cabinet_count < 2 || !pair || network_cabinet.active()) return;
		std::array<game_host *, 4> games{};
		for (int p = 0; p < cabinet_count; ++p) {
			if (cabinets[p]->replay_active) return;
			games[p] = cabinets[p]->game.get();
		}
		games[0]->sync_local_game_data(std::span(games).first(cabinet_count));
	};
	auto nvram_for_save = [&](int player) {
		auto &c = *cabinets[player];
		auto nvram = c.machine.nvram();
		if (player == 0 && !lan_saved_nvram_settings.empty()) {
			const auto [offset, size] = c.game->lan_nvram_settings();
			std::copy_n(lan_saved_nvram_settings.begin(), size, nvram.begin() + offset);
		}
		return nvram;
	};
	auto autosave = [&] {
		sync_local_game_data();
		for (int p = 0; p < instance_count(); p++) {
			if (!cabinets[p]) continue;
			auto &c = *cabinets[p];
			const auto nvram = nvram_for_save(p);
			saver.put(c.dir + "/nvram.sav", nvram.data(), nvram.size());
			saver.put(c.dir + (c.machine.real_ioboard() ? "/eeprom_93c46.sav" : "/eeprom.sav"),
					  p == 0 && !lan_saved_eeprom.empty() ? lan_saved_eeprom.data() : c.machine.eeprom(), model1::EEPROM_SIZE);
			if (!c.sidecar_path.empty()) {
				const auto text = c.game->save_sidecar();
				saver.put(c.sidecar_path, text.data(), text.size());
			}
			for (const auto &extra : c.game->additional_saves())
				saver.put(c.dir + "/" + extra.name, extra.data.data(), extra.data.size());
		}
	};
	auto save = [&] {
		saver.wait();
		sync_local_game_data();
		bool ok = true;
		for (int p = 0; p < instance_count(); p++) {
			if (!cabinets[p]) continue;
			auto &c = cabinets[p];
			// Pending menu choices must reach menu_closed(), which requests their restart.
			if (!join_overlay.is_open() && lan_saved_eeprom.empty()) c->game->keep_arcade_settings();
			if (p < cabinet_count) c->config.ctl[0] = bindings[p];
			const auto nvram = nvram_for_save(p);
			const bool nv = save_blob(c->dir + "/nvram.sav", nvram.data(), nvram.size());
			const bool ee = save_blob(c->dir + (c->machine.real_ioboard() ? "/eeprom_93c46.sav" : "/eeprom.sav"),
									  p == 0 && !lan_saved_eeprom.empty() ? lan_saved_eeprom.data() : c->machine.eeprom(), model1::EEPROM_SIZE);
			const std::string settings_path = p == 0 ? data_dir + "/settings.ini" : c->dir + "/settings.ini";
			const bool config = c->config.save(settings_path, *c->game);
			bool sidecar = true;
			if (!c->sidecar_path.empty()) {
				const auto text = c->game->save_sidecar();
				sidecar = save_blob(c->sidecar_path, reinterpret_cast<const uint8_t *>(text.data()), text.size());
			}
			for (const auto &extra : c->game->additional_saves())
				if (!save_blob(c->dir + "/" + extra.name, extra.data.data(), extra.data.size())) {
					fprintf(stderr, "two cabinets: could not save %s/%s\n", c->dir.c_str(), extra.name.c_str());
					ok = false;
				}
			if (!nv || !ee || !config || !sidecar) { fprintf(stderr, "two cabinets: could not save %s\n", c->dir.c_str()); ok = false; }
		}
		for (int p = cabinet_count; on_demand && p < max_players; p++) {
			waiting_config[p].ctl[0] = bindings[p];
			const std::string directory = data_dir + "/two-cabinets/" + std::to_string(p + 1);
			std::error_code ec;
			std::filesystem::create_directories(directory, ec);
			if (ec) { fprintf(stderr, "local multiplayer: cannot create %s: %s\n", directory.c_str(), ec.message().c_str()); return false; }
			if (!waiting_config[p].save(directory + "/settings.ini", *cabinets[0]->game)) {
				fprintf(stderr, "local multiplayer: could not save player %d controls\n", p + 1);
				ok = false;
			}
		}
		return ok;
	};
	std::vector<int16_t> mixed;
	const int shot_at = getenv("M1_SHOT_AT") ? atoi(getenv("M1_SHOT_AT")) : -1;
	bool shot_saved = false;
	auto reset_both = [&](bool return_to_solo = true) {
		if ((quit_after < 0 || getenv("M1_SAVE")) && !save()) return false;
		if (on_demand && return_to_solo) {
			pair.reset();
			retired_cabinets.clear();
			for (int p = 1; p < cabinet_count; p++) {
				cabinets[p].reset();
				code_restart[p] = false;
			}
			cabinet_count = 1;
			code_restart[1] = false;
			cabinets[0]->host->link_player = 0;
			cabinets[0]->host->standalone_cabinet = true;
		}
		for (int p = 0; p < cabinet_count; p++) {
			cabinets[p]->host->link_player = cabinet_count > 1 ? (p ? 2 : 1) : 0;
			cabinets[p]->host->standalone_cabinet = cabinet_count == 1;
		}
		if (!sync_monitor()) return false;
		for (int p = 0; p < instance_count(); p++) {
			if (!cabinets[p]) continue;
			auto &c = *cabinets[p];
			const bool code_changed = c.game->before_restart() || code_restart[p];
			code_restart[p] = false;
			if (code_changed && !interp) {
				c.runtime.attach(c.machine.cpu(), host_game().name);
				if (!rec::build_native(c.machine.maincpu_rom(), map)) {
					fprintf(stderr, "two cabinets: could not recompile cabinet %d after code changes\n", p + 1);
					return false;
				}
			}
		}
		for (int p = 1; p < instance_count(); p++)
			if (cabinets[p]) cabinets[p]->game->sync_shared_settings(cabinets[0]->machine);
		if (!boot()) { fprintf(stderr, "two cabinets: linked reset did not complete\n"); return false; }
		bool again = false;
		for (int p = 0; p < instance_count(); p++) if (cabinets[p]) again = cabinets[p]->game->booted() || again;
		if (again && !boot()) { fprintf(stderr, "two cabinets: linked settings reboot did not complete\n"); return false; }
		show_arcade_boot();
		for (int p = 0; p < cabinet_count; p++) { cabinets[p]->pad = {}; cabinets[p]->service = {}; }
		join_pending = false;
		queued_controller = 0;
		if (return_to_solo) joined_controllers = {};
		if (return_to_solo) player1_started = false;
		if (on_demand && !SDL_SetWindowTitle(cabinets[0]->display->window, host_window_title())) {
			fprintf(stderr, "two cabinets: window title: %s\n", SDL_GetError());
			return false;
		}
		reset_perf();
		next_picture = {};
		if (audio) SDL_ClearAudioStream(audio.get());
		frame_clock.reset();
		last = SDL_GetTicksNS();
		fprintf(stderr, "two cabinets: reset complete, %d cabinet(s) running\n", cabinet_count);
		return true;
	};
	auto remove_disconnected_player = [&](int player) {
		if (cabinet_count == 1) return true;
		if ((quit_after < 0 || getenv("M1_SAVE")) && !save()) return false;
		if (!pair || !pair->retire(cabinets[player]->machine)) {
			fprintf(stderr, "local multiplayer: cannot retire player %d without interrupting the game\n", player + 1);
			return false;
		}
		const auto primary_config = cabinets[0]->config;
		waiting_config[player] = cabinets[player]->config;
		// Keep the original link IDs and master clock until the race finishes.
		auto retired = std::move(cabinets[player]);
		std::fill_n(retired->machine.m_inputs, 3, uint8_t(0xff));
		retired->machine.set_volumes(0, 0);
		retired->machine.set_drawing(false);
		retired_cabinets.push_back(std::move(retired));
		for (int p = player; p + 1 < cabinet_count; p++)
			cabinets[p] = std::move(cabinets[p + 1]);
		std::rotate(bindings.begin() + player, bindings.begin() + player + 1, bindings.begin() + cabinet_count);
		std::rotate(waiting_config.begin() + player, waiting_config.begin() + player + 1,
			waiting_config.begin() + cabinet_count);
		std::rotate(pads + player, pads + player + 1, pads + cabinet_count);
		std::rotate(claimed_pads.begin() + player, claimed_pads.begin() + player + 1,
			claimed_pads.begin() + cabinet_count);
		std::rotate(joined_controllers.begin() + player, joined_controllers.begin() + player + 1,
			joined_controllers.begin() + cabinet_count);
		std::rotate(code_restart.begin() + player, code_restart.begin() + player + 1,
			code_restart.begin() + cabinet_count);
		--cabinet_count;
		claimed_pads[cabinet_count] = joined_controllers[cabinet_count] = 0;
		code_restart[cabinet_count] = false;
		if (player == 0) cabinets[0]->config = primary_config;
		for (int p = 0; p < cabinet_count; p++) {
			auto &c = *cabinets[p];
			c.dir = p == 0 ? data_dir : data_dir + "/two-cabinets/" + std::to_string(p + 1);
			c.host->data_dir = c.dir;
			if (!c.sidecar_path.empty()) c.sidecar_path = c.dir + "/" + c.game->save_sidecar_name();
			c.config.ctl[0] = bindings[p];
			connect_game_menu(p);
		}
		join_overlay.close();
		service_menu_player = -1;
		player1_started = true;
		join_start_was = true;
		open_local_pads();
		apply_shared_settings();
		join_pending = false;
		queued_controller = 0;
		if ((quit_after < 0 || getenv("M1_SAVE")) && !save()) return false;
		fprintf(stderr, "two cabinets: player %d controller disconnected; %s (%d player(s) remain)\n",
			player + 1, cabinet_count == 1 ? "returned to solo play" : "keeping split-screen session", cabinet_count);
		return true;
	};
	auto request_join = [&](SDL_JoystickID controller = 0) {
		if (lan.role() != LAN_OFF) return true;
		if (!on_demand || cabinet_count >= max_players || join_pending) return true;
		player1_started = true;
		join_pending = true;
		queued_controller = controller;
		next_picture = {};
		fprintf(stderr, "two cabinets: player %d join requested; %s\n", cabinet_count + 1, local_info->join_wait);
		return true;
	};
	auto controller_start = [&](int player) {
		if (lan.role() != LAN_OFF) return true;
		if (!on_demand) return true;
		if (!player1_started) {
			if (player != 0) std::swap(pads[0], pads[player]);
			for (int p = 0; p < max_players; p++)
				claimed_pads[p] = pads[p] ? SDL_GetGamepadID(pads[p]) : 0;
			player1_started = true;
			cabinets[0]->pad = {};
			cabinets[0]->pad.start_delay = 0;
			join_start_was = false;
			join_overlay.refresh();
			fprintf(stderr, "two cabinets: controller %u claimed player 1; starting solo play\n",
				unsigned(claimed_pads[0]));
			return true;
		}
		if (player < cabinet_count) {
			cabinets[player]->pad.start_delay = 0;
			return true;
		}
		if (cabinet_count >= max_players || join_pending) return true;
		if (player != cabinet_count) std::swap(pads[player], pads[cabinet_count]);
		for (int p = 0; p < max_players; p++) claimed_pads[p] = pads[p] ? SDL_GetGamepadID(pads[p]) : 0;
		return request_join(claimed_pads[cabinet_count]);
	};
	auto cancel_pending_join = [&] {
		if (!join_pending) return true;
		join_pending = false;
		queued_controller = 0;
		join_start_was = false;
		fprintf(stderr, "two cabinets: player 2 disconnected before joining; cancelled queued join\n");
		return true;
	};
	auto start_linked_session = [&] {
		auto *renderer = cabinets[0]->display->renderer;
		if (!SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255) || !SDL_RenderClear(renderer)) {
			fprintf(stderr, "two cabinets: could not prepare linked session: %s\n", SDL_GetError());
			return false;
		}
		auto &first = *cabinets[0];
		int width = 0, height = 0;
		if (!SDL_GetRenderOutputSize(renderer, &width, &height)) {
			fprintf(stderr, "two cabinets: current picture: %s\n", SDL_GetError());
			return false;
		}
		const bool menu_pass = join_overlay.is_open();
		const bool fps_pass = join_overlay.fps_visible();
		const bool effects_pass = fps_pass || join_overlay.toast_visible();
		const bool composite_overlay = (menu_pass || effects_pass) &&
			(first.config.crt_colours || first.config.brightness != 100 || first.config.gamma != 100);
		if (composite_overlay && !first.display->screen_picture.begin(renderer)) {
			fprintf(stderr, "two cabinets: begin linked overlay composition: %s\n", SDL_GetError());
			return false;
		}
		if (first.texture) {
			const SDL_FRect dst = cabinet_picture_rect({0, 0, width, height}, first.machine.aspect());
			if (!(composite_overlay ? SDL_RenderTexture(renderer, first.texture, nullptr, &dst) :
				first.display->crt_paint.draw(renderer, first.texture, &dst, first.config.crt_colours,
					first.config.brightness, first.config.gamma))) {
				fprintf(stderr, "two cabinets: current picture: %s\n", SDL_GetError());
				return false;
			}
		}
		join_overlay.set_picture_aspect(ASPECTS[first.config.aspect]);
		join_overlay.render(nullptr, effects_pass ? game_menu::render_layer::effects : game_menu::render_layer::all);
		if (composite_overlay) {
			const SDL_FRect output{0, 0, float(width), float(height)};
			if (!first.display->screen_picture.finish(renderer, output, first.display->crt_paint,
				first.config.crt_colours, first.config.brightness, first.config.gamma)) {
				fprintf(stderr, "two cabinets: finish linked overlay composition: %s\n", SDL_GetError());
				return false;
			}
		}
		if ((menu_pass || effects_pass) &&
			!draw_filter(renderer, 0, {0, 0, width, height}, first.machine.aspect())) return false;
		if (effects_pass) join_overlay.render(nullptr, game_menu::render_layer::other);
		if (!SDL_RenderPresent(renderer)) {
			fprintf(stderr, "two cabinets: current picture present: %s\n", SDL_GetError());
			return false;
		}
		if ((quit_after < 0 || getenv("M1_SAVE")) && !save()) return false;
		const int joined_player = cabinet_count++;
		if (!create_cabinet(joined_player)) return false;
		connect_game_menu(joined_player);
		cabinets[joined_player]->game->sync_shared_settings(cabinets[0]->machine);
		cabinets[joined_player]->config.ctl[0] = bindings[joined_player];
		cabinets[joined_player]->display = cabinets[0]->display;
		// The compositor on the shared renderer, as the Live Monitor on a shared display has it. Without it the joined
		// cabinet's 3D took a GPU device of its own, and the GPU renderer crashed in the driver when that device was
		// destroyed (player 2 removed, or the program closed).
		if (!setup_composition(*cabinets[joined_player])) return false;
		if (!configure_3d(*cabinets[joined_player], cabinets[joined_player]->config.renderer3d)) return false;
		if (cabinet_count == 4 && cabinets[0]->config.live_monitor) {
			cabinets[0]->config.live_monitor = 0;
			cabinets[0]->settings_dirty = true;
			fprintf(stderr, "Live Monitor: disabled for four players\n");
		}
		cabinets[0]->host->standalone_cabinet = false;
		cabinets[0]->host->link_player = 1;
		if (!sync_monitor()) return false;
		if (!pair) { fprintf(stderr, "two cabinets: linked session was not created\n"); return false; }
		if (!boot()) { fprintf(stderr, "two cabinets: join boot did not complete\n"); return false; }
		bool again = false;
		for (auto &c : cabinets) if (c) again = c->game->booted() || again;
		if (again && !boot()) { fprintf(stderr, "two cabinets: linked join reboot did not complete\n"); return false; }
		show_arcade_boot();
		for (int p = 0; p < cabinet_count; p++) { cabinets[p]->pad = {}; cabinets[p]->service = {}; cabinets[p]->pad.start_delay = 0; }
		joined_controllers[joined_player] = queued_controller;
		queued_controller = 0;
		join_pending = false;
		next_picture = {};
		if (audio) SDL_ClearAudioStream(audio.get());
		frame_clock.reset();
		last = SDL_GetTicksNS();
		if (!SDL_SetWindowTitle(cabinets[0]->display->window, host_window_title())) {
			fprintf(stderr, "two cabinets: session title: %s\n", SDL_GetError());
			return false;
		}
		reset_perf();
		if (cabinet_count == 2) fprintf(stderr, "two cabinets: player 2 joined, two cabinets running, split-screen enabled\n");
		else fprintf(stderr, "local multiplayer: player %d joined, %d cabinets running, split-screen enabled\n", cabinet_count, cabinet_count);
		return true;
	};
	int passes = 0;
	bool menu_was_open = false;
	bool fast_forward = false, screenshot_pending = false;
	uint64_t next_lan_menu = 0;
	std::string last_lan_notice;
	bool lan_was_paused = false;
	bool lan_booting = false;
	uint64_t lan_boot_started = 0, lan_boot_frames = 0;
	int lan_racers = 0;
	auto finish_lan = [&](bool leave, bool show_menu = true) {
		lan_booting = false;
		lan_racers = 0;
		const bool was_active = network_cabinet.active();
		if (was_active) {
			network_cabinet.stop(cabinets[0]->machine);
			std::copy(lan_saved_eeprom.begin(), lan_saved_eeprom.end(), cabinets[0]->machine.eeprom());
			lan_saved_eeprom.clear();
			const auto [offset, size] = cabinets[0]->game->lan_nvram_settings();
			std::copy_n(lan_saved_nvram_settings.begin(), size, cabinets[0]->machine.nvram().begin() + offset);
			lan_saved_nvram_settings.clear();
			cabinets[0]->host->link_player = 0;
			cabinets[0]->host->standalone_cabinet = true;
		}
		if (leave) lan.close();
		else if (!lan.host()) return false;
		if (was_active && !reset_both()) return false;
		if (was_active) {
			auto &c = *cabinets[0];
			c.machine.set_drawing(false);
			// Boot completes just before the attract dispatcher. Reach a joinable phase
			// before opening the paused room menu, or the survivor stays "busy".
			for (int frame = 0; frame < 120 && !c.game->can_join_local_cabinet(); frame++) run_frame();
			c.machine.set_drawing(true);
			c.machine.m_audio_out.clear();
			if (!c.game->can_join_local_cabinet()) {
				fprintf(stderr, "LAN: standalone reset did not reach a joinable phase\n");
				return false;
			}
		}
		paused = false;
		fast_forward = false;
		menu_was_open = false;
		menu_plays_attract = show_menu && (was_active || menu_plays_attract) &&
			!cabinets[0]->replay_active && cabinets[0]->game->in_attract_mode();
		if (show_menu) {
			join_overlay.open(main_page(), !menu_plays_attract);
			join_overlay.push(lan_page());
		}
		return true;
	};
	auto prepare_lan = [&](std::span<const uint8_t> bytes) {
		auto &c = *cabinets[0];
		if (bytes.size() < 13 || !std::equal(bytes.begin(), bytes.begin() + 4, "M1LS") ||
			model1_link::get32(bytes.data() + 4) != lan_fingerprint || bytes[12] != bytes.size() - 13) {
			fprintf(stderr, "LAN: invalid start packet: size %zu, peer fingerprint %08x, settings size %u\n",
				bytes.size(), bytes.size() >= 8 ? model1_link::get32(bytes.data() + 4) : 0,
				bytes.size() >= 13 ? unsigned(bytes[12]) : 0);
			return lan.fail("Incompatible LAN game data or protocol. Use matching ROMs and builds.");
		}
		if (!lan_eligible()) return lan.fail("Cannot start LAN while a local game is in progress.");
		const auto [offset, size] = c.game->lan_nvram_settings();
		if (offset > c.machine.nvram().size() || size > c.machine.nvram().size() - offset)
			return lan.fail("Invalid LAN NVRAM settings range.");
		if (!network_cabinet.begin(lan, model1_link::get32(bytes.data() + 8),
			c.game->lan_retirement_policy(), lan_capacity)) return false;
		lan_saved_eeprom.assign(c.machine.eeprom(), c.machine.eeprom() + model1::EEPROM_SIZE);
		lan_saved_nvram_settings.assign(c.machine.nvram().begin() + offset, c.machine.nvram().begin() + offset + size);
		if (!c.game->apply_lan_settings(bytes.subspan(13))) return lan.fail("Incompatible LAN race settings.");
		c.host->standalone_cabinet = false;
		c.host->link_player = network_cabinet.role();
		c.game->booted();
		network_cabinet.attach(c.machine);
		c.game->begin_local_boot();
		c.machine.reset();
		if (!interp) c.runtime.attach(c.machine.cpu(), host_game().name);
		c.machine.forget_camera();
		lan_booting = true;
		lan_boot_started = SDL_GetTicksNS();
		lan_boot_frames = 0;
		c.machine.set_drawing(false);
		std::fill_n(c.machine.m_inputs, 3, uint8_t(0xff));
		c.pad = {};
		c.service = {};
		join_pending = false;
		paused = fast_forward = false;
		join_overlay.close();
		next_picture = {};
		frame_clock.reset();
		last = SDL_GetTicksNS();
		if (audio) { SDL_ClearAudioStream(audio.get()); SDL_ResumeAudioStreamDevice(audio.get()); }
		fprintf(stderr, "LAN: preparing cabinet %d, generation %u\n", network_cabinet.player(),
			model1_link::get32(bytes.data() + 8));
		return true;
	};
	int screenshot_number = 0;
	auto save_picture = [&](SDL_Renderer *renderer, const std::string &path) {
		auto *shot = SDL_RenderReadPixels(renderer, nullptr);
		if (!shot) { fprintf(stderr, "two cabinets: screenshot readback: %s\n", SDL_GetError()); return false; }
		auto *rgb = SDL_ConvertSurface(shot, SDL_PIXELFORMAT_XRGB8888);
		SDL_DestroySurface(shot);
		if (!rgb) { fprintf(stderr, "two cabinets: screenshot conversion: %s\n", SDL_GetError()); return false; }
		std::vector<uint32_t> pixels(size_t(rgb->w) * rgb->h);
		for (int y = 0; y < rgb->h; y++)
			memcpy(pixels.data() + size_t(y) * rgb->w, static_cast<uint8_t *>(rgb->pixels) + y * rgb->pitch, rgb->w * 4);
		const bool saved = write_png(path.c_str(), pixels.data(), rgb->w, rgb->h);
		SDL_DestroySurface(rgb);
		if (!saved) fprintf(stderr, "two cabinets: could not save screenshot %s\n", path.c_str());
		return saved;
	};
	audio_wake_clock wake_clock;
	uint64_t events_started = SDL_GetTicks();
	bool timed_events_started = !getenv("M1_EVENTS_AT");
	uint64_t last_event_ms = 0;
	bool controller_restart_pending = false;
	auto restart_solo_race = [&](bool controller) {
		const bool solo = on_demand && cabinet_count == 1 && !join_pending &&
			!network_cabinet.active() && !join_overlay.is_open();
		if (solo && cabinets[0]->game->quick_restart_race()) {
			auto &c = *cabinets[0];
			c.pad = {};
			if (controller) c.pad.back_was = c.pad.back_combo = true;
			c.service = {};
			c.machine.m_audio_out.clear();
			if (audio) SDL_ClearAudioStream(audio.get());
			frame_clock.reset();
			last = SDL_GetTicksNS();
			next_picture = {};
			reset_perf();
			fprintf(stderr, "two cabinets: restarted the solo race\n");
			if (controller && join_overlay.ready()) join_overlay.toast("Race restarted");
		} else if (join_overlay.ready() && !join_overlay.is_open()) {
			join_overlay.toast("Quick restart is available during the solo race countdown or race.");
		}
	};
	bool replay_was_paused = false, replay_pauses_live = false;
	bool replay_audio_eligible = false;
	auto replay_active = [&] {
		return std::any_of(cabinets.begin(), cabinets.begin() + cabinet_count,
			[](const auto &c) { return c && c->replay_active; });
	};
	auto stop_race_replays = [&] {
		for (int p = 0; p < cabinet_count; p++) {
			auto &c = *cabinets[p];
			const bool was_active = c.replay_active;
			if (!was_active && !c.replay_session) continue;
			if (c.replay_session) c.replay_session->stop();
			c.replay_player = nullptr;
			c.replay_machine = nullptr;
			c.replay_active = false;
			c.replay_audio_cursor = 0;
			if (was_active) {
				c.compose.reset();
				c.composed = false;
			}
		}
		next_picture = {};
		if (audio) SDL_ClearAudioStream(audio.get());
		replay_audio_eligible = false;
		if (!replay_pauses_live) {
			if (audio) {
				if (paused) SDL_PauseAudioStreamDevice(audio.get());
				else SDL_ResumeAudioStreamDevice(audio.get());
			}
			return;
		}
		replay_pauses_live = false;
		paused = replay_was_paused;
		frame_clock.reset();
		last = SDL_GetTicksNS();
		if (audio) {
			SDL_ClearAudioStream(audio.get());
			if (paused) SDL_PauseAudioStreamDevice(audio.get());
			else SDL_ResumeAudioStreamDevice(audio.get());
		}
	};
	auto start_race_replays = [&](bool paused_view = false, bool completed_only = false,
		std::shared_ptr<const race_replay::race_recording> saved = {}) {
		for (int p = 0; p < cabinet_count; p++)
			if (cabinets[p]->replay_active) {
				if (paused_view) {
					for (int player = 0; player < cabinet_count; player++) {
						auto &c = *cabinets[player];
						if (!c.replay_active) continue;
						c.replay_session->pause(SDL_GetTicksNS());
					}
					replay_was_paused = false;
					replay_pauses_live = paused = true;
					return;
				}
				stop_race_replays();
				if (join_overlay.ready()) join_overlay.toast("Replay closed; live race restored");
				return;
			}
		if (saved && (cabinet_count != 1 || network_cabinet.active() || lan.role() != LAN_OFF)) {
			if (join_overlay.ready()) join_overlay.toast("Saved replay playback requires solo play.");
			return;
		}
		if (!cabinets[0]->game->replay()) {
			if (join_overlay.ready()) join_overlay.toast("Race replay is only available in Virtua Racing");
			return;
		}
		const bool instant = !completed_only && cabinet_count == 1 && !network_cabinet.active() &&
			cabinets[0]->game->replay()->instant_replay_available();
		paused_view = !completed_only && (paused_view || (paused && cabinet_count == 1 && !network_cabinet.active()));
		replay_was_paused = paused_view ? false : paused;
		replay_pauses_live = instant || paused_view ||
			(completed_only && cabinet_count == 1 && !network_cabinet.active());
		std::string error;
		int started = 0;
		try {
			for (int p = 0; p < cabinet_count; p++) {
				auto &c = *cabinets[p];
				if (!c.replay_session) c.replay_session = c.game->replay()->create_replay_session(c.machine);
				error = saved
					? c.replay_session->start_recording(saved, false, SDL_GetTicksNS(),
						c.config.smooth_bg, c.config.aa == 0)
					: c.replay_session->start(paused_view, instant, SDL_GetTicksNS(),
						c.config.smooth_bg, c.config.aa == 0);
				if (!error.empty()) break;
				c.replay_session->set_hud_visible(join_overlay.replay_inputs_enabled());
				c.replay_machine = c.replay_session->machine();
				c.replay_player = c.replay_session->player();
				c.replay_audio_cursor = c.replay_player->position();
				c.replay_audio_direction = c.replay_session->clock().direction();
				c.replay_gpu_failed = 0;
				c.replay_active = true;
				c.compose.reset();
				c.composed = false;
				const auto controls = c.replay_session->controls(c.game->controls(), bindings[p], pads[p], touch_pad_id);
				c.replay_camera_was = controls.camera;
				c.replay_target_was = controls.target_direction;
				c.replay_live_was = controls.live;
				c.replay_vr_was = controls.alternate;
				++started;
			}
		} catch (const std::bad_alloc &) {
			error = "Could not allocate the replay machine";
		} catch (const std::exception &exception) {
			error = std::string("Race replay failed: ") + exception.what();
		}
		if (!error.empty()) {
			stop_race_replays();
			if (join_overlay.ready()) join_overlay.toast(error);
			else fprintf(stderr, "two cabinets: %s\n", error.c_str());
			return;
		}
		if (!started) return;
		replay_audio_eligible = false;
		if (audio) SDL_ClearAudioStream(audio.get());
		if (replay_pauses_live) {
			paused = true;
			frame_clock.reset();
		}
		if (audio) SDL_ResumeAudioStreamDevice(audio.get());
		next_picture = {};
	};
	auto pause_race_replays = [&] {
		const uint64_t now = SDL_GetTicksNS();
		for (int p = 0; p < cabinet_count; p++)
			if (cabinets[p]->replay_active) {
				auto &c = *cabinets[p];
				const auto error = c.replay_session->toggle_pause(now);
				if (!error.empty()) {
					if (join_overlay.ready()) join_overlay.toast("Replay seek failed: " + error);
					else fprintf(stderr, "two cabinets: replay seek failed: %s\n", error.c_str());
				}
			}
	};
	auto change_replay_speed = [&](int delta) {
		const uint64_t now = SDL_GetTicksNS();
		for (int p = 0; p < cabinet_count; p++)
			if (cabinets[p]->replay_active) {
				cabinets[p]->replay_session->change_speed(delta, now);
			}
	};
	auto change_replay_direction = [&](int direction) {
		for (int p = 0; p < cabinet_count; p++) {
			auto &c = *cabinets[p];
			if (!c.replay_active) continue;
			if (!c.replay_session->paused() && c.replay_session->clock().direction() == direction) continue;
			const auto error = c.replay_session->set_direction(direction, SDL_GetTicksNS());
			if (!error.empty()) {
				if (join_overlay.ready()) join_overlay.toast("Replay seek failed: " + error);
				else fprintf(stderr, "two cabinets: replay seek failed: %s\n", error.c_str());
			}
			next_picture[p] = 0;
		}
	};
	auto restart_race_replays = [&] {
		for (int p = 0; p < cabinet_count; p++) {
			auto &c = *cabinets[p];
			if (!c.replay_active) continue;
			if (const auto error = c.replay_session->restart(SDL_GetTicksNS()); !error.empty()) {
				if (join_overlay.ready()) join_overlay.toast("Replay seek failed: " + error);
				else fprintf(stderr, "two cabinets: replay seek failed: %s\n", error.c_str());
			}
			next_picture[p] = 0;
		}
	};
	auto move_race_replays = [&](int player, int direction) {
		if (!cabinets[player]->replay_active) return;
		for (int p = 0; p < cabinet_count; p++) {
			auto &c = *cabinets[p];
			if (!c.replay_active) continue;
			const bool stepping = c.replay_session->frame_stepping();
			if (!stepping && !c.replay_session->paused() &&
				c.replay_session->clock().direction() == direction) continue;
			const auto now = SDL_GetTicksNS();
			const auto error = stepping ? c.replay_session->step(direction, now)
				: c.replay_session->set_direction(direction, now);
			if (!error.empty()) {
				if (join_overlay.ready()) join_overlay.toast("Replay seek failed: " + error);
				else fprintf(stderr, "two cabinets: replay seek failed: %s\n", error.c_str());
			}
			next_picture[p] = 0;
		}
	};
	auto forward_race_replays = [&](int player) {
		move_race_replays(player, 1);
	};
	auto rewind_race_replays = [&](int player) {
		move_race_replays(player, -1);
	};
	auto change_cabinet_replay_camera = [&](int p, replay_session::camera_action action) {
		auto &c = *cabinets[p];
		if (!c.replay_active) return;
		if (const auto error = c.replay_session->change_camera(action); !error.empty()) {
			if (join_overlay.ready()) join_overlay.toast(error);
			else fprintf(stderr, "two cabinets: %s\n", error.c_str());
			return;
		}
		next_picture[p] = 0;
	};
	auto change_cabinet_replay_target = [&](int p, int direction) {
		auto &c = *cabinets[p];
		if (!c.replay_active) return;
		if (const auto error = c.replay_session->change_target(direction); !error.empty()) {
			if (join_overlay.ready()) join_overlay.toast(error);
			else fprintf(stderr, "two cabinets: %s\n", error.c_str());
			return;
		}
		next_picture[p] = 0;
	};
	auto toggle_replay_hud = [&] {
		join_overlay.toggle_replay_inputs();
		for (int p = 0; p < cabinet_count; p++) {
			auto &c = *cabinets[p];
			if (!c.replay_active) continue;
			c.replay_session->set_hud_visible(join_overlay.replay_inputs_enabled());
			next_picture[p] = 0;
		}
	};
	auto read_cabinet_inputs = [&](int p) {
		auto &c = *cabinets[p];
		SDL_Gamepad *selected[2]{pads[p], nullptr};
		pad_state states[2]{c.pad, {}};
#ifdef __ANDROID__
		std::array<player_controls, 2> touch_controls{c.config.ctl[0], c.config.ctl[1]};
		if (p == 0 && touch_pad_id && pads[0] && SDL_GetGamepadID(pads[0]) == touch_pad_id) {
			const player_controls defaults = player_controls::defaults(0, c.game->controls());
			std::copy(std::begin(defaults.pad), std::end(defaults.pad), std::begin(touch_controls[0].pad));
			touch_controls[0].pad[C_COIN] = SDL_GAMEPAD_BUTTON_DPAD_UP;
			touch_controls[0].analog_axis = defaults.analog_axis;
		}
		const player_controls *input_controls = touch_controls.data();
#else
		const player_controls *input_controls = c.config.ctl;
#endif
		const bool suppress = menu_plays_attract || (network_cabinet.active() &&
			(join_overlay.is_open() || !c.game->local_boot_complete(c.machine)));
		const hotkey action = suppress ? hotkey::none :
			read_inputs(c.machine, selected, states, input_controls, c.game->controls(), *c.game, c.service, c.replay_active);
		if (network_cabinet.active()) {
			c.machine.m_inputs[0] |= IN0_TEST | IN0_SERVICE;
			c.service = {};
		}
		if (suppress) {
			suppress_game_inputs(c.machine);
			c.service = {};
			states[0] = {};
		}
		c.pad = states[0];
		if (action == hotkey::menu) {
			open_menu(false);
			paused = (!menu_plays_attract && !network_cabinet.active()) || network_cabinet.paused();
			fprintf(stderr, "two cabinets: opened settings from cabinet %d\n", p + 1);
		}
		if (action == hotkey::scale) {
			for (int i = 0; i < cabinet_count; i++)
				cabinets[i]->config.scale = cabinets[i]->config.scale % 6 + 1;
			apply_shared_settings();
		}
		if (action == hotkey::aspect) set_shape((cabinets[0]->config.aspect + 1) % N_ASPECTS);
		if (action == hotkey::free_cam) {
			const bool enabled = c.replay_active
				? !free_camera_machine(p).free_cam() : c.machine.free_cam();
			set_free_camera(enabled);
			fprintf(stderr, "two cabinets: free camera %s\n", enabled ? "on" : "off");
		}
		if (action == hotkey::restart_race) controller_restart_pending = true;
		return action;
	};
	auto finish_frame = [&](bool lan_boot_frame, uint64_t sim_ns) {
		if (lan_boot_frame) ++lan_boot_frames;
		const bool boot_complete = lan_booting && cabinets[0]->game->local_boot_complete(cabinets[0]->machine);
		if (boot_complete) {
			lan_booting = false;
			cabinets[0]->machine.set_drawing(true);
			next_picture = {};
			fprintf(stderr, "LAN: cabinet %d boot complete; showing game (%.2fs, %llu frames)\n",
				network_cabinet.player(), double(SDL_GetTicksNS() - lan_boot_started) / 1e9,
				(unsigned long long)lan_boot_frames);
		}
		if (cabinets[monitor_slot]) cabinets[monitor_slot]->machine.m_audio_out.clear();
		if (perf_enabled) {
			perf_sim_total += sim_ns;
			perf_sim_samples.push_back(sim_ns);
			if (sim_ns > uint64_t(1e9 / FRAME_HZ)) perf_sim_late++;
		}
		++frames;
		frame_clock.advance();
		if (boot_complete) frame_clock.reset();
		const uint64_t mix_started = perf_enabled ? SDL_GetTicksNS() : 0;
		size_t samples = 0;
		for (int p = 0; p < cabinet_count; p++) {
			auto &c = cabinets[p];
			c->game->after_frame(); samples = std::max(samples, c->machine.m_audio_out.size());
		}
		sync_local_game_data();
		mixed.resize(samples);
		for (size_t sample = 0; sample < samples; sample++) {
			int sum = 0;
			for (int p = 0; p < cabinet_count; p++) {
				const auto &c = cabinets[p];
				if (sample < c->machine.m_audio_out.size()) sum += c->machine.m_audio_out[sample] * c->config.volume / 100;
			}
			mixed[sample] = int16_t(std::clamp(sum / cabinet_count, -32768, 32767));
		}
		const bool replay_active_now = replay_active();
		if (audio && !replay_active_now && !fast_forward && !lan_boot_frame && !menu_plays_attract &&
			!SDL_PutAudioStreamData(audio.get(), mixed.data(), int(mixed.size() * sizeof(int16_t)))) {
			fprintf(stderr, "two cabinets: audio queue: %s\n", SDL_GetError());
			return false;
		}
		if (audio && !replay_active_now && !fast_forward && !lan_boot_frame && !menu_plays_attract)
			sound_recovery.submitted(int(mixed.size() * sizeof(int16_t)));
		for (int p = 0; p < cabinet_count; p++) cabinets[p]->machine.m_audio_out.clear();
		if (perf_enabled) perf_mix_total += SDL_GetTicksNS() - mix_started;
		if (perf_enabled) ++perf_frames;
		return true;
	};
	const bool use_game_thread = !getenv("M1_NO_GAME_THREAD") &&
#ifdef __ANDROID__
		true;
#else
		getenv("M1_MULTIPLAYER_GAME_THREAD") != nullptr;
#endif
	side_job game_worker;
	uint64_t ahead_frames = 0, ahead_lan_frames = 0, early_frames = 0;
	if (use_game_thread) {
		// Start before pinning the render thread so the worker retains the allowed CPU set.
		game_worker.start([] {});
		game_worker.wait();
	}
#ifdef __ANDROID__
	pin_render_thread();
	bool android_lan_active = false;
#endif
	while (running && (quit_after < 0 || frames < quit_after)) {
		const uint64_t trace_loop_ns = cabinet_trace ? SDL_GetTicksNS() : 0;
		uint64_t trace_clock_ns = 0, trace_elapsed_ns = 0, trace_paced_ns = 0, trace_picture_ns = 0;
		uint64_t trace_old_deadline = 0, trace_new_deadline = 0, trace_render_done = 0;
		uint64_t trace_present_begin = 0, trace_present_end = 0, trace_picture_sample = 0;
		double trace_nominal_hz = 0, trace_pacing_hz = 0, trace_measured_hz = 0, trace_base_picture_frame = -1;
		double trace_audio_frames = -1, trace_picture_frame = -1;
		int trace_vsync = -1, trace_visible = -1;
#ifdef REPLAY_DESKTOP_SHUTDOWN_TESTING
		if (frames >= 30 && getenv("M1_DESKTOP_SHUTDOWN_MARKER")) {
			const auto error = start_desktop_shutdown_fixture(cabinets[0]->machine, replay_save,
				data_dir, getenv("M1_DESKTOP_SHUTDOWN_MARKER"));
			if (!error.empty()) { fprintf(stderr, "desktop shutdown fixture: %s\n", error.c_str()); return 1; }
			fprintf(stderr, "desktop shutdown fixture: save blocked, sending quit event\n");
			SDL_Event event{};
			event.type = SDL_EVENT_QUIT;
			if (!SDL_PushEvent(&event)) { fprintf(stderr, "cannot send quit event: %s\n", SDL_GetError()); return 1; }
			unsetenv("M1_DESKTOP_SHUTDOWN_MARKER");
		}
#endif
		std::string replay_save_message;
		if (replay_save.poll(replay_save_message)) {
			if (replays) replays->refresh();
			show_replay_save_result(join_overlay, replay_save_message);
		}
		if (replays) replays->poll();
		poll_replay_load(join_overlay, replay_load, [&] {
			return cabinet_count == 1 && !network_cabinet.active() && lan.role() == LAN_OFF &&
				!cabinets[0]->replay_active && !cabinets[0]->game->in_active_race();
		}, saved_replay_requested);
		if (controller_restart_pending) {
			controller_restart_pending = false;
			restart_solo_race(true);
		}
#ifdef __ANDROID__
		const SDL_JoystickID next_touch_pad = android_touch_update();
		if (next_touch_pad != touch_pad_id) {
			if (claimed_pads[0] == touch_pad_id) claimed_pads[0] = 0;
			touch_pad_id = next_touch_pad;
			if (open_local_pads())
				for (int p = 0; p < cabinet_count; p++) cabinets[p]->pad = {};
		}
		const bool touch_replay_active = replay_active();
		if (!touch_pc_mode || *touch_pc_mode != pc_mode || touch_menu_open != join_overlay.is_open() ||
			touch_replay_open != touch_replay_active) {
			touch_menu_open = join_overlay.is_open();
			touch_pc_mode = pc_mode;
			touch_replay_open = touch_replay_active;
			android_touch_ui_state(touch_menu_open, *touch_pc_mode, touch_replay_active);
		}
#endif
		if (perf_enabled) ++perf_loops;
		const uint64_t lan_now = SDL_GetTicks();
		lan.status(!network_cabinet.active() && cabinets[0]->game->can_join_local_cabinet() ? 1 : 0);
		lan.update(lan_now);
#ifdef __ANDROID__
		const bool lan_active = lan.role() != LAN_OFF;
		if (lan_active != android_lan_active) {
			android_lan_active = lan_active;
			android_lan_discovery(lan_active);
		}
#endif
		if (lan_leave_requested) {
			lan_leave_requested = false;
			if (!finish_lan(true)) return 1;
		}
		if (lan_start_requested) {
			lan_start_requested = false;
			const auto members = lan.members();
			const auto shared = cabinets[0]->game->lan_settings();
			if (members.size() < 2 || members.size() > size_t(lan_capacity) || !std::all_of(members.begin(), members.end(),
					[](const auto &m) { return m.heard && m.status == 1; }) || shared.empty()) {
				lan.fail(lan_two_players ? "Two ready players are needed. Finish any local games first." :
					"Two to four ready racers are needed. Finish any local races first.");
			} else {
				std::vector<uint8_t> start(13 + shared.size());
				std::copy_n("M1LS", 4, start.begin());
				model1_link::put32(start.data() + 4, lan_fingerprint);
				model1_link::put32(start.data() + 8, uint32_t(SDL_GetTicksNS()));
				start[12] = uint8_t(shared.size());
				std::copy(shared.begin(), shared.end(), start.begin() + 13);
				lan.clear_error();
				lan.start(start);
			}
		}
		std::array<uint8_t, LAN_SETTINGS_MOST> start{};
		size_t start_size = 0;
		if (lan.started(start, start_size) && !prepare_lan(std::span(start).first(start_size))) {
			if (!finish_lan(false)) return 1;
		}
		if (network_cabinet.active() && !network_cabinet.update(lan, lan_now, cabinets[0]->machine)) {
			if (!finish_lan(false)) return 1;
		}
		if (network_cabinet.active() && network_cabinet.racers() != lan_racers) {
			if (lan_racers && network_cabinet.racers() < lan_racers)
				join_overlay.toast("A player disconnected. " + std::to_string(network_cabinet.racers()) +
					" players remain.", 8);
			lan_racers = network_cabinet.racers();
		}
		std::string lan_notice;
		if (network_cabinet.active()) {
			if (network_cabinet.countdown())
				lan_notice = "LAN: resuming in " + std::to_string(network_cabinet.countdown()) + "...";
			else if (network_cabinet.paused()) lan_notice = "LAN: paused by host";
			else lan_notice = cabinets[0]->game->local_boot_complete(cabinets[0]->machine) ?
				(lan_two_players ? "LAN linked game - host controls pause" : "LAN linked race - host controls pause") :
				"LAN: preparing cabinets...";
		}
		else if (lan.in_room()) lan_notice = "LAN room - open LAN in the menu to start or leave";
		if (!lan.error().empty()) lan_notice += (lan_notice.empty() ? "" : "\n") + lan.error();
		if (lan_notice != last_lan_notice) {
			last_lan_notice = lan_notice;
			if (network_cabinet.active()) fprintf(stderr, "%s\n", lan_notice.c_str());
			if (!lan_notice.empty()) join_overlay.toast(lan_notice, lan.error().empty() ? 4 : 8);
		}
		if (lan_now >= next_lan_menu) {
			join_overlay.update_page(lan_page());
			next_lan_menu = lan_now + 250;
		}
		// The desktop smoke tests use the same event timeline as the single-cabinet host.
		const char *events_at = getenv("M1_EVENTS_AT");
		const char *events_ms = getenv("M1_EVENTS_MS");
		uint64_t event_ms = SDL_GetTicks() - events_started;
		std::deque<std::string> injected_text;
		for (const char *events : {events_at, events_ms}) {
			if (!events || (events == events_ms && !timed_events_started)) continue;
			const bool timed = events == events_ms;
			event_ms = SDL_GetTicks() - events_started;
			for (const char *at = events; *at;) {
				int pass = -1;
				char name[32]{};
				int used = 0;
				if (sscanf(at, "%d:%31[^,]%n", &pass, name, &used) != 2) {
					fprintf(stderr, "two cabinets: invalid M1_EVENTS_AT timeline\n");
					return 2;
				}
				if (timed ? (uint64_t(pass) > last_event_ms && uint64_t(pass) <= event_ms) : pass == passes) {
					SDL_Event event{};
					if (!strcmp(name, "status")) {
						const auto status = cabinets[0]->game->local_status(cabinets[0]->machine);
						if (lan.role() != LAN_OFF)
							fprintf(stderr, "LAN: status cabinet=%d running=%d ticks=%llu phase=%02x participants=%u menu=%d frame=%d ready=%d paused=%d countdown=%d racers=%d\n",
								network_cabinet.player(), network_cabinet.running(),
								(unsigned long long)(cabinets[0]->machine.link() ? cabinets[0]->machine.link()->ticks() : 0),
								status.phase, status.participants,
								join_overlay.is_open(), frames, cabinets[0]->game->can_join_local_cabinet(),
								network_cabinet.paused(), network_cabinet.countdown(), network_cabinet.racers());
						fprintf(stderr, "two cabinets: status frame=%d cabinets=%d mode=%u phase=%02x join=%d role=%u fullscreen=%d arcade=%d icon=%d free_camera=%d menu=%d\n",
							frames, cabinet_count, cabinets[0]->machine.game_mode(),
							status.phase, join_pending, status.role,
							cabinets[0]->display->fullscreen.active(cabinets[0]->display->window),
							!pc_mode, cabinets[0]->display->icon_set, free_camera_machine(0).free_cam(), join_overlay.is_open());
						fprintf(stderr, "two cabinets: audio paused=%d queued=%d speed=%.2f replay=%d\n",
							audio ? int(SDL_AudioDevicePaused(SDL_GetAudioStreamDevice(audio.get()))) : -1,
							audio ? SDL_GetAudioStreamQueued(audio.get()) : -1,
							audio ? SDL_GetAudioStreamFrequencyRatio(audio.get()) : 0, replay_audio_eligible);
						for (int p = 0; p < cabinet_count; p++) {
							const auto cabinet_status = cabinets[p]->game->local_status(cabinets[p]->machine);
							fprintf(stderr, "two cabinets: player=%d phase=%02x subphase=%02x role=%u participants=%u machine_frame=%llu\n",
								p + 1, cabinet_status.phase, cabinet_status.subphase, cabinet_status.role,
								cabinet_status.participants, (unsigned long long)cabinets[p]->machine.frame_number());
							fprintf(stderr, "two cabinets: player=%d arcade_draws=%llu\n", p + 1,
								(unsigned long long)cabinets[p]->machine.m_work.arcade_draws);
							fprintf(stderr, "two cabinets: picture player=%d aspect=%.6f picture_shape=%d\n",
								p + 1, cabinets[p]->machine.aspect(), cabinets[p]->config.aspect);
							if (cabinets[p]->replay_active) {
								const auto &camera = cabinets[p]->replay_machine->replay_camera_override();
								fprintf(stderr, "two cabinets: replay player=%d position=%zu speed=%.2f paused=%d elapsed_ms=%llu length=%zu direction=%d view=%d\n",
									p + 1, cabinets[p]->replay_player->position(),
									cabinets[p]->replay_session->clock().speed(), cabinets[p]->replay_session->paused(),
									(unsigned long long)event_ms, cabinets[p]->replay_player->length(),
									cabinets[p]->replay_session->clock().direction(), camera ? camera->view : -1);
								const auto &picture = *cabinets[p]->replay_machine;
								fprintf(stderr, "two cabinets: replay raytracing shadows=%d reflections=%d shadow_half=%d reflection_half=%d gpu=%d\n",
									picture.rt_shadows_enabled(), picture.rt_reflections_enabled(),
									picture.rt_shadows_half(), picture.rt_reflections_half(), picture.gpu3d_on());
							}
						}
						if (cabinets[monitor_slot]) {
							auto &m = cabinets[monitor_slot]->machine;
							const auto monitor_status = cabinets[monitor_slot]->game->local_status(m);
							const auto link_status = pair->status(monitor_slot);
							fprintf(stderr, "Live Monitor: status role=%u id=%u racers=%u inputs=%02x/%02x/%02x "
								"ticks=%llu layout=%s audio=muted frame=%llu aspect=%.6f picture_shape=%d\n",
								monitor_status.role, link_status.id, link_status.participants,
								m.m_inputs[0], m.m_inputs[1], m.m_inputs[2],
								(unsigned long long)link_status.exchanges, monitor_above() ? "above" : "window",
								(unsigned long long)m.frame_number(), m.aspect(), cabinets[monitor_slot]->config.aspect);
						}
					} else if (!strcmp(name, "sleep")) {
						wake_clock = audio_wake_clock(audio_wake_clock::ticks() - 60000000000ull);
					} else if (!strcmp(name, "save")) {
						if (!save()) return 1;
					} else if (!strcmp(name, "autosave")) {
						autosave();
					} else if (!strcmp(name, "close")) {
						event.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED;
						event.window.windowID = SDL_GetWindowID(cabinets[cabinet_count - 1]->display->window);
					} else if (!strcmp(name, "close-monitor")) {
						if (!cabinets[monitor_slot] || monitor_above()) {
							fprintf(stderr, "Live Monitor: no spectator window to close\n");
							return 2;
						}
						event.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED;
						event.window.windowID = SDL_GetWindowID(cabinets[monitor_slot]->display->window);
					} else if (!strcmp(name, "pad2") || !strcmp(name, "pad3") || !strcmp(name, "pad4")) {
						if (!request_join(test_controller)) return 1;
					} else if (!strcmp(name, "replaylive") || !strcmp(name, "up-replaylive") ||
						!strcmp(name, "replayview") || !strcmp(name, "up-replayview")) {
						if (!pads[0]) {
							fprintf(stderr, "two cabinets: no test controller for replay trigger\n");
							return 2;
						}
						const bool released = !strncmp(name, "up-", 3);
						const char *action = released ? name + 3 : name;
						if (!SDL_SetJoystickVirtualAxis(SDL_GetGamepadJoystick(pads[0]),
							!strcmp(action, "replaylive") ? SDL_GAMEPAD_AXIS_RIGHT_TRIGGER : SDL_GAMEPAD_AXIS_LEFT_TRIGGER,
							released ? -32768 : 32767)) {
							fprintf(stderr, "two cabinets: test replay trigger: %s\n", SDL_GetError());
							return 1;
						}
						SDL_UpdateJoysticks();
					} else if (!strcmp(name, "share") || !strcmp(name, "replayx") || !strcmp(name, "replayrestart") ||
						!strcmp(name, "replaypause") || !strcmp(name, "replayend") ||
						!strcmp(name, "replayslower") || !strcmp(name, "replayfaster") ||
						!strcmp(name, "dpadleft") || !strcmp(name, "dpadright") ||
						!strcmp(name, "dpadup") || !strcmp(name, "dpaddown")) {
						if (!pads[0]) {
							fprintf(stderr, "two cabinets: no test controller for d-pad input\n");
							return 2;
						}
						event.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN;
						event.gbutton.which = SDL_GetGamepadID(pads[0]);
						event.gbutton.down = true;
						event.gbutton.button = !strcmp(name, "share") ? SDL_GAMEPAD_BUTTON_MISC1 :
							!strcmp(name, "replayx") ? SDL_GAMEPAD_BUTTON_WEST :
							!strcmp(name, "replayrestart") ? SDL_GAMEPAD_BUTTON_NORTH :
							!strcmp(name, "replaypause") ? SDL_GAMEPAD_BUTTON_SOUTH :
							!strcmp(name, "replayend") ? SDL_GAMEPAD_BUTTON_EAST :
							!strcmp(name, "replayslower") ? SDL_GAMEPAD_BUTTON_LEFT_SHOULDER :
							!strcmp(name, "replayfaster") ? SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER :
							!strcmp(name, "dpadleft") ? SDL_GAMEPAD_BUTTON_DPAD_LEFT :
							!strcmp(name, "dpadright") ? SDL_GAMEPAD_BUTTON_DPAD_RIGHT :
							!strcmp(name, "dpadup") ? SDL_GAMEPAD_BUTTON_DPAD_UP : SDL_GAMEPAD_BUTTON_DPAD_DOWN;
					} else if (!strcmp(name, "holdmenu1") || !strcmp(name, "upmenu1")) {
						if (!pads[0] || !SDL_SetJoystickVirtualButton(SDL_GetGamepadJoystick(pads[0]),
							SDL_GAMEPAD_BUTTON_BACK, !strcmp(name, "holdmenu1"))) {
							fprintf(stderr, "two cabinets: test menu hold: %s\n", SDL_GetError());
							return 1;
						}
						SDL_UpdateJoysticks();
					} else if (!strcmp(name, "tap1") || !strcmp(name, "tap2") ||
						!strcmp(name, "tap3") || !strcmp(name, "tap4") || !strcmp(name, "menu1") ||
						!strcmp(name, "menucombo1")) {
						const bool combo = !strcmp(name, "menucombo1");
						const bool menu_tap = !strcmp(name, "menu1");
						const int p = menu_tap || combo ? 0 : name[3] - '1';
						auto *pad = SDL_OpenGamepad(close_pads.test_pads[p]);
						if (!pad) {
							fprintf(stderr, "two cabinets: open test pad for tap: %s\n", SDL_GetError());
							return 1;
						}
						auto *joystick = SDL_GetGamepadJoystick(pad);
						auto set_button = [&](SDL_GamepadButton button, bool down) {
							if (!SDL_SetJoystickVirtualButton(joystick, button, down)) {
								fprintf(stderr, "two cabinets: test pad tap: %s\n", SDL_GetError());
								return false;
							}
							SDL_UpdateJoysticks();
							return true;
						};
						const auto button = menu_tap || combo ? SDL_GAMEPAD_BUTTON_BACK : SDL_GAMEPAD_BUTTON_START;
						const bool ok = set_button(button, true) &&
							(!combo || (set_button(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, true) &&
								set_button(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, false))) &&
							set_button(button, false);
						SDL_CloseGamepad(pad);
						if (!ok) return 1;
					} else if (!strcmp(name, "latepads") || !strcmp(name, "tappads") ||
						!strcmp(name, "testpads") || !strcmp(name, "fourpads")) {
						SDL_VirtualJoystickDesc desc;
						SDL_INIT_INTERFACE(&desc);
						desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
						desc.vendor_id = 0x1209;
						desc.product_id = 1;
						desc.name = "Split-screen regression pad";
						desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
						desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
						desc.axis_mask = (1u << SDL_GAMEPAD_AXIS_COUNT) - 1;
						desc.button_mask = (1u << SDL_GAMEPAD_BUTTON_COUNT) - 1;
						for (int p = 0; p < (!strcmp(name, "fourpads") ? 4 : 2); p++) {
							auto &id = close_pads.test_pads[p];
							id = SDL_AttachVirtualJoystick(&desc);
							if (!id) {
								fprintf(stderr, "two cabinets: attach test controller: %s\n", SDL_GetError());
								return 1;
							}
						}
						if (!strcmp(name, "fourpads")) {
							open_local_pads();
							at += used;
							if (*at == ',') ++at;
							continue;
						}
						close_pads.test_joystick = SDL_OpenJoystick(close_pads.test_pads[1]);
						const bool tap = !strcmp(name, "tappads");
						if (tap) {
							close_pads.test_gamepad = SDL_OpenGamepad(close_pads.test_pads[1]);
							if (!close_pads.test_gamepad) {
								fprintf(stderr, "two cabinets: open test gamepad: %s\n", SDL_GetError());
								return 1;
							}
						}
						if (!close_pads.test_joystick ||
							!SDL_SetJoystickVirtualButton(close_pads.test_joystick, SDL_GAMEPAD_BUTTON_START,
								strcmp(name, "testpads") != 0)) {
							fprintf(stderr, "two cabinets: test controller Start: %s\n", SDL_GetError());
							return 1;
						}
						SDL_UpdateJoysticks();
						if (tap) {
							if (!SDL_SetJoystickVirtualButton(close_pads.test_joystick, SDL_GAMEPAD_BUTTON_START, false)) {
								fprintf(stderr, "two cabinets: release test controller Start: %s\n", SDL_GetError());
								return 1;
							}
							SDL_UpdateJoysticks();
						}
						SDL_FlushEvent(SDL_EVENT_JOYSTICK_ADDED);
						SDL_FlushEvent(SDL_EVENT_GAMEPAD_ADDED);
						SDL_FlushEvent(SDL_EVENT_GAMEPAD_REMAPPED);
					} else if (!strcmp(name, "unplug1") || !strcmp(name, "unplug2") ||
						!strcmp(name, "unplug3") || !strcmp(name, "unplug4")) {
						const int p = name[6] - '1';
						if (!SDL_DetachVirtualJoystick(close_pads.test_pads[p])) {
							fprintf(stderr, "two cabinets: disconnect test controller: %s\n", SDL_GetError());
							return 1;
						}
						close_pads.test_pads[p] = 0;
					} else if (!strcmp(name, "disconnect2")) {
						event.type = SDL_EVENT_GAMEPAD_REMOVED;
						event.gdevice.which = test_controller;
					} else if (!strcmp(name, "resize") || !strcmp(name, "resize-monitor")) {
						const bool monitor = !strcmp(name, "resize-monitor");
						if (monitor && (!cabinets[monitor_slot] || monitor_above())) {
							fprintf(stderr, "Live Monitor: no spectator window to resize\n");
							return 2;
						}
						auto *window = cabinets[monitor ? monitor_slot : cabinet_count - 1]->display->window;
						if (!SDL_SetWindowSize(window, 800, 450)) {
							fprintf(stderr, "two cabinets: resize: %s\n", SDL_GetError());
							return 1;
						}
					} else if (!strncmp(name, "click-", 6)) {
						int x = 0, y = 0;
						if (sscanf(name, "click-%d-%d", &x, &y) != 2) {
							fprintf(stderr, "two cabinets: invalid mouse click timeline\n");
							return 2;
						}
						event.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
						event.button.windowID = SDL_GetWindowID(cabinets[0]->display->window);
						event.button.button = SDL_BUTTON_LEFT;
						event.button.x = float(x);
						event.button.y = float(y);
						event.button.down = true;
						if (!SDL_PushEvent(&event)) {
							fprintf(stderr, "two cabinets: inject mouse click: %s\n", SDL_GetError());
							return 1;
						}
						event.type = SDL_EVENT_MOUSE_BUTTON_UP;
						event.button.down = false;
					} else if (!strncmp(name, "text-", 5)) {
						injected_text.emplace_back(name + 5);
						event.type = SDL_EVENT_TEXT_INPUT;
						event.text.windowID = SDL_GetWindowID(cabinets[0]->display->window);
						event.text.text = injected_text.back().c_str();
					} else {
						const bool released = !strncmp(name, "up-", 3);
						event.type = released ? SDL_EVENT_KEY_UP : SDL_EVENT_KEY_DOWN;
						event.key.windowID = SDL_GetWindowID(cabinets[0]->display->window);
						event.key.scancode = SDL_GetScancodeFromName(released ? name + 3 : name);
						event.key.key = SDL_GetKeyFromScancode(event.key.scancode, SDL_KMOD_NONE, true);
						event.key.down = !released;
						if (!strcmp(name, "alt-return")) {
							event.key.scancode = SDL_SCANCODE_RETURN;
							event.key.key = SDLK_RETURN;
							event.key.mod = SDL_KMOD_ALT;
						}
					}
					if (event.type && !SDL_PushEvent(&event)) { fprintf(stderr, "two cabinets: inject event: %s\n", SDL_GetError()); return 1; }
					// A frame-driven bootstrap can precede a wall-clock playback timeline.
					if (!timed && events_ms && at[used] == '\0') {
						events_started = SDL_GetTicks();
						last_event_ms = 0;
						timed_events_started = true;
					}
				}
				at += used;
				if (*at == ',') ++at;
			}
		}
		++passes;
		last_event_ms = event_ms;
		SDL_Event event;
		while (SDL_PollEvent(&event)) {
			log_display_event(event, cabinets[0]->display->window, cabinets[0]->display->renderer, display_trace);
			if (trace_input && (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN ||
				event.type == SDL_EVENT_GAMEPAD_BUTTON_UP)) {
				const auto button = SDL_GamepadButton(event.gbutton.button);
				const char *name = SDL_GetGamepadStringForButton(button);
				fprintf(stderr, "input: time=%llu controller=%u button=%s %s player1=%u player2=%u "
					"start1=%d start2=%d menu=%d cabinets=%d join=%d can_join=%d\n",
					static_cast<unsigned long long>(SDL_GetTicks()), unsigned(event.gbutton.which),
					name ? name : "unknown", event.gbutton.down ? "down" : "up",
					pads[0] ? unsigned(SDL_GetGamepadID(pads[0])) : 0,
					pads[1] ? unsigned(SDL_GetGamepadID(pads[1])) : 0,
					bindings[0].pad[C_START], bindings[1].pad[C_START],
					join_overlay.is_open(), cabinet_count, join_pending,
					cabinets[0]->game->can_join_local_cabinet());
			}
			if (menu_failed) return 1;
			if (event.type == SDL_EVENT_KEY_UP && event.key.scancode == SDL_SCANCODE_TAB) fast_forward = false;
			if (layout != cabinet_layout::windows && event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat &&
				join_overlay.is_open() && !join_overlay.capturing() && fullscreen_key(event.key) &&
				event.key.scancode != SDL_SCANCODE_F) {
				if (!set_fullscreen(!cabinets[0]->display->fullscreen.active(cabinets[0]->display->window))) return 1;
				join_overlay.refresh();
				continue;
			}
			if (join_overlay.handle_event(event)) continue;
			if (event.type == SDL_EVENT_GAMEPAD_BUTTON_UP && event.gbutton.button == SDL_GAMEPAD_BUTTON_BACK) {
				for (int p = 0; p < cabinet_count; ++p)
					if (pads[p] && SDL_GetGamepadID(pads[p]) == event.gbutton.which &&
						!is_touch_gamepad(pads[p], touch_pad_id) &&
						(paused || cabinets[p]->replay_active ||
						 (cabinet_count == 1 && !network_cabinet.active() && lan.role() == LAN_OFF &&
						  cabinets[p]->game->replay() && cabinets[p]->game->in_active_race() &&
						  pad_binding(p, C_MENU) == SDL_GAMEPAD_BUTTON_BACK))) {
						auto &state = cabinets[p]->pad;
						if (state.back_was && !state.back_combo) open_menu(false);
						state.back_was = state.back_combo = false;
					}
			}
			if (cabinets[monitor_slot] && !monitor_above() && event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED &&
				event.window.windowID == SDL_GetWindowID(cabinets[monitor_slot]->display->window)) {
				cabinets[0]->config.live_monitor = 0;
				cabinets[0]->settings_dirty = true;
				if (!reset_both(false)) return 1;
				continue;
			}
			if (event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) running = false;
			else if (event.type == SDL_EVENT_DID_ENTER_FOREGROUND) {
				const bool replay_active_now = replay_active();
				sound_recovery.update(audio, sound_spec, hidden ? 0 : 1,
					(!paused || replay_active_now) && !menu_plays_attract, SDL_GetTicks(), true,
					(paused && !replay_active_now) || menu_plays_attract);
				frame_clock.reset();
				last = SDL_GetTicksNS();
			}
			else if (event.type == SDL_EVENT_GAMEPAD_ADDED || event.type == SDL_EVENT_GAMEPAD_REMOVED ||
					 event.type == SDL_EVENT_GAMEPAD_REMAPPED || event.type == SDL_EVENT_JOYSTICK_ADDED ||
					 event.type == SDL_EVENT_JOYSTICK_REMOVED) {
				int disconnected_player = -1;
				if (on_demand && !network_cabinet.active() && event.type == SDL_EVENT_GAMEPAD_REMOVED)
					for (int p = 0; p < cabinet_count; p++)
						if ((pads[p] && SDL_GetGamepadID(pads[p]) == event.gdevice.which) ||
							claimed_pads[p] == event.gdevice.which || joined_controllers[p] == event.gdevice.which)
							disconnected_player = p;
				open_local_pads();
				if (on_demand && event.type == SDL_EVENT_GAMEPAD_REMOVED) {
					if (join_pending && queued_controller == event.gdevice.which) {
						if (!cancel_pending_join()) return 1;
					} else if (disconnected_player >= 0 && cabinet_count > 1) {
						if (local_info->solo_on_controller_disconnect) {
							if (!remove_disconnected_player(disconnected_player)) return 1;
						} else {
							fprintf(stderr, "two cabinets: player %d controller disconnected; keeping split-screen session\n",
								disconnected_player + 1);
						}
					}
				}
			}
			else if (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
				bool replay_active = false;
				replay_session *active_session = nullptr;
				for (int p = 0; p < cabinet_count; p++)
					if (cabinets[p]->replay_active) {
						replay_active = true;
						if (!active_session) active_session = cabinets[p]->replay_session.get();
					}
				const auto global_action = active_session
					? active_session->global_button_action(SDL_GamepadButton(event.gbutton.button))
					: replay_control_action::none;
				if (global_action == replay_control_action::pause) {
					pause_race_replays();
					continue;
				}
				if (global_action == replay_control_action::toggle_speed) {
					change_replay_speed(0);
					continue;
				}
				const auto replay_pad = std::find_if(pads, pads + cabinet_count, [&](SDL_Gamepad *pad) {
					return pad && SDL_GetGamepadID(pad) == event.gbutton.which;
				});
				if (replay_active && replay_pad != pads + cabinet_count) {
					const int player = int(replay_pad - pads);
					const auto button = SDL_GamepadButton(event.gbutton.button);
					const bool touch = is_touch_gamepad(*replay_pad, touch_pad_id);
					const bool view_held = player_controls::pad_down(*replay_pad, SDL_GAMEPAD_BUTTON_BACK);
					const auto *control_session = cabinets[player]->replay_active
						? cabinets[player]->replay_session.get() : active_session;
					const auto action = control_session->button_action(button,
						SDL_GetGamepadButtonLabel(*replay_pad, button), touch, view_held);
					if ((action == replay_control_action::end || action == replay_control_action::menu) &&
						solo_race_replay()) {
						open_menu(false);
						continue;
					}
					if (touch || !join_overlay.is_open()) {
						auto &state = cabinets[player]->pad;
						if (!touch && button == SDL_GAMEPAD_BUTTON_BACK) {
							state.back_was = true;
							state.back_combo = false;
							continue;
						}
						if (!touch && view_held) {
							state.back_combo = true;
						}
						switch (action) {
						case replay_control_action::toggle_inputs: toggle_replay_hud(); continue;
						case replay_control_action::pause: pause_race_replays(); continue;
						case replay_control_action::menu: open_menu(false); continue;
						case replay_control_action::end:
							stop_race_replays();
							if (!touch && join_overlay.ready()) join_overlay.toast("Replay closed; live race restored");
							continue;
						case replay_control_action::restart: restart_race_replays(); continue;
						case replay_control_action::slower: change_replay_speed(-1); continue;
						case replay_control_action::faster: change_replay_speed(1); continue;
						case replay_control_action::rewind: rewind_race_replays(player); continue;
						case replay_control_action::forward_direction: change_replay_direction(1); continue;
						case replay_control_action::forward:
							forward_race_replays(player);
							continue;
						case replay_control_action::previous_car: change_cabinet_replay_target(player, -1); continue;
						case replay_control_action::next_car: change_cabinet_replay_target(player, 1); continue;
						default: break;
						}
					}
				}
				if ((!pads[0] || SDL_GetGamepadID(pads[0]) != event.gbutton.which) &&
					(!pads[1] || SDL_GetGamepadID(pads[1]) != event.gbutton.which) &&
					open_local_pads()) {
					for (int p = 0; p < cabinet_count; p++) cabinets[p]->pad = {};
					join_overlay.refresh();
				}
				if (!join_overlay.is_open() && event.gbutton.button == SDL_GAMEPAD_BUTTON_BACK)
					for (int p = 0; p < cabinet_count; ++p)
						if (pads[p] && SDL_GetGamepadID(pads[p]) == event.gbutton.which &&
							!is_touch_gamepad(pads[p], touch_pad_id) &&
							(paused || (cabinet_count == 1 && !network_cabinet.active() && lan.role() == LAN_OFF &&
							 cabinets[p]->game->replay() && cabinets[p]->game->in_active_race() &&
							 pad_binding(p, C_MENU) == SDL_GAMEPAD_BUTTON_BACK))) {
							cabinets[p]->pad.back_was = true;
							cabinets[p]->pad.back_combo = false;
							cabinets[p]->pad.back_hold.started = SDL_GetTicks();
						}
				if (!join_overlay.is_open() && !replay_active && cabinet_count == 1 &&
					!network_cabinet.active() && lan.role() == LAN_OFF &&
					cabinets[0]->game->replay() && cabinets[0]->game->in_active_race() && pads[0] &&
					SDL_GetGamepadID(pads[0]) == event.gbutton.which && cabinets[0]->pad.back_was &&
					back_combo_button(event.gbutton.button))
					cabinets[0]->pad.back_combo = true;
				if (join_overlay.ready() && !join_overlay.is_open() && !replay_active && cabinet_count == 1 &&
					!network_cabinet.active() && lan.role() == LAN_OFF &&
					cabinets[0]->game->replay() && cabinets[0]->game->in_active_race() &&
					event.gbutton.button == SDL_GAMEPAD_BUTTON_START && pads[0] &&
					SDL_GetGamepadID(pads[0]) == event.gbutton.which) {
					open_menu(false);
					continue;
				}
				if (join_overlay.ready() && !join_overlay.is_open())
					for (int p = 0; p < cabinet_count; p++)
						if (pads[p] && SDL_GetGamepadID(pads[p]) == event.gbutton.which &&
							pad_binding(p, C_MENU) == event.gbutton.button &&
							!(event.gbutton.button == SDL_GAMEPAD_BUTTON_BACK &&
							  !is_touch_gamepad(pads[p], touch_pad_id))) {
							open_menu(false);
							break;
						}
				for (int p = 0; p < max_players; p++)
					if (pads[p] && SDL_GetGamepadID(pads[p]) == event.gbutton.which &&
						pad_binding(p, C_START) == event.gbutton.button) {
						if (!controller_start(p)) return 1;
						break;
					}
			}
			else if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat) {
				if (event.key.scancode == SDL_SCANCODE_ESCAPE && !join_overlay.is_open()) {
					open_menu(false);
					continue;
				}
				int replay_player = -1;
				for (int p = 0; p < cabinet_count; p++)
					if (cabinets[p]->replay_active) { replay_player = p; break; }
				const bool replay_active = replay_player >= 0;
				const auto replay_key = replay_active
					? cabinets[replay_player]->replay_session->key_action(cabinets[replay_player]->game->controls(),
						bindings[replay_player], event.key.scancode, event.key.mod, join_overlay.is_open())
					: replay_control_action::none;
				if (replay_active && !join_overlay.is_open()) {
					if (replay_key == replay_control_action::toggle_inputs) {
						toggle_replay_hud();
						continue;
					}
					bool camera_key = false;
					for (int p = 0; p < cabinet_count; p++)
						if (cabinets[p]->replay_active &&
							cabinets[p]->replay_session->key_action(cabinets[p]->game->controls(),
								bindings[p], event.key.scancode, event.key.mod, false) == replay_control_action::camera_key) {
							if (!cabinets[p]->replay_camera_was)
								change_cabinet_replay_camera(p, replay_session::camera_action::vr_view);
							cabinets[p]->replay_camera_was = true;
							camera_key = true;
						}
					if (camera_key) continue;
					if (replay_key == replay_control_action::camera_live) {
						for (int p = 0; p < cabinet_count; p++)
							change_cabinet_replay_camera(p, replay_session::camera_action::toggle_live);
						continue;
					}
					if (replay_key == replay_control_action::restart) {
						restart_race_replays();
						continue;
					}
					if (replay_key == replay_control_action::pause) {
						pause_race_replays();
						continue;
					}
				}
				if (replay_key == replay_control_action::pause) {
					pause_race_replays();
					continue;
				}
				if (replay_key == replay_control_action::toggle_speed && free_camera_machine(0).free_cam()) {
					for (int p = 0; p < instance_count(); p++) {
						if (!cabinets[p]) continue;
						auto &camera = free_camera_machine(p);
						if (camera.free_cam()) {
							camera.free_cam_reset();
							camera.redraw();
						}
					}
					next_picture = {};
					continue;
				}
				if (replay_key == replay_control_action::toggle_speed) {
					change_replay_speed(0);
					continue;
				}
				if (replay_active && free_camera_machine(0).free_cam() &&
					(replay_key == replay_control_action::rewind || replay_key == replay_control_action::forward ||
					 replay_key == replay_control_action::faster || replay_key == replay_control_action::slower))
					continue;
				if (replay_active && !free_camera_machine(0).free_cam() &&
					(replay_key == replay_control_action::rewind || replay_key == replay_control_action::forward)) {
					if (replay_key == replay_control_action::rewind) rewind_race_replays(replay_player);
					else forward_race_replays(replay_player);
					continue;
				}
				if (replay_active && !free_camera_machine(0).free_cam() &&
					(replay_key == replay_control_action::faster || replay_key == replay_control_action::slower)) {
					change_replay_speed(replay_key == replay_control_action::faster ? 1 : -1);
					continue;
				}
				if (event.key.scancode == SDL_SCANCODE_F4 && !join_overlay.is_open()) {
					const bool enabled = !free_camera_machine(0).free_cam();
					set_free_camera(enabled);
					fprintf(stderr, "two cabinets: free camera %s\n", enabled ? "on" : "off");
					continue;
				}
				if (on_demand && event.key.scancode == bindings[1].key[C_START] && !request_join()) return 1;
				for (int p = 0; p < cabinet_count; p++)
					if (event.key.scancode == bindings[p].key[C_START]) {
						if (p == 0) player1_started = true;
						cabinets[p]->pad.start_delay = 0;
					}
				if ((!replay_active && event.key.scancode == SDL_SCANCODE_P) ||
					replay_key == replay_control_action::end) {
					if (host_game().name == "vr" && !replay_active && !paused) {
						bool attract = true;
						for (int p = 0; p < cabinet_count; ++p)
							attract &= cabinets[p]->game->in_attract_mode();
						if (attract) continue;
					}
					if (network_cabinet.active() && !replay_active) {
						if (network_cabinet.host()) network_cabinet.pause(!network_cabinet.paused() ||
							network_cabinet.countdown() != 0, SDL_GetTicks());
						else join_overlay.toast("Only the host can pause or resume the LAN race.");
						continue;
					}
					if (!replay_active && join_overlay.ready() && cabinet_count == 1 && lan.role() == LAN_OFF &&
						cabinets[0]->game->replay() && cabinets[0]->game->in_active_race()) {
						open_menu(false);
						continue;
					}
					if (replay_active) {
						if (solo_race_replay()) {
							open_menu(false);
							continue;
						}
						stop_race_replays();
						paused = false;
					} else if (!paused && cabinet_count == 1 &&
						!cabinets[0]->machine.free_cam() &&
						race_replay_available(*cabinets[0]->game)) {
						start_race_replays(true);
						paused = true;
					} else paused = !paused;
					fprintf(stderr, "local session: %s at frame %d (player cabinets=%d, live monitor=%s, retired cabinets=%zu)\n",
						paused ? "paused" : "resumed", frames, cabinet_count,
						cabinets[monitor_slot] ? "on" : "off", retired_cabinets.size());
					if (audio) SDL_ClearAudioStream(audio.get());
				} else if (event.key.scancode == SDL_SCANCODE_F3 &&
						   (event.key.mod & SDL_KMOD_SHIFT) && cabinets[0]->game->supports_quick_restart_race()) {
					restart_solo_race(false);
					continue;
				} else if (event.key.scancode == SDL_SCANCODE_F3) {
					if (network_cabinet.active()) { join_overlay.toast("Leave the LAN room before resetting."); continue; }
					if (!reset_both()) return 1;
				} else if (event.key.scancode == SDL_SCANCODE_F5) {
					const int scale = cabinets[0]->config.scale % 6 + 1;
					for (int p = 0; p < cabinet_count; p++) cabinets[p]->config.scale = scale;
					apply_shared_settings();
				} else if (event.key.scancode == SDL_SCANCODE_F6) {
					set_shape((cabinets[0]->config.aspect + 1) % N_ASPECTS);
				} else if (event.key.scancode == SDL_SCANCODE_F9) {
					perf_enabled = !perf_enabled;
					for (int p = 0; p < cabinet_count; p++) {
						cabinets[p]->config.timings = perf_enabled;
						cabinets[p]->settings_dirty = true;
						if (!perf_enabled && !SDL_SetWindowTitle(cabinets[p]->display->window, host_window_title())) {
							fprintf(stderr, "two cabinets: window title: %s\n", SDL_GetError());
							return 1;
						}
					}
					reset_perf();
				} else if (event.key.scancode == SDL_SCANCODE_F12) {
					screenshot_pending = true;
					next_picture = {};
				} else if (event.key.scancode == SDL_SCANCODE_TAB) {
					if (network_cabinet.active()) continue;
					fast_forward = true;
					if (audio) SDL_ClearAudioStream(audio.get());
				} else if (layout != cabinet_layout::windows && event.key.scancode == SDL_SCANCODE_F7) {
					layout = layout == cabinet_layout::side_by_side ? cabinet_layout::top_bottom : cabinet_layout::side_by_side;
					next_picture = {};
					fprintf(stderr, "two cabinets: layout %s\n", layout == cabinet_layout::side_by_side ? "side-by-side" : "top-bottom");
				} else if (layout != cabinet_layout::windows && fullscreen_key(event.key)) {
					if (!set_fullscreen(!cabinets[0]->display->fullscreen.active(cabinets[0]->display->window))) return 1;
				}
			} else if (event.type == SDL_EVENT_RENDER_DEVICE_RESET) {
				for (int p = 0; p < instance_count(); p++)
					if (cabinets[p] && cabinets[p]->display) {
						cabinets[p]->display->crt_paint.lost();
						cabinets[p]->display->screen_picture.release();
					}
				for (int p = 0; p < instance_count(); p++) {
					if (!cabinets[p]) continue;
					auto &c = cabinets[p];
					if (c->texture) SDL_DestroyTexture(c->texture);
					c->texture = nullptr;
					if (c->compose_enabled) {
						unwrap_gpu_targets(*c);
						c->machine.set_gpu3d(nullptr);
						c->gpu.reset();
						c->gpu_enabled = c->gpu_shared = false;
						c->machine.set_gpu3d_target(false);
						c->machine.set_gpu_edge(false);
						c->machine.set_parts_mode(false);
						c->compose_enabled = false;
						c->composed = false;
						c->compose.release();
						fprintf(stderr, "two cabinets: renderer reset; drawing whole pictures until restart\n");
					}
				}
			}
		}
		const bool replay_menu_held = join_overlay.is_open() || menu_was_open;
		if (join_overlay.is_open() != menu_was_open) {
			menu_was_open = join_overlay.is_open();
			const bool attract_menu = menu_plays_attract;
			if (!menu_was_open) menu_plays_attract = false;
			if (network_cabinet.active() && network_cabinet.host() && !attract_menu)
				network_cabinet.pause(menu_was_open, SDL_GetTicks());
			paused = ((menu_was_open && !menu_plays_attract) || replay_pauses_live) && !network_cabinet.active();
			if (audio) {
				if (menu_was_open && menu_plays_attract && !SDL_ClearAudioStream(audio.get()))
					fprintf(stderr, "two cabinets: cannot clear audio for the menu: %s\n", SDL_GetError());
				if ((paused && !replay_active()) || network_cabinet.paused() || menu_plays_attract)
					SDL_PauseAudioStreamDevice(audio.get());
				else SDL_ResumeAudioStreamDevice(audio.get());
			}
			if (!menu_was_open) {
				bool game_restart = game_reset_requested;
				game_reset_requested = false;
				if (monitor_change_requested) {
					const bool wanted = cabinets[0]->config.live_monitor != 0;
					game_restart = game_restart || wanted != bool(cabinets[monitor_slot]);
					if (wanted == bool(cabinets[monitor_slot]) && !monitor_display()) return 1;
					monitor_change_requested = false;
				}
				if (play_style_restart) {
					for (int p = 0; p < instance_count(); p++) if (cabinets[p]) cabinets[p]->game->booted();
					play_style_restart = false;
				}
				for (int p = 0; p < cabinet_count; p++) {
					const auto restart = cabinets[p]->game->menu_closed();
					code_restart[p] = restart == game_host::restart::game_and_code;
					game_restart = restart != game_host::restart::none || game_restart;
				}
				for (int p = 1; p < instance_count(); p++)
					if (cabinets[p]) game_restart = cabinets[p]->game->sync_shared_settings(cabinets[0]->machine) || game_restart;
				bool dirty = false;
				for (int p = 0; p < instance_count(); p++) if (cabinets[p]) dirty = dirty || cabinets[p]->settings_dirty;
				if (dirty && quit_after < 0 && !save()) return 1;
				const bool quit_race = quit_race_requested;
				quit_race_requested = false;
				if (quit_race) {
					stop_race_replays();
					paused = false;
					if (network_cabinet.active()) {
						if (!finish_lan(true, false)) return 1;
					} else game_restart = true;
					if (audio) SDL_ResumeAudioStreamDevice(audio.get());
				}
				if (shape_restart || game_restart || remove_player2_requested) {
					shape_restart = false;
					if (!reset_both(remove_player2_requested)) return 1;
					if (remove_player2_requested) {
						remove_player2_requested = false;
						join_start_was = true;
						fprintf(stderr, "two cabinets: player 2 removed from menu; returned to solo play\n");
					}
				}
				if (service_menu_player >= 0) {
					cabinets[service_menu_player]->service.test_pending = true;
					service_menu_player = -1;
				}
				for (int p = 0; p < cabinet_count; p++) {
					cabinets[p]->settings_dirty = false;
					cabinets[p]->pad = {};
					cabinets[p]->pad.menu_was = cabinets[p]->pad.back_was =
						cabinets[p]->pad.back_combo = cabinets[p]->pad.start_was = true;
				}
				next_picture = {};
				frame_clock.reset();
				last = SDL_GetTicksNS();
			}
		}
		if (prepare_pause_replay) {
			prepare_pause_replay = false;
			start_race_replays(true);
			if (!cabinets[0]->replay_active) {
				paused = true;
				if (audio) SDL_PauseAudioStreamDevice(audio.get());
			}
		}
		if (resume_requested) {
			resume_requested = false;
			stop_race_replays();
			if (!network_cabinet.active()) {
				paused = false;
				frame_clock.reset();
				last = SDL_GetTicksNS();
				if (audio) SDL_ResumeAudioStreamDevice(audio.get());
			}
		}
		if (restart_race_requested) {
			restart_race_requested = false;
			stop_race_replays();
			paused = false;
			restart_solo_race(true);
			if (audio) SDL_ResumeAudioStreamDevice(audio.get());
		}
		if (saved_replay_requested) {
			auto recording = std::move(saved_replay_requested);
			start_race_replays(false, true, std::move(recording));
		} else if (watch_replay_requested) {
			watch_replay_requested = false;
			start_race_replays(false, true);
		}
		if (lan_open_requested) {
			lan_open_requested = false;
			ensure_lan_name();
			menu_plays_attract = lan_open_plays_attract && !paused &&
				(!network_cabinet.active() || host_game().name == "vr") &&
				!cabinets[0]->replay_active;
			join_overlay.open(main_page(), !menu_plays_attract);
			join_overlay.push(lan_page());
		}
		if (((join_overlay.is_open() && !menu_plays_attract) || replay_pauses_live) && !network_cabinet.active()) paused = true;
		if (network_cabinet.active()) paused = network_cabinet.paused();
		const bool lan_paused = network_cabinet.active() && paused;
		if (lan_paused != lan_was_paused) {
			lan_was_paused = lan_paused;
			frame_clock.reset();
			last = SDL_GetTicksNS();
			next_picture = {};
			if (audio) {
				SDL_ClearAudioStream(audio.get());
				if ((paused && !replay_active()) || menu_plays_attract) SDL_PauseAudioStreamDevice(audio.get());
				else SDL_ResumeAudioStreamDevice(audio.get());
			}
		}
		if (!running) break;
		const uint64_t camera_now = SDL_GetTicksNS();
		const float camera_dt = float(std::clamp(double(camera_now - free_cam_last) / 1e9, 0.0, 0.1));
		free_cam_last = camera_now;
		if (free_camera_machine(0).free_cam() && !join_overlay.is_open()) {
			const bool *keys = SDL_GetKeyboardState(nullptr);
			const float speed = keys[SDL_SCANCODE_LSHIFT] || keys[SDL_SCANCODE_RSHIFT] ? 4.0f : 1.0f;
			const float forward = float(int(keys[SDL_SCANCODE_W]) - int(keys[SDL_SCANCODE_S])) * 35.0f * speed * camera_dt;
			const float right = float(int(keys[SDL_SCANCODE_D]) - int(keys[SDL_SCANCODE_A])) * 35.0f * speed * camera_dt;
			const float up = float(int(keys[SDL_SCANCODE_E]) - int(keys[SDL_SCANCODE_Q])) * 35.0f * speed * camera_dt;
			const float yaw = float(int(keys[SDL_SCANCODE_RIGHT]) - int(keys[SDL_SCANCODE_LEFT])) * 1.5f * camera_dt;
			const float pitch = float(int(keys[SDL_SCANCODE_UP]) - int(keys[SDL_SCANCODE_DOWN])) * 1.5f * camera_dt;
			if (forward || right || up || yaw || pitch) {
				for (int p = 0; p < instance_count(); p++)
					if (cabinets[p]) {
						auto &camera = free_camera_machine(p);
						camera.free_cam_move(forward, right, up, yaw, pitch);
						camera.redraw();
					}
				next_picture = {};
			}
		}
		if (shape_restart && !join_overlay.is_open()) {
			shape_restart = false;
			if (!reset_both(false)) return 1;
		}
		if (SDL_GetTicks() >= next_pad_scan) {
			if (open_local_pads()) {
				for (int p = 0; p < cabinet_count; p++) cabinets[p]->pad = {};
				join_overlay.refresh();
			}
			next_pad_scan = SDL_GetTicks() + 1000;
		}
		if (on_demand && cabinet_count < max_players && lan.role() == LAN_OFF && !join_overlay.is_open()) {
			const bool *keys = SDL_GetKeyboardState(nullptr);
			const bool key_start = bindings[cabinet_count].key[C_START] != SDL_SCANCODE_UNKNOWN &&
				keys[bindings[cabinet_count].key[C_START]];
			int player = -1;
			for (int p = player1_started ? cabinet_count : 0; p < max_players; p++)
				if (pads[p] && player_controls::pad_down(pads[p], pad_binding(p, C_START))) { player = p; break; }
			const bool pad_start = player >= 0;
			if ((key_start || pad_start) && !join_start_was) {
				if (key_start) { if (!request_join()) return 1; }
				else if (!controller_start(player)) return 1;
			}
			join_start_was = key_start || pad_start;
		}
		const uint64_t now = SDL_GetTicksNS();
		if (wake_clock.update()) {
			if (audio_debug_enabled())
				fprintf(stderr, "clock: sleep-inclusive clock detected a gap; restarting playback\n");
			const bool replay_active_now = replay_active();
			sound_recovery.update(audio, sound_spec, hidden ? 0 : 1,
				(!paused || replay_active_now) && !fast_forward && !menu_plays_attract,
				SDL_GetTicks(), true, (paused && !replay_active_now) || menu_plays_attract);
			frame_clock.reset();
			last = now;
		} else if (sound_recovery.update(audio, sound_spec, hidden ? 0 : 1,
			(!paused || replay_active()) && !fast_forward && !menu_plays_attract,
			SDL_GetTicks(), false, (paused && !replay_active()) || menu_plays_attract)) {
			frame_clock.reset();
			last = now;
		}
		const double elapsed = std::min(0.1, double(now - last) / 1e9);
		if (audio && !replay_active() && !set_audio_playback_speed(audio.get(), 1)) return 1;
		last = now;
		if (cabinet_trace) {
			trace_clock_ns = now;
			trace_elapsed_ns = uint64_t(elapsed * 1e9);
		}
		if (paused) {
			frame_clock.reset();
			cabinet_pass_avg = cabinet_even_real = cabinet_even_shown = 0;
		}
		else if ((fast_forward && !menu_plays_attract) || lan_booting) {
			frame_clock.reset();
			cabinet_pass_avg = cabinet_even_real = cabinet_even_shown = 0;
			frame_clock.update(4.0 / FRAME_HZ);
		} else {
			const double frame_bytes = double(m1audio::OUT_RATE) / FRAME_HZ * 2 * sizeof(int16_t);
			double paced_elapsed = elapsed;
			if (now - cabinet_screen_hz_checked > 1000000000ull) {
				cabinet_screen_hz_checked = now;
				if (const SDL_DisplayMode *mode =
					SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(cabinets[0]->display->window)))
					cabinet_screen_hz = mode ? mode->refresh_rate : 0;
			}
			int cabinet_vsync = 0;
			const bool cabinet_visible = !hidden &&
				!(SDL_GetWindowFlags(cabinets[0]->display->window) & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_OCCLUDED));
			const bool cabinet_vsync_read = SDL_GetRenderVSync(cabinets[0]->display->renderer, &cabinet_vsync);
			const bool cabinet_vsync_on = cabinet_vsync_read && cabinet_vsync != 0;
			const bool cabinet_smooth = cabinet_count > 0 &&
				std::all_of(cabinets.begin(), cabinets.begin() + cabinet_count,
					[](const auto &cabinet) { return cabinet && cabinet->machine.smooth() && !cabinet->replay_active; });
			static const bool cabinet_no_even = getenv("M1_NO_EVEN_PACE") != nullptr;
			const double cabinet_refresh_hz = !cabinet_no_even && cabinet_smooth &&
				(test_refresh_hz > 0 || (cabinet_visible && cabinet_vsync_on)) ?
				(test_refresh_hz > 0 ? test_refresh_hz : cabinet_screen_hz) : 0;
			paced_elapsed = refresh_paced_elapsed(paced_elapsed, cabinet_refresh_hz, cabinet_pass_avg,
				cabinet_even_real, cabinet_even_shown);
			cabinet_measured_hz = measured_refresh_hz(cabinet_pass_avg, cabinet_refresh_hz);
			const double queued = audio && !menu_plays_attract ? SDL_GetAudioStreamQueued(audio.get()) / frame_bytes : -1;
			frame_clock.update(paced_elapsed, queued);
			if (cabinet_trace) {
				trace_paced_ns = uint64_t(paced_elapsed * 1e9);
				trace_nominal_hz = cabinet_screen_hz;
				trace_pacing_hz = cabinet_refresh_hz;
				trace_measured_hz = cabinet_measured_hz;
				trace_audio_frames = queued;
				trace_vsync = cabinet_vsync_read ? cabinet_vsync : -1;
				trace_visible = cabinet_visible;
			}
		}
		auto arcade_skip_allowed = [&](const local_cabinet &c) {
#ifdef __ANDROID__
			return !c.machine.smooth() && !lan_booting;
#else
			return !c.machine.smooth() && !lan_booting &&
				&c != cabinets[monitor_slot].get() && !c.replay_active;
#endif
		};
		bool lan_waiting = false;
		while (frame_clock.due() && (quit_after < 0 || frames < quit_after)) {
			if (network_cabinet.paused()) {
				paused = true;
				frame_clock.reset();
				break;
			}
			if (!retired_cabinets.empty() && !join_pending &&
				std::all_of(cabinets.begin(), cabinets.begin() + cabinet_count,
					[](const auto &c) { return c->game->can_join_local_cabinet(); })) {
				if (!reset_both(false)) return 1;
				if (cabinet_count > 1)
					for (int p = 0; p < cabinet_count; p++) cabinets[p]->pad.start_delay = 0;
				break;
			}
			if (join_pending && lan.role() == LAN_OFF &&
				std::all_of(cabinets.begin(), cabinets.begin() + cabinet_count,
					[](const auto &c) { return c->game->can_join_local_cabinet(); }) &&
				cabinets[0]->pad.start_frames == 0 && cabinets[0]->pad.start_delay < 0) {
				if (!start_linked_session()) return 1;
				break;
			}
			if (network_cabinet.active() && !network_cabinet.ready_for_frame(cabinets[0]->machine)) {
				lan_waiting = true;
				break;
			}
			std::array<bool, 5> arcade_draws{};
			for (int p = 0; p < cabinet_count; p++) {
				auto &c = *cabinets[p];
				c.machine.set_attract_menu_open(join_overlay.is_open() && menu_plays_attract);
				c.machine.set_parts_mode(c.compose_enabled);
				const bool arcade_skip = arcade_skip_allowed(c);
				if (arcade_skip && c.gpu_enabled && c.machine.gpu3d_target())
					prepare_gpu_targets(c);
				c.machine.set_arcade_parts_mode(arcade_skip && c.compose_enabled &&
					c.gpu_enabled && c.machine.gpu3d_target());
				c.machine.set_arcade_skip_mode(arcade_skip);
				arcade_draws[p] = arcade_skip && !frame_clock.defer_picture(network_cabinet.active()) &&
					(frames >= c.next_arcade_frame || (!c.texture && !c.composed));
				c.machine.set_arcade_draw_next(!arcade_skip || arcade_draws[p]);
				if (!arcade_skip) {
					c.arcade_picture_pending = false;
					c.next_arcade_frame = frames;
				}
				read_cabinet_inputs(p);
				c.game->before_frame();
				if (menu_plays_attract) suppress_game_inputs(c.machine);
			}
			if (paused || controller_restart_pending) {
				frame_clock.reset();
				if (audio) SDL_ClearAudioStream(audio.get());
				break;
			}
			if (cabinets[monitor_slot]) std::fill_n(cabinets[monitor_slot]->machine.m_inputs, 3, uint8_t(0xff));
			if (std::any_of(cabinets.begin(), cabinets.begin() + cabinet_count,
				[](const auto &c) { return c->service.left_test_menu; })) {
				if (!reset_both(false)) return 1;
				break;
			}
			const uint64_t frame_started = perf_enabled ? SDL_GetTicksNS() : 0;
			if (perf_enabled) {
				if (perf_last_frame) {
					const uint64_t interval = frame_started - perf_last_frame;
					perf_frame_intervals.push_back(interval);
					if (interval > uint64_t(1.5e9 / FRAME_HZ)) perf_interval_late++;
				}
				perf_last_frame = frame_started;
			}
			const bool lan_boot_frame = lan_booting;
			lan_picture_wait.reset();
			for (int p = 0; p < cabinet_count; p++)
				if (auto *replay = cabinets[p]->game->replay()) replay->begin_race_record_frame();
			display_trace.log("simulation begin", cabinets[0]->display->window);
			run_frame();
			display_trace.log("simulation returned", cabinets[0]->display->window);
			for (int p = 0; p < cabinet_count; p++)
				if (arcade_draws[p]) {
					cabinets[p]->arcade_picture_pending = true;
					cabinets[p]->next_arcade_frame = frames + 2;
				}
			if (!finish_frame(lan_boot_frame, perf_enabled ? SDL_GetTicksNS() - frame_started : 0)) return 1;
			if (network_cabinet.active() && !network_cabinet.update(lan, SDL_GetTicks(), cabinets[0]->machine)) {
				if (!finish_lan(false)) return 1;
				break;
			}
		}
		if (!lan_booting) {
			std::string replay_error;
			const uint64_t replay_now = SDL_GetTicksNS();
			if (replay_now - replay_screen_hz_checked > 1000000000ull) {
				replay_screen_hz_checked = replay_now;
				const SDL_DisplayMode *mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(cabinets[0]->display->window));
				replay_screen_hz = mode ? mode->refresh_rate : 0;
			}
			for (int p = 0; p < cabinet_count; p++) {
				auto &c = *cabinets[p];
				replay_picture_due[p] = false;
				if (!c.replay_active) continue;
				const bool render_settings_changed = c.replay_machine->sync_replay_render_settings(c.machine);
				if (render_settings_changed && !c.replay_player->seeking()) {
					c.replay_machine->redraw();
					next_picture[p] = 0;
				}
				const auto controls = c.replay_session->controls(c.game->controls(), bindings[p], pads[p], touch_pad_id);
				if (controls.camera && !c.replay_camera_was && !join_overlay.is_open())
					change_cabinet_replay_camera(p,
						controls.camera_key
							? replay_session::camera_action::vr_view : replay_session::camera_action::cycle);
				c.replay_camera_was = controls.camera;
				if (controls.live && !c.replay_live_was && !join_overlay.is_open())
					change_cabinet_replay_camera(p, replay_session::camera_action::toggle_live);
				c.replay_live_was = controls.live;
				if (controls.alternate && !c.replay_vr_was && !join_overlay.is_open())
					change_cabinet_replay_camera(p, replay_session::camera_action::vr_view);
				c.replay_vr_was = controls.alternate;
				if (controls.target_direction && controls.target_direction != c.replay_target_was &&
					!controls.camera && !join_overlay.is_open())
					change_cabinet_replay_target(p, controls.target_direction);
				c.replay_target_was = controls.target_direction;
				// The replay moves only on passes that draw its picture, by whole screen refreshes with
				// vsync: the loop wakes unevenly while the race is paused, and stepping by those gaps
				// moved the scenery unevenly around a followed car.
				replay_picture_due[p] = !next_picture[p] || replay_now >= next_picture[p];
				int replay_vsync = 0;
				static const bool replay_no_even = getenv("M1_NO_EVEN_PACE") != nullptr;
				const double replay_refresh_hz = !replay_no_even && !hidden && replay_screen_hz > 0 &&
					SDL_GetRenderVSync(c.display->renderer, &replay_vsync) && replay_vsync != 0 &&
					!(SDL_GetWindowFlags(c.display->window) & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_OCCLUDED))
					? replay_screen_hz : 0;
				const bool reset_picture = c.replay_player->seeking() ||
					(c.replay_session->clock().direction() < 0 && !c.replay_session->paused() && replay_picture_due[p]);
				replay_error = c.replay_session->update(replay_now, replay_refresh_hz, replay_picture_due[p], replay_menu_held);
				if (reset_picture) next_picture[p] = 0;
				if (!replay_error.empty()) break;
				const bool rear = !join_overlay.is_open() && controls.look_back;
				const bool rear_changed = c.replay_machine->rear_view() != rear;
				c.replay_machine->set_rear_view(rear);
				if (rear_changed) {
					if (!c.replay_machine->smooth()) c.replay_machine->redraw();
					next_picture[p] = 0;
				}
			}
			if (!replay_error.empty()) {
				stop_race_replays();
				const std::string notice = std::string("Replay stopped: ") + replay_error;
				if (join_overlay.ready()) join_overlay.toast(notice);
				else fprintf(stderr, "two cabinets: %s\n", notice.c_str());
			}
			bool audio_eligible_now = !replay_menu_held;
			bool active_replay_now = false;
			float playback_speed = 1;
			for (int p = 0; p < cabinet_count; p++) {
				auto &c = *cabinets[p];
				if (!c.replay_active) continue;
				if (!active_replay_now) playback_speed = float(c.replay_session->clock().speed());
				active_replay_now = true;
				audio_eligible_now &= race_replay::audio_enabled(c.replay_session->clock(), c.replay_session->paused());
				audio_eligible_now &= !c.replay_player->seeking();
			}
			audio_eligible_now &= active_replay_now;
			if (audio && !set_audio_playback_speed(audio.get(), playback_speed)) return 1;
			bool reset_audio = false;
			bool audio_direction_changed = false;
			for (int p = 0; p < cabinet_count; p++) {
				auto &c = *cabinets[p];
				if (!c.replay_active) continue;
				const size_t position = c.replay_player->position();
				const int direction = c.replay_session->clock().direction();
				audio_direction_changed |= direction != c.replay_audio_direction;
				c.replay_audio_direction = direction;
				if ((direction > 0 && position < c.replay_audio_cursor) ||
					(direction < 0 && position > c.replay_audio_cursor)) reset_audio = true;
			}
			if (reset_audio || audio_direction_changed || (replay_audio_eligible && !audio_eligible_now)) {
				if (audio && !SDL_ClearAudioStream(audio.get()))
					fprintf(stderr, "two cabinets: replay audio clear: %s\n", SDL_GetError());
			}
			if (reset_audio || !audio_eligible_now) {
				for (int p = 0; p < cabinet_count; p++)
					if (cabinets[p]->replay_active)
						cabinets[p]->replay_audio_cursor = cabinets[p]->replay_player->position();
			} else if (audio) {
				try {
					std::array<std::vector<int16_t>, 5> tracks;
					size_t samples = 0;
					for (int p = 0; p < cabinet_count; p++) {
						auto &c = *cabinets[p];
						if (!c.replay_active) continue;
						const size_t position = c.replay_player->position();
						if (const auto error = race_replay::append_audio(*c.replay_player, c.replay_audio_cursor, position, tracks[p]);
							!error.empty()) {
							fprintf(stderr, "two cabinets: replay audio: %s\n", error.c_str());
							return 1;
						}
						c.replay_audio_cursor = position;
						samples = std::max(samples, tracks[p].size());
					}
					if (samples) {
						if (samples > size_t(INT_MAX) / sizeof(int16_t)) {
							fprintf(stderr, "two cabinets: replay audio batch is too large\n");
							return 1;
						}
						mixed.resize(samples);
						for (size_t sample = 0; sample < samples; sample++) {
							int sum = 0;
							for (int p = 0; p < cabinet_count; p++)
								if (sample < tracks[p].size())
									sum += tracks[p][sample] * cabinets[p]->config.volume / 100;
							mixed[sample] = int16_t(std::clamp(sum / cabinet_count, -32768, 32767));
						}
						if (!SDL_PutAudioStreamData(audio.get(), mixed.data(), int(samples * sizeof(int16_t)))) {
							fprintf(stderr, "two cabinets: replay audio queue: %s\n", SDL_GetError());
							return 1;
						}
						sound_recovery.submitted(int(samples * sizeof(int16_t)));
					}
				} catch (const std::bad_alloc &) {
					fprintf(stderr, "two cabinets: replay audio allocation failed\n");
					return 1;
				}
			} else {
				for (int p = 0; p < cabinet_count; p++)
					if (cabinets[p]->replay_active)
						cabinets[p]->replay_audio_cursor = cabinets[p]->replay_player->position();
			}
			replay_audio_eligible = audio_eligible_now;
		}
		std::array<bool, 5> updated{};
		const bool shot_due = shot_at >= 0 && frames >= shot_at && !shot_saved;
		std::array<SDL_Rect, 5> viewports{};
		std::array<float, 5> picture_aspects{};
		const uint64_t picture_now = SDL_GetTicksNS();
		const bool picture_grace = lan_picture_wait.defer(lan_waiting, picture_now);
		const bool defer_lan_picture = picture_grace && !join_overlay.is_open() && !shot_due && !screenshot_pending;
		bool ahead = false, early = false, inputs_ahead = false, restart_picture = false;
		uint64_t ahead_ns = 0;
		auto ahead_possible = [&] {
			auto &machine = cabinets[0]->machine;
			return use_game_thread && instance_count() == 1 && on_demand &&
				!paused && !fast_forward && !join_overlay.is_open() && !lan_booting &&
				!join_pending && !shape_restart && !shot_due && !screenshot_pending &&
				(shot_at < 0 || shot_saved || frames + 1 < shot_at) &&
				(quit_after < 0 || frames < quit_after) && machine.smooth() &&
				frame_clock.fraction() >= 0.5 &&
				(!audio || SDL_GetAudioStreamQueued(audio.get()) <=
					double(m1audio::OUT_RATE) * 2 * sizeof(int16_t) * 0.3) &&
				(!network_cabinet.active() || network_cabinet.ready_for_frame(machine));
		};
		auto start_ahead = [&](bool mid_picture) {
			auto &machine = cabinets[0]->machine;
			if (!mid_picture) cabinets[0]->game->before_frame();
			const uint64_t started = SDL_GetTicksNS();
			if (perf_enabled) {
				if (perf_last_frame) {
					const uint64_t interval = started - perf_last_frame;
					perf_frame_intervals.push_back(interval);
					if (interval > uint64_t(1.5e9 / FRAME_HZ)) perf_interval_late++;
				}
				perf_last_frame = started;
			}
			game_worker.start([&, mid_picture] {
				android_frame_trace simulation(mid_picture ? "M1 multiplayer early simulation" : "M1 multiplayer ahead simulation");
				const uint64_t begin = SDL_GetTicksNS();
				if (mid_picture) {
					machine.set_defer_capture(true);
					cabinets[0]->game->before_frame();
				}
				if (auto *replay = cabinets[0]->game->replay()) replay->begin_race_record_frame();
				run_frame();
				if (mid_picture) machine.set_defer_capture(false);
				ahead_ns = SDL_GetTicksNS() - begin;
			});
			ahead = true;
			early = mid_picture;
		};
		auto complete_ahead = [&] {
			if (!ahead) return true;
			game_worker.wait("M1 multiplayer game-thread handoff");
			lan_picture_wait.reset();
			if (early) cabinets[0]->machine.finish_capture();
			++ahead_frames;
			if (early) ++early_frames;
			if (network_cabinet.active()) ++ahead_lan_frames;
			if (!finish_frame(false, ahead_ns)) return false;
			ahead = false;
			if (network_cabinet.active() && !network_cabinet.update(lan, SDL_GetTicks(), cabinets[0]->machine)) {
				if (!finish_lan(false)) return false;
				restart_picture = true;
			}
			return true;
		};
		for (int p = 0; p < instance_count(); p++) {
			if (!cabinets[p]) continue;
			if (defer_lan_picture) continue;
			auto &c = *cabinets[p];
			display_trace.log("picture preparation begin", c.display->window);
			int width = 0, height = 0;
			if (!SDL_GetRenderOutputSize(c.display->renderer, &width, &height)) {
				fprintf(stderr, "two cabinets: display size: %s\n", SDL_GetError());
				return 1;
			}
			const bool separate_monitor = p == monitor_slot && !monitor_above();
			const SDL_Rect viewport = cabinet_composition_viewport(
				separate_monitor ? cabinet_layout::windows : layout, width, height,
				separate_monitor ? 0 : p == monitor_slot ? cabinet_count : p,
				ASPECTS[c.config.aspect], separate_monitor ? 1 : cabinet_count,
				!separate_monitor && monitor_above());
			viewports[p] = viewport;
			if (viewport.w <= 0 || viewport.h <= 0) continue;
			const float max_aspect = monitor_above() && cabinet_count < 3 &&
				(p == monitor_slot || cabinet_count == 1) ? 64.0f / 9 : 48.0f / 9;
			const float composition_aspect = ASPECTS[c.config.aspect] > 0 ? ASPECTS[c.config.aspect] :
				std::clamp(float(width) / height, 4.0f / 3, 48.0f / 9);
			const bool triple_composition = composition_aspect >= 48.0f / 9;
			const float aspect = cabinet_picture_aspect(viewport, max_aspect, triple_composition);
			float hud_safe_aspect = 0;
			if ((p == monitor_slot || (p == 0 && cabinet_count == 1)) && monitor_above() && triple_composition) {
				const auto composition = cabinet_picture_rect({0, 0, width, height}, composition_aspect);
				const auto picture = cabinet_picture_rect(viewport, aspect);
				hud_safe_aspect = cabinet_center_display_aspect(composition, picture, aspect);
			}
			picture_aspects[p] = aspect;
			if (shot_due) {
				const auto picture = cabinet_picture_rect(viewport, aspect);
				fprintf(stderr, "two cabinets: picture bounds view=%d window=%dx%d x=%.3f y=%.3f w=%.3f h=%.3f\n",
					p + 1, width, height, picture.x, picture.y, picture.w, picture.h);
			}
			if (c.replay_active && c.replay_player->seeking() && (c.texture || c.composed)) {
				updated[p] = true;
				continue;
			}
			const bool replay_active = c.replay_active && bool(c.replay_machine) && !c.replay_player->seeking();
			const float current_aspect = replay_active ? c.replay_machine->aspect() : c.machine.aspect();
			const bool shape_changed = std::fabs(current_aspect - aspect) > 0.001f ||
				(current_aspect >= 48.0f / 9) != (aspect >= 48.0f / 9);
			const bool hud_changed = c.machine.set_hud_safe_aspect(hud_safe_aspect);
			const bool replay_hud_changed = replay_active && c.replay_machine->set_hud_safe_aspect(hud_safe_aspect);
			const bool picture_waiting = replay_active ? next_picture[p] && !replay_picture_due[p] :
				picture_now < next_picture[p];
			if (picture_waiting && (c.texture || c.composed) && !shape_changed && !hud_changed && !replay_hud_changed &&
				!shot_due && !screenshot_pending) continue;
			int live_vsync = 0;
			static const bool live_no_even = getenv("M1_NO_EVEN_PACE") != nullptr;
			const bool live_visible = !hidden &&
				!(SDL_GetWindowFlags(c.display->window) & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_OCCLUDED));
			const double live_nominal_hz = !live_no_even && c.machine.smooth() && !c.replay_active &&
				(test_refresh_hz > 0 || (live_visible && cabinet_screen_hz > 0 &&
				SDL_GetRenderVSync(c.display->renderer, &live_vsync) && live_vsync != 0)) ?
				(test_refresh_hz > 0 ? test_refresh_hz : cabinet_screen_hz) : 0;
			const double live_refresh_hz = live_nominal_hz > 0 ? cabinet_measured_hz > 0 ?
				cabinet_measured_hz : live_nominal_hz : 0;
			if (cabinet_trace && p == 0) {
				trace_picture_ns = picture_now;
				trace_old_deadline = next_picture[p];
				if (!replay_active && c.machine.smooth())
					trace_picture_frame = double(c.machine.frame_number() - 1) + frame_clock.fraction();
			}
			next_picture[p] = next_cabinet_picture(next_picture[p], picture_now, c.config.fps, live_refresh_hz);
			if (cabinet_trace && p == 0) trace_new_deadline = next_picture[p];
			if (lan_booting) {
				updated[p] = true;
				continue;
			}
			const uint64_t render_started = perf_enabled ? SDL_GetTicksNS() : 0;
			if (shape_changed || hud_changed || replay_hud_changed) {
				display_trace.log("aspect change/redraw begin", c.display->window);
				if (shape_changed) c.machine.set_aspect(aspect);
				c.machine.redraw();
				if (replay_active) {
					if (shape_changed) c.replay_machine->set_aspect(aspect);
					c.replay_machine->redraw();
				}
				display_trace.log("aspect change/redraw returned", c.display->window);
			}
			if (!replay_active && arcade_skip_allowed(c) && !c.arcade_picture_pending &&
				!shape_changed && !hud_changed && (c.texture || c.composed)) {
				updated[p] = join_overlay.is_open() || shot_due || screenshot_pending;
				continue;
			}
			bool composed = false;
			bool whole_picture = true;
			const auto live_picture_time = [&] {
				const double frame = double(c.machine.frame_number() - 1);
				const double base = frame + frame_clock.fraction();
				const bool use_late_time = late_picture_time && on_demand && cabinet_count == 1 &&
					instance_count() == 1 && lan.role() == LAN_OFF && !network_cabinet.active() &&
					!paused && !fast_forward && !lan_booting && !menu_plays_attract && !join_overlay.is_open() &&
					(!audio || SDL_GetAudioStreamQueued(audio.get()) <=
						double(m1audio::OUT_RATE) * 2 * sizeof(int16_t) * 0.3);
				const uint64_t sampled = (use_late_time || (cabinet_trace && p == 0)) ? SDL_GetTicksNS() : now;
				const double result = use_late_time ?
					frame + frame_clock.picture_fraction(double(sampled - now) / 1e9) : base;
				if (cabinet_trace && p == 0) {
					trace_picture_sample = sampled;
					trace_base_picture_frame = base;
					trace_picture_frame = result;
				}
				return result;
			};
			if (replay_active) {
				if (c.replay_machine->smooth()) {
					const double now = double(c.replay_machine->frame_number() - 1) +
						c.replay_session->clock().presentation_offset();
					if (c.compose_enabled) {
						prepare_gpu_targets(c);
						c.replay_machine->set_gpu3d_target(c.machine.gpu3d_target());
						c.replay_machine->set_gpu_edge(c.machine.m_gpu_edge);
						const int rendered = c.replay_machine->render_parts(now, c.parts, false);
						if (c.machine.gpu3d_target() && !c.replay_machine->gpu3d_target()) {
							c.machine.set_gpu3d_target(false);
							unwrap_gpu_targets(c);
						}
						if (rendered == 0 && (c.texture || c.composed)) {
							updated[p] = true;
							continue;
						}
						if (rendered == 1) {
							const int aa = c.replay_machine->render_scale() / std::max(1, c.config.scale);
							composed = c.compose.draw(c.parts, c.replay_machine->frame_w(), c.replay_machine->frame_h(),
								c.replay_machine->render_scale() > 1 ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST) &&
								(aa == 1 || c.compose.resolve(aa, c.replay_machine->frame_w() / aa, c.replay_machine->frame_h() / aa));
							if (composed) whole_picture = false;
							else {
								fprintf(stderr, "two cabinets: replay GPU composition failed (%s); using whole pictures\n", SDL_GetError());
								unwrap_gpu_targets(c);
								c.machine.set_gpu3d_target(false);
								c.machine.set_parts_mode(false);
								c.machine.set_gpu_edge(false);
								c.replay_machine->set_gpu3d_target(false);
								c.replay_machine->set_gpu_edge(false);
								c.compose_enabled = false;
								c.compose.release();
								c.replay_machine->render_smooth(now, false);
							}
						}
					} else c.replay_machine->render_smooth(now, false);
				}
			} else if (c.machine.smooth() && c.compose_enabled) {
				display_trace.log("GPU targets/parts begin", c.display->window);
				prepare_gpu_targets(c);
				const double now = live_picture_time();
				if (p == 0 && !getenv("M1_NO_EARLY_FRAME") && ahead_possible()) {
					const hotkey action = read_cabinet_inputs(0);
					inputs_ahead = action == hotkey::none && !paused && !join_overlay.is_open() &&
						!shape_restart && !c.service.left_test_menu;
					if (inputs_ahead)
						c.machine.machine_free = [&] { start_ahead(true); };
				}
				const int rendered = c.machine.render_parts(now, c.parts);
				c.machine.machine_free = nullptr;
				if (ahead) game_worker.wait("M1 multiplayer early handoff");
				display_trace.log("GPU targets/parts returned", c.display->window);
				if (rendered == 0) {
					if (!ahead && inputs_ahead) start_ahead(false);
					if (!complete_ahead()) return 1;
					updated[p] = false;
					if (restart_picture) break;
					continue;
				}
				if (rendered == 1) {
					const int aa = c.machine.render_scale() / std::max(1, c.config.scale);
					display_trace.log("GPU composition/resolve begin", c.display->window);
					composed = c.compose.draw(c.parts, c.machine.frame_w(), c.machine.frame_h(),
						c.machine.render_scale() > 1 ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST) &&
						(aa == 1 || c.compose.resolve(aa, c.machine.frame_w() / aa, c.machine.frame_h() / aa));
					display_trace.log("GPU composition/resolve returned", c.display->window);
					if (!composed) {
						if (early) c.machine.finish_capture();
						fprintf(stderr, "two cabinets: GPU composition failed at %dx (%s); using the CPU for this session\n",
							c.machine.render_scale(), SDL_GetError());
						unwrap_gpu_targets(c);
						c.machine.set_gpu3d_target(false);
						c.machine.set_parts_mode(false);
						c.machine.set_gpu_edge(false);
						c.compose_enabled = false;
						c.compose.release();
						c.machine.redraw();
					} else whole_picture = false;
				}
			} else if (!replay_active && c.machine.smooth())
				c.machine.render_smooth(live_picture_time());
			else if (!replay_active && arcade_skip_allowed(c) && !shape_changed && c.arcade_picture_pending) {
				if (const auto *parts = c.machine.arcade_parts()) {
					const int aa = c.machine.render_scale() / std::max(1, c.config.scale);
					composed = c.compose_enabled &&
						c.compose.draw(*parts, c.machine.frame_w(), c.machine.frame_h(),
							c.machine.render_scale() > 1 ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST) &&
						(aa == 1 || c.compose.resolve(aa, c.machine.frame_w() / aa, c.machine.frame_h() / aa));
					if (composed) whole_picture = false;
					else {
						fprintf(stderr, "two cabinets: arcade picture composition failed (%s); using whole pictures\n", SDL_GetError());
						unwrap_gpu_targets(c);
						c.machine.set_gpu3d_target(false);
						c.machine.set_arcade_parts_mode(false);
						c.machine.redraw();
					}
				}
			}
			c.arcade_picture_pending = false;
			if (c.gpu_enabled && (c.machine.m_g3.failed > c.gpu_failed ||
				(c.replay_machine && c.replay_machine->m_g3.failed > c.replay_gpu_failed))) {
				if (c.replay_machine) c.replay_gpu_failed = c.replay_machine->m_g3.failed;
				c.machine.set_gpu3d_on(false);
				c.gpu_enabled = false;
				if (c.replay_machine) c.replay_machine->sync_replay_render_settings(c.machine);
				c.machine.set_gpu3d_target(false);
				unwrap_gpu_targets(c);
				c.gpu_notice = "The GPU failed a game picture check. Drawing on the CPU; the next launch tries again.";
				fprintf(stderr, "two cabinets: %s\n", c.gpu_notice.c_str());
				if (replay_active) join_overlay.toast(c.gpu_notice);
			}
			c.composed = composed;
			const model1 &picture_machine = replay_active ? *c.replay_machine : c.machine;
			if (whole_picture || !composed) {
				const int w = picture_machine.frame_w(), h = picture_machine.frame_h();
				if (!c.texture || w != c.texture_w || h != c.texture_h) {
					if (c.texture) SDL_DestroyTexture(c.texture);
					c.texture = create_cabinet_texture(c.display->renderer, w, h);
					if (!c.texture) { fprintf(stderr, "two cabinets: texture: %s\n", SDL_GetError()); return 1; }
					c.texture_w = w; c.texture_h = h;
					SDL_SetTextureScaleMode(c.texture, c.config.scale > 1 ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST);
				}
				if (!SDL_UpdateTexture(c.texture, nullptr, picture_machine.frame().data(), w * 4)) {
					fprintf(stderr, "two cabinets: texture upload: %s\n", SDL_GetError());
					return 1;
				}
			}
			updated[p] = true;
			display_trace.log("picture preparation returned", c.display->window);
			if (cabinet_trace && p == 0) trace_render_done = SDL_GetTicksNS();
			if (perf_enabled) {
				const uint64_t render_ns = SDL_GetTicksNS() - render_started;
				perf_render_total[p] += render_ns;
				perf_render_samples[p].push_back(render_ns);
				perf_render_count[p]++;
			}
		}
		if (restart_picture) continue;
		for (int p = 0; p < instance_count(); p++) {
			if (!cabinets[p]) continue;
			bool already_presented = false, needs_present = false;
			for (int view = 0; view < instance_count(); view++)
				if (cabinets[view] && cabinets[view]->display == cabinets[p]->display) {
					if (view < p) already_presented = true;
					needs_present = needs_present || updated[view];
				}
			if (already_presented || !needs_present) continue;
			auto *renderer = cabinets[p]->display->renderer;
			auto *window = cabinets[p]->display->window;
			const uint64_t present_started = perf_enabled ? SDL_GetTicksNS() : 0;
			display_trace.log("clear begin", window);
			if (!SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255) || !SDL_RenderClear(renderer)) {
				fprintf(stderr, "two cabinets: clear: %s\n", SDL_GetError());
				return 1;
			}
			int replay_view = -1;
			SDL_FRect replay_viewport{};
			if (on_demand && p == 0) {
				std::string notice;
				bool progress_ready = true;
				for (int player = 0; player < cabinet_count; player++)
					if (cabinets[player]->replay_active) {
						replay_view = player;
						const auto &c = *cabinets[player];
						replay_viewport = cabinet_picture_rect(viewports[player], picture_aspects[player]);
						progress_ready = join_overlay.set_replay_progress(
							race_replay::progress_fraction(c.replay_player->position(), c.replay_player->length(), c.replay_session->clock()),
							race_replay::speed_label(c.replay_session->clock().speed()),
							race_replay::elapsed_label(c.replay_player->position(), c.replay_player->length(), c.replay_session->clock(), FRAME_HZ),
							race_replay::duration_label(c.replay_player->length(), FRAME_HZ));
						const double position = double(c.replay_player->position()) +
							c.replay_session->clock().presentation_offset();
						const auto *input = c.replay_player->analog_input_at(position);
						if (input) {
							const auto values = c.replay_session->input_indicators(*input);
							if (values)
								progress_ready = join_overlay.set_replay_inputs((*values)[0], (*values)[1], (*values)[2]) &&
									progress_ready;
							else join_overlay.clear_replay_inputs();
						} else progress_ready = false;
						break;
					}
				if (replay_view < 0) join_overlay.clear_replay_inputs();
				const bool paused_notice_active = replay_view < 0 && paused && host_game().name == "vr" &&
					cabinet_count == 1 && !network_cabinet.active();
				if (paused_notice_active) notice = "Paused";
				for (int view = 0; view < instance_count(); view++)
					if (replay_view < 0 && cabinets[view] && !cabinets[view]->gpu_notice.empty())
						notice += (notice.empty() ? "" : "\n") +
							(view == monitor_slot ? std::string("Live Monitor: ") : cabinet_count == 1 ? "" : player_name(view) + ": ") +
							cabinets[view]->gpu_notice;
				if (!progress_ready || (replay_view < 0 && !join_overlay.set_notice(notice, false, paused_notice_active
					? game_menu::notice_style::notification : game_menu::notice_style::banner))) {
					fprintf(stderr, "two cabinets: session status notice unavailable\n");
					return 1;
				}
				join_overlay.set_picture_aspect(ASPECTS[cabinets[0]->config.aspect]);
			}
			const bool menu_pass = on_demand && p == 0 && join_overlay.is_open();
			const bool fps_pass = on_demand && p == 0 && join_overlay.fps_visible();
			const bool toast_pass = on_demand && p == 0 && join_overlay.toast_visible();
			const bool full_overlay_pass = menu_pass || fps_pass || toast_pass;
			const bool replay_hud_pass = replay_view >= 0 && !join_overlay.is_open() &&
				join_overlay.replay_inputs_enabled();
			const SDL_FRect fps_viewport = replay_view >= 0 ? replay_viewport :
				cabinet_picture_rect(viewports[0], picture_aspects[0]);
			display_trace.log("clear returned; picture/filter draw begin", window);
			const auto draw_picture = [&](int view, bool with_replay) {
				auto &cabinet = *cabinets[view];
				SDL_Texture *picture = cabinet.composed
					? (cabinet.machine.render_scale() == cabinet.config.scale ? cabinet.compose.target() : cabinet.compose.resolved())
					: cabinet.texture;
				const SDL_FRect dst = cabinet_picture_rect(viewports[view], picture_aspects[view]);
				const bool composite_replay = with_replay &&
					(cabinet.config.crt_colours || cabinet.config.brightness != 100 || cabinet.config.gamma != 100);
				if (composite_replay && !cabinet.display->screen_picture.begin(renderer)) {
					fprintf(stderr, "two cabinets: begin replay composition: %s\n", SDL_GetError());
					return false;
				}
				if (!(composite_replay ? SDL_RenderTexture(renderer, picture, nullptr, &dst) :
					cabinet.display->crt_paint.draw(renderer, picture, &dst,
						cabinet.config.crt_colours, cabinet.config.brightness, cabinet.config.gamma))) {
					fprintf(stderr, "two cabinets: draw cabinet %d: %s\n", view + 1, SDL_GetError());
					return false;
				}
				if (with_replay) join_overlay.render(&replay_viewport, game_menu::render_layer::effects);
				if (composite_replay && !cabinet.display->screen_picture.finish(renderer, dst, cabinet.display->crt_paint,
					cabinet.config.crt_colours, cabinet.config.brightness, cabinet.config.gamma)) {
					fprintf(stderr, "two cabinets: finish replay composition: %s\n", SDL_GetError());
					return false;
				}
				return draw_filter(renderer, view, viewports[view], picture_aspects[view]);
			};
			const bool screenshot_before_replay = replay_hud_pass && screenshot_pending && p == 0;
			if (!full_overlay_pass || screenshot_pending)
				for (int view = 0; view < instance_count(); view++) {
					if (!cabinets[view] || cabinets[view]->display != cabinets[p]->display || lan_booting) continue;
					if (!draw_picture(view, replay_hud_pass && view == replay_view && !screenshot_before_replay)) return 1;
				}
			display_trace.log("picture/filter draw returned", window);
			if (screenshot_pending && p == 0) {
				const std::string folder = data_dir + "/Screenshots";
				std::error_code ec;
				std::filesystem::create_directories(folder, ec);
				if (ec) { fprintf(stderr, "two cabinets: screenshot folder: %s\n", ec.message().c_str()); return 1; }
				std::string path;
				bool exists = false;
				do {
					char name[64];
					snprintf(name, sizeof name, "/%s_%04d.png", host_game().name.data(), ++screenshot_number);
					path = folder + name;
					exists = std::filesystem::exists(path, ec);
					if (ec) { fprintf(stderr, "two cabinets: screenshot path: %s\n", ec.message().c_str()); return 1; }
				} while (exists);
				if (!save_picture(renderer, path)) return 1;
				screenshot_pending = false;
			}
			if (screenshot_before_replay && !full_overlay_pass && !lan_booting && !draw_picture(replay_view, true)) return 1;
			if (on_demand && p == 0) {
				display_trace.log("menu render begin", window);
				if (full_overlay_pass) {
					const auto &config = cabinets[0]->config;
					const bool composite_menu = config.crt_colours || config.brightness != 100 || config.gamma != 100;
					if (composite_menu && !cabinets[p]->display->screen_picture.begin(renderer)) {
						fprintf(stderr, "two cabinets: begin overlay composition: %s\n", SDL_GetError());
						return 1;
					}
					for (int view = 0; view < instance_count(); view++) {
						if (!cabinets[view] || cabinets[view]->display != cabinets[p]->display || lan_booting) continue;
						auto &cabinet = *cabinets[view];
						SDL_Texture *picture = cabinet.composed
							? (cabinet.machine.render_scale() == cabinet.config.scale ? cabinet.compose.target() : cabinet.compose.resolved())
							: cabinet.texture;
						const SDL_FRect dst = cabinet_picture_rect(viewports[view], picture_aspects[view]);
						if (!SDL_RenderTexture(renderer, picture, nullptr, &dst)) {
							fprintf(stderr, "two cabinets: draw menu background: %s\n", SDL_GetError());
							return 1;
						}
					}
					join_overlay.render(replay_view >= 0 ? &replay_viewport : nullptr,
						menu_pass ? game_menu::render_layer::all : game_menu::render_layer::effects, &fps_viewport);
					if (composite_menu) {
						int width = 0, height = 0;
						if (!SDL_GetRenderOutputSize(renderer, &width, &height)) {
							fprintf(stderr, "two cabinets: menu output size: %s\n", SDL_GetError());
							return 1;
						}
						const SDL_FRect output{0, 0, float(width), float(height)};
						if (!cabinets[p]->display->screen_picture.finish(renderer, output, cabinets[p]->display->crt_paint,
							config.crt_colours, config.brightness, config.gamma)) {
							fprintf(stderr, "two cabinets: finish overlay composition: %s\n", SDL_GetError());
							return 1;
						}
					}
					for (int view = 0; view < instance_count(); view++)
						if (cabinets[view] && cabinets[view]->display == cabinets[p]->display &&
							!draw_filter(renderer, view, viewports[view], picture_aspects[view])) return 1;
					if (fps_pass || toast_pass)
						join_overlay.render(replay_view >= 0 ? &replay_viewport : nullptr,
							game_menu::render_layer::other, &fps_viewport);
				} else {
					join_overlay.render(replay_view >= 0 ? &replay_viewport : nullptr,
						replay_hud_pass && !lan_booting ? game_menu::render_layer::other : game_menu::render_layer::all,
						&fps_viewport);
				}
				display_trace.log("menu render returned", window);
			}
			if (shot_due && p == 0) {
				if (!save_picture(renderer, "build/host_window_at.png")) return 1;
				shot_saved = true;
			}
			if (shot_due && p == monitor_slot && !monitor_above() &&
				!save_picture(renderer, "build/host_monitor_at.png")) return 1;
			auto &machine = cabinets[0]->machine;
			if (!ahead && p == 0 && ahead_possible()) {
				if (!inputs_ahead) read_cabinet_inputs(0);
				if (!paused && !controller_restart_pending && !join_overlay.is_open() && !shape_restart &&
					!cabinets[0]->service.left_test_menu) {
					machine.set_parts_mode(cabinets[0]->compose_enabled);
					machine.set_arcade_parts_mode(false);
					machine.set_arcade_skip_mode(false);
					machine.set_arcade_draw_next(true);
					start_ahead(false);
				}
			}
			display_trace.log("SDL_RenderPresent begin", window);
			if (p == 0 && test_stall_every && ++test_stall_count == test_stall_every) {
				test_stall_count = 0;
				SDL_DelayNS(uint64_t(test_stall_ms) * 1000000);
			}
			if (cabinet_trace && p == 0) trace_present_begin = SDL_GetTicksNS();
			const bool presented = SDL_RenderPresent(renderer);
			if (cabinet_trace && p == 0) trace_present_end = SDL_GetTicksNS();
			if (!presented) {
				if (ahead) game_worker.wait("M1 multiplayer game-thread handoff");
				fprintf(stderr, "two cabinets: present: %s\n", SDL_GetError());
				return 1;
			}
			if (!complete_ahead()) return 1;
			wait_for_gpu_when_unseen(renderer, window);
			display_trace.log("SDL_RenderPresent returned", window);
			if (p == 0) display_trace.presented();
			if (p == 0) ++fps_presents;
			if (perf_enabled) {
				const uint64_t present_ns = SDL_GetTicksNS() - present_started;
				perf_present_total += present_ns;
				perf_present_samples.push_back(present_ns);
			}
		}
		const uint64_t fps_now = SDL_GetTicksNS();
		if (on_demand && fps_now - fps_started >= 500000000ull) {
			if (cabinets[0]->config.show_fps) {
				char text[32];
				snprintf(text, sizeof text, "%d FPS", int(std::lround(fps_presents * 1e9 / double(fps_now - fps_started))));
				join_overlay.set_fps(text);
			} else join_overlay.set_fps("");
			fps_presents = 0;
			fps_started = fps_now;
		}
		if (perf_enabled && perf_frames >= 120) {
			const double seconds = double(SDL_GetTicksNS() - perf_started) / 1e9;
			std::vector<uint64_t> all_render_samples;
			for (const auto &samples : perf_render_samples)
				all_render_samples.insert(all_render_samples.end(), samples.begin(), samples.end());
			uint64_t render_total = 0, render_count = 0;
			for (size_t p = 0; p < perf_render_total.size(); p++) {
				render_total += perf_render_total[p];
				render_count += perf_render_count[p];
			}
			char title[256];
			snprintf(title, sizeof title, "%s | %.1f FPS | CPU %.2f ms | Draw %.2f ms | Present %.2f ms",
				host_window_title(), perf_frames / seconds, double(perf_sim_total) / perf_frames / 1e6,
				double(render_total) / std::max<uint64_t>(1, render_count) / 1e6,
				double(perf_present_total) / std::max<size_t>(1, perf_present_samples.size()) / 1e6);
			for (int p = 0; p < cabinet_count; p++)
				if (!SDL_SetWindowTitle(cabinets[p]->display->window, title)) {
					fprintf(stderr, "two cabinets: timing title: %s\n", SDL_GetError());
					return 1;
				}
			fprintf(stderr, "two cabinets perf: %d cabinet(s), %d frames in %.2fs (%.1f fps), "
				"frame interval p50/p95/max %.2f/%.2f/%.2f ms (%d >26ms), "
				"emulation avg/p95/max %.2f/%.2f/%.2f ms (%d >%.2fms), "
				"mix %.2f ms/frame, render avg/p95 %.2f/%.2f ms/view (%llu views), "
				"compose/present avg/p95 %.2f/%.2f ms (%zu presents, %.1f presents/s), idle %.2f ms/loop, %.2f loops/frame\n",
				cabinet_count, perf_frames, seconds, perf_frames / seconds,
				percentile_ms(perf_frame_intervals, 0.50), percentile_ms(perf_frame_intervals, 0.95),
				percentile_ms(perf_frame_intervals, 1.0), perf_interval_late,
				double(perf_sim_total) / perf_frames / 1e6, percentile_ms(perf_sim_samples, 0.95),
				percentile_ms(perf_sim_samples, 1.0), perf_sim_late, 1000.0 / FRAME_HZ,
				double(perf_mix_total) / perf_frames / 1e6,
				double(render_total) / std::max<uint64_t>(1, render_count) / 1e6,
				percentile_ms(all_render_samples, 0.95),
				(unsigned long long)render_count,
				double(perf_present_total) / std::max<size_t>(1, perf_present_samples.size()) / 1e6,
				percentile_ms(perf_present_samples, 0.95), perf_present_samples.size(),
				perf_present_samples.size() / seconds,
				double(perf_idle_total) / std::max<uint64_t>(1, perf_loops) / 1e6,
				double(perf_loops) / perf_frames);
			reset_perf();
		}
		if (quit_after < 0 && now >= next_save) { autosave(); next_save = now + 60000000000ull; }
		// A setting that changes while the menu is closed (F9, the full-screen key, a closed Live Monitor window, a join):
		// the settings file is written at once, so the change stays when the program does not close normally. (With the
		// menu open, its close writes the settings with the rest of the save.)
		if (quit_after < 0 && !join_overlay.is_open())
			for (int p = 0; p < instance_count(); p++) {
				if (!cabinets[p] || !cabinets[p]->settings_dirty) continue;
				auto &c = cabinets[p];
				if (p < cabinet_count) c->config.ctl[0] = bindings[p];
				// (a save that fails keeps the flag: the next loop tries again, and the message comes once)
				if (c->config.save(p == 0 ? data_dir + "/settings.ini" : c->dir + "/settings.ini", *c->game)) {
					c->settings_dirty = false;
					c->settings_save_failed = false;
				} else if (!c->settings_save_failed) {
					fprintf(stderr, "two cabinets: could not save the settings of %s (trying again)\n", c->dir.c_str());
					c->settings_save_failed = true;
				}
			}
		const uint64_t wait_started = SDL_GetTicksNS();
		if (cabinet_trace && fprintf(cabinet_trace.get(),
			"%llu,%llu,%llu,%llu,%.6f,%.6f,%.6f,%.6f,%llu,%llu,%llu,%.9f,%llu,%llu,%llu,%d,%d,%d,%d,%d,%llu,%.9f\n",
			(unsigned long long)trace_loop_ns, (unsigned long long)trace_clock_ns,
			(unsigned long long)trace_elapsed_ns, (unsigned long long)trace_paced_ns,
			trace_nominal_hz, trace_pacing_hz, trace_measured_hz, trace_audio_frames,
			(unsigned long long)trace_picture_ns, (unsigned long long)trace_old_deadline,
			(unsigned long long)trace_new_deadline, trace_picture_frame,
			(unsigned long long)trace_render_done, (unsigned long long)trace_present_begin,
			(unsigned long long)trace_present_end, trace_vsync, trace_visible, cabinets[0]->config.fps,
			int(paused), int(fast_forward), (unsigned long long)trace_picture_sample, trace_base_picture_frame) < 0) {
			fprintf(stderr, "two cabinets: cannot write timing trace '%s': %s\n", cabinet_trace_path, strerror(errno));
			return 1;
		}
		uint64_t deadline = wait_started + ((defer_lan_picture || (lan_booting && lan_waiting)) ? 1000000ull : 8000000ull);
		if (!paused && !frame_clock.due()) {
			const uint64_t next_frame = last + uint64_t(frame_clock.until_next() * 1e9);
			deadline = std::min(deadline, next_frame);
		}
		if (!defer_lan_picture)
			for (int p = 0; p < instance_count(); p++)
				if (next_picture[p]) deadline = std::min(deadline, next_picture[p]);
		if ((!fast_forward || paused) && (!lan_booting || lan_waiting || paused) && deadline > wait_started)
			SDL_DelayNS(deadline - wait_started);
		if (perf_enabled) perf_idle_total += SDL_GetTicksNS() - wait_started;
	}
	fprintf(stderr, "two cabinets: %d frames, %d cabinet(s) running, %llu/%llu link exchanges, %llu ahead frames (%llu LAN, %llu early)\n", frames, cabinet_count,
		(unsigned long long)(pair ? pair->status(0).exchanges : 0),
		(unsigned long long)(pair ? pair->status(1).exchanges : 0), (unsigned long long)ahead_frames,
		(unsigned long long)ahead_lan_frames, (unsigned long long)early_frames);
	if (cabinet_trace && fclose(cabinet_trace.release()) != 0) {
		fprintf(stderr, "two cabinets: cannot finish timing trace '%s': %s\n", cabinet_trace_path, strerror(errno));
		return 1;
	}
	return quit_after >= 0 && !getenv("M1_SAVE") ? 0 : save() ? 0 : 1;
}
#endif

} // namespace

int main(int argc, char **argv)
{
	std::unique_ptr<game::auto_play> hud_benchmark;
	bool hud_benchmark_baseline = false;
	bool hud_benchmark_partial = false;
	bool benchmark_vertex_reuse = false;
#if defined(__ANDROID__) && defined(M1_ALWAYS_FRAME_TIMINGS)
	bool benchmark_lighting = false;
	bool benchmark_early_clip = false;
	bool benchmark_sim_timing = false;
	bool benchmark_worker_4_7 = false;
	bool benchmark_render_hint = false;
	bool benchmark_sustained = false;
	model1::face_lighting_counts face_lighting;
#endif
	int hud_benchmark_fps = 120;
	constexpr int hud_benchmark_begin = 3850;
	int hud_benchmark_end = 4850;
#ifdef __APPLE__
	bool mac_benchmark_hud = false, mac_benchmark_clip = false, mac_benchmark_swa = false;
	if (const char *mode = getenv("M1_VR_BENCHMARK")) {
		if (host_game().name != "vr" || (strcmp(mode, "baseline") && strcmp(mode, "hud") &&
			strcmp(mode, "clip") && strcmp(mode, "both"))) {
			fprintf(stderr, "M1_VR_BENCHMARK requires VR and baseline, hud, clip, or both\n");
			return 1;
		}
		mac_benchmark_hud = !strcmp(mode, "hud") || !strcmp(mode, "both");
		mac_benchmark_clip = !strcmp(mode, "clip") || !strcmp(mode, "both");
		hud_benchmark = game::make_auto_play(game::id{"vr"}, "", 0, false);
		fprintf(stderr, "Mac VR benchmark: %s\n", mode);
	}
	if (const char *mode = getenv("M1_SWA_CLIP_BENCHMARK")) {
		if (host_game().name != "swa" || hud_benchmark || (strcmp(mode, "off") && strcmp(mode, "on"))) {
			fprintf(stderr, "M1_SWA_CLIP_BENCHMARK requires SWA and off or on\n");
			return 1;
		}
		mac_benchmark_swa = true;
		mac_benchmark_clip = !strcmp(mode, "on");
		hud_benchmark = game::make_auto_play(game::id{"swa"}, "", 0, false);
		fprintf(stderr, "Mac SWA clip benchmark: %s\n", mode);
	}
#endif
#ifdef __ANDROID__
	if (!SDL_GetAndroidInternalStoragePath()) {
		SDL_Init(SDL_INIT_VIDEO);
		message_box(SDL_MESSAGEBOX_ERROR, host_title(), "Cannot access the app's private storage.");
		return 1;
	}
#ifdef M1_ALWAYS_FRAME_TIMINGS
	const std::string hud_option = std::string(SDL_GetAndroidInternalStoragePath()) + "/hud-benchmark";
	if (FILE *f = host_game().name == "vr" ? fopen(hud_option.c_str(), "r") : nullptr) {
		char mode[16]{}, fps[8]{}, extra[2]{};
		const int fields = fscanf(f, "%15s %7s %1s", mode, fps, extra);
		fclose(f);
		if (fields == 1 && !strcmp(mode, "partial-play")) {
			hud_benchmark_partial = true;
		} else if (fields == 1 && !strcmp(mode, "early-clip-play")) {
			benchmark_early_clip = true;
		} else {
			hud_benchmark_baseline = !strcmp(mode, "baseline");
			benchmark_vertex_reuse = !strcmp(mode, "vertices");
			benchmark_lighting = !strcmp(mode, "lighting");
			benchmark_sim_timing = !strcmp(mode, "sim-timing");
			const bool sustained_hint = !strcmp(mode, "sustained-hint");
			benchmark_sustained = sustained_hint || !strcmp(mode, "sustained-base");
			benchmark_render_hint = sustained_hint || !strcmp(mode, "render-hint");
			benchmark_worker_4_7 = (!benchmark_sustained && benchmark_render_hint) || !strcmp(mode, "worker-4-7");
			benchmark_early_clip = benchmark_sustained || benchmark_sim_timing || benchmark_worker_4_7 || !strcmp(mode, "early-clip");
			hud_benchmark_partial = benchmark_vertex_reuse || benchmark_lighting || benchmark_early_clip || !strcmp(mode, "partial");
			if (fields < 1 || fields > 2 || (!hud_benchmark_baseline && !hud_benchmark_partial && strcmp(mode, "updated")) ||
				(fields == 2 && strcmp(fps, "60") && strcmp(fps, "120"))) {
				fprintf(stderr, "HUD diagnostics: expected partial-play or early-clip-play, or baseline, updated, partial, vertices, lighting, early-clip, sim-timing, worker-4-7, render-hint, sustained-base, or sustained-hint optionally followed by 60 or 120\n");
				return 1;
			}
			if (!strcmp(fps, "60")) hud_benchmark_fps = 60;
			if (benchmark_sustained) hud_benchmark_end = hud_benchmark_begin + 10000;
			// The machine can reset its picture-check counter during the run.
			if (setenv("M1_G3_NO_VERIFY", "1", 1) != 0) {
				perror("HUD benchmark M1_G3_NO_VERIFY");
				return 1;
			}
			hud_benchmark = game::make_auto_play(game::id{"vr"}, "", 0, false);
		}
	}
#endif
#endif
#ifdef __APPLE__
	// the game, its drawing and its sound on the performance cores: without it an M-series Mac can put
	// them on the efficiency cores (VF3's d5b1992)
	pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#endif
	// test runs (M1_HIDDEN): a background process on macOS, so no Dock icon appears for each one
	if (getenv("M1_HIDDEN")) SDL_SetHint(SDL_HINT_MAC_BACKGROUND_APP, "1");
	game_host &game_part = the_game();
	const bool free_cam_supported = host_game().name == "vr" || host_game().name == "swa" ||
		host_game().name == "wingwar";
	const control_profile &controls = game_part.controls();
	std::string dir = "build/" + std::string(host_game().name);
	// A package can keep preassembled regions beside the program.
	if (const char *base = SDL_GetBasePath()) {
		std::string d = std::string(base) + "data";
		if (FILE *f = fopen((d + "/maincpu.bin").c_str(), "rb")) { fclose(f); dir = d; }
	}
	// the command line wins over settings.ini, which is found in the data directory
	int arg_scale = 0, arg_aspect = -1, arg_full = -1;
	bool bitmap_fonts = true;
#ifdef M1_NATIVE
	bool interp = false;
#else
	bool interp = rec_table_size == 0;   // (a build without the game's recompiled C++ has only the interpreter)
#endif
	bool arg_arcade = false, preview_credits = false;
	bool split_screen = false, split_layout_set = false;
	cabinet_layout layout = cabinet_layout::side_by_side;
	int link_player = 0, link_port = 19792;
	bool link_port_set = false;
	std::string replay_path, record_path;
	std::string recompiler_map;
	long replay_until = -1;   // --replay-until N: hand over after the recording's first N frames
	input_replay::recording replay, record;
	bool recording = false;
	std::string arg_roms;   // --roms <folder>: where the player's zip is (over M1_ROMS and settings.ini's roms_folder)
	std::string arg_game_zip, arg_io_zip;
	for (int i = 1; i < argc; i++) {
		std::string a = argv[i];
		if (a == "--scale" && i + 1 < argc) arg_scale = atoi(argv[++i]);
		else if (a == "--ui-font") {
			if (++i == argc || (strcmp(argv[i], "bitmap") && strcmp(argv[i], "ttf"))) {
				fprintf(stderr, "--ui-font needs bitmap or ttf\n");
				return 2;
			}
			bitmap_fonts = !strcmp(argv[i], "bitmap");
		}
		else if (a == "--split-screen" || a == "--local-multiplayer") split_screen = true;
		else if (a == "--split-layout") {
			if (++i == argc || (strcmp(argv[i], "side-by-side") && strcmp(argv[i], "top-bottom"))) {
				fprintf(stderr, "--split-layout needs side-by-side or top-bottom\n");
				return 2;
			}
			layout = !strcmp(argv[i], "side-by-side") ? cabinet_layout::side_by_side : cabinet_layout::top_bottom;
			split_layout_set = true;
		}
		else if ((a == "--link-player" || a == "--link-port") && i + 1 < argc) {
			char *end = nullptr;
			const long value = strtol(argv[++i], &end, 10);
			const bool player = a == "--link-player";
			if (end == argv[i] || *end || value < (player ? 1 : 1024) || value > (player ? 2 : 65535)) {
				fprintf(stderr, "%s needs %s\n", a.c_str(), player ? "1 or 2" : "a port from 1024 to 65535");
				return 2;
			}
			if (player) link_player = int(value);
			else { link_port = int(value); link_port_set = true; }
		}
		else if (a == "--roms" && i + 1 < argc) arg_roms = argv[++i];
		else if (a.rfind("--roms=", 0) == 0) arg_roms = a.substr(7);
		else if (a.rfind("--game-zip=", 0) == 0 || a.rfind("--io-zip=", 0) == 0) {
			const bool is_game = a.rfind("--game-zip=", 0) == 0;
			std::string value = a.substr(is_game ? 11 : 9);
			if (value.empty()) { fprintf(stderr, "%s needs a file path\n", is_game ? "--game-zip" : "--io-zip"); return 2; }
			(is_game ? arg_game_zip : arg_io_zip) = std::move(value);
		}
		else if (a == "--interp") interp = true;      // MAME's V60 interpreter instead of the recompiled code
		else if (a == "--recompiler-map") {
			if (i + 1 == argc || argv[i + 1][0] == '-') {
				fprintf(stderr, "--recompiler-map needs a file path\n");
				return 2;
			}
			recompiler_map = argv[++i];
		}
		else if (a == "--arcade") arg_arcade = true;  // boot screen, credits and coins as on the cabinet
		else if (a == "--preview-credits") preview_credits = true;
		else if (a == "--replay-inputs" && i + 1 < argc) replay_path = argv[++i];
		else if (a == "--record-inputs" && i + 1 < argc) record_path = argv[++i];
		else if (a == "--replay-until" && i + 1 < argc) {
			char *end = nullptr;
			replay_until = strtol(argv[++i], &end, 10);
			if (*end || replay_until < 1) { fprintf(stderr, "--replay-until needs a frame number from 1 on\n"); return 2; }
		}
		else if (a == "--aspect" && i + 1 < argc) {
			std::string v = argv[++i];
			for (int k = 0; k < N_ASPECTS; k++) if (v == ASPECT_NAMES[k]) arg_aspect = k;
		} else if (a == "--fullscreen") arg_full = 1;
		else if (a == "--window") arg_full = 0;
		else if (a.rfind("-psn_", 0) == 0) {}   // (an old macOS's Finder adds its process number)
		else if (a.rfind("--", 0) == 0) { fprintf(stderr, "unknown option %s\n", a.c_str()); return 2; }
		else {
			// a regions folder named on the command line: one that's there (a stray word, say a value
			// after an option that takes none, was taken as the folder)
			std::error_code ec;
			if (!std::filesystem::is_directory(a, ec)) { fprintf(stderr, "%s: no such folder (options start with --)\n", a.c_str()); return 2; }
			dir = a;
		}
	}
	if ((!arg_io_zip.empty() && arg_game_zip.empty()) || (!arg_roms.empty() && !arg_game_zip.empty())) {
		fprintf(stderr, "--io-zip requires --game-zip, and --game-zip cannot be combined with --roms\n");
		return 2;
	}
	if (preview_credits) {
		if (host_game().name != "swa" || !replay_path.empty() || !record_path.empty() || replay_until > 0) {
			fprintf(stderr, "--preview-credits requires SWA without input replay or recording options\n");
			return 2;
		}
		replay_path = credits_recording_path();
	}
	if (!recompiler_map.empty()) {
#ifndef M1_NATIVE
		fprintf(stderr, "--recompiler-map requires a native executable\n");
		return 2;
#endif
		if (interp || split_screen || link_player) {
			fprintf(stderr, "--recompiler-map requires single-cabinet native execution without --interp\n");
			return 2;
		}
	}
	const bool replay_mode = !replay_path.empty();
	if (split_layout_set && !split_screen) {
		fprintf(stderr, "--split-layout needs --split-screen\n");
		return 2;
	}
#ifdef __ANDROID__
	const bool automatic_local_multiplayer = game_part.local_multiplayer() && !split_screen &&
		!arg_arcade && !link_player && !link_port_set && !replay_mode && record_path.empty() &&
		recompiler_map.empty() && !getenv("M1_SCRIPT") && !hud_benchmark;
#else
	const bool automatic_local_multiplayer = game_part.local_multiplayer() && !split_screen &&
		!arg_arcade && !link_player && !link_port_set && !replay_mode && record_path.empty() &&
		recompiler_map.empty() && !getenv("M1_SCRIPT");
#endif
	const bool local_pair_mode = split_screen || automatic_local_multiplayer;
	if (local_pair_mode && (!game_part.local_multiplayer() || link_player || link_port_set || arg_arcade ||
		replay_mode || !record_path.empty() || getenv("M1_SCRIPT") ||
		(arg_full == 1 && !split_screen && !automatic_local_multiplayer))) {
		fprintf(stderr, "two-cabinet modes require a game supporting local multiplayer and PC play without --link-player/--link-port, input replay, or M1_SCRIPT; --fullscreen requires --local-multiplayer/--split-screen\n");
		return 2;
	}
	if (link_port_set && !link_player) { fprintf(stderr, "--link-port needs --link-player\n"); return 2; }
	local_link link;
	if (link_player) {
		if (host_game().name != "vr" || arg_arcade || replay_mode) {
			fprintf(stderr, "--link-player is experimental VR-only, in PC play style, without input replay\n");
			return 2;
		}
		if (!link.open(link_player, link_port)) return 1;
		SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
	}
	if (!record_path.empty() && !replay_mode) {
		fprintf(stderr, "--record-inputs needs --replay-inputs: it records the replayed prefix plus the manual play after it\n");
		return 2;
	}
	// a session's saves (each pause, the reset or quit) update its own file; an earlier
	// session's recording, or the one being replayed, is never written over
	if (!record_path.empty()) {
		std::error_code ec;
		if (std::filesystem::exists(record_path, ec)) {
			fprintf(stderr, "--record-inputs %s: the file is already there; give a new name (or delete it) to keep the earlier recording safe\n",
				record_path.c_str());
			return 2;
		}
	}
	if (replay_until > 0 && !replay_mode) {
		fprintf(stderr, "--replay-until needs --replay-inputs\n");
		return 2;
	}
	if (replay_mode) {
		if ((host_game().name != "swa" && host_game().name != "wingwar") || getenv("M1_SCRIPT")) {
			fprintf(stderr, "--replay-inputs supports SWA and Wing War and cannot be combined with M1_SCRIPT\n");
			return 2;
		}
		if (const auto error = input_replay::load(replay_path, host_game(), replay); !error.empty()) {
			fprintf(stderr, "input replay: %s\n", error.c_str());
			if (preview_credits) message_box(SDL_MESSAGEBOX_ERROR, host_title(), error);
			return 2;
		}
		if (replay_until > 0) {
			if (size_t(replay_until) >= replay.frames.size()) {
				fprintf(stderr, "--replay-until %ld: the recording has %zu frames; give fewer (or leave it out to replay them all)\n",
					replay_until, replay.frames.size());
				return 2;
			}
			replay.frames.resize(size_t(replay_until));
		}
	}
	// Where the game comes from: a regions folder (our own builds, tools/romset.py: build/vf by
	// default), else the player's zips in their own data folder, which also holds the settings,
	// saves and backgrounds/.
	if (const char *sc = getenv("M1_SCRIPT")) load_script(sc);
	model1::regions game;
	game.title = host_game();
	const char *portable = nullptr;   // (portable mode: the marker's name)
	const char *launcher_data = getenv("RECOMPLAUNCHER_DATA");
	if (launcher_data && !*launcher_data) launcher_data = nullptr;
	{
		std::error_code ec;
		if (arg_game_zip.empty() && !launcher_data && std::filesystem::exists(dir + "/maincpu.bin", ec)) {
			game = load_regions(dir, host_game());
			if (const char *data = std::getenv("M1_DATA")) {
				if (!*data) {
					fprintf(stderr, "Could not use isolated data directory: M1_DATA is empty\n");
					return 1;
				}
				std::filesystem::create_directories(data, ec);
				if (ec || !std::filesystem::is_directory(data, ec)) {
					fprintf(stderr, "Could not use isolated data directory %s: %s\n",
						data, ec ? ec.message().c_str() : "not a directory");
					return 1;
				}
				dir = data;
			}
		} else {
			// portable mode (a file named portable.txt beside the program, or beside a Mac's .app)
			// keeps everything in the program's folder and nothing anywhere else: not even the
			// user data folder made (SDL_GetPrefPath makes it), nor a copy of the zips kept there.
			// Else a "roms" folder next to the program (the Steam Deck package) keeps the rest
			// there, the zips also kept in the player's data folder; else the player's data folder.
			const char *base = SDL_GetBasePath();
			const std::string here = base ? std::string(base) : std::string();
			const std::string home = program_folder();
			portable = launcher_data ? nullptr : portable_marker(home);
			const std::string app_name = host_app_name();
			char *pref = portable || launcher_data ? nullptr : SDL_GetPrefPath(nullptr, app_name.c_str());
			std::string keep = pref ? pref : "";                                 // (the zips kept across updates)
			if (getenv("M1_DATA")) keep.clear();                                 // (testing: the player's own left alone)
			if (const char *k = getenv("M1_KEEP"); k && !portable) keep = k;     // testing: another user's data folder
			if (launcher_data) {
				dir = (std::filesystem::path(launcher_data) / std::string(host_game().name)).string();
				keep.clear();
			}
			else if (getenv("M1_DATA")) dir = getenv("M1_DATA");                 // testing
			else if (portable) dir = home;
			else if (!here.empty() && std::filesystem::is_directory(here + "roms", ec)) dir = here;
			else dir = pref ? pref : ".";
			SDL_free(pref);
			while (!keep.empty() && keep.back() == '/') keep.pop_back();
			while (dir.size() > 1 && (dir.back() == '/' || dir.back() == '\\') && dir[dir.size() - 2] != ':') dir.pop_back();   // (but a drive's root)
			// A player's build has no console (a Mac app, a Windows GUI program, a Steam shortcut):
			// its messages go to log.txt in the data folder instead, for when something goes wrong.
			if (!isatty(fileno(stderr))) {
				std::filesystem::create_directories(dir, ec);
				const std::string log_name = link_player ? "/link-" + std::to_string(link_player) + ".log" : "/log.txt";
				freopen((dir + log_name).c_str(), "w", stderr);
				setvbuf(stderr, nullptr, _IONBF, 0);
			}
			// the log's first line: which build (as the menu's footer), and where it runs
			fprintf(stderr, "%s %s (%s) on %s, %d logical processors, %d MB of memory\n", app_name.c_str(), M1_VERSION, *M1_DATE ? M1_DATE : "no date",
					SDL_GetPlatform(), SDL_GetNumLogicalCPUCores(), SDL_GetSystemRAM());
			if (portable) fprintf(stderr, "portable (%s): everything in %s\n", portable, dir.c_str());
			else if (home.find("/AppTranslocation/") != std::string::npos)   // (macOS runs a downloaded app from a hidden copy until it's moved)
				fprintf(stderr, "run from macOS's hidden copy of the app (App Translocation): a portable.txt beside it isn't seen until the app is moved with the Finder\n");
			// the player's ROM folder: the command line's, else M1_ROMS, else settings.ini's
			std::string roms_folder, from;
			if (!arg_roms.empty()) roms_folder = player_folder(arg_roms), from = "--roms";
			else if (const char *e = getenv("M1_ROMS"); e && *e) roms_folder = player_folder(e), from = "M1_ROMS";
			else {
				settings pre;
				pre.load(dir + "/settings.ini", controls);
				if (!pre.roms_folder.empty()) roms_folder = player_folder(pre.roms_folder, dir), from = "settings.ini";
			}
			if (!roms_folder.empty()) fprintf(stderr, "ROM folder (%s): %s\n", from.c_str(), roms_folder.c_str());
			else fprintf(stderr, "ROM folder: %s\n", (std::filesystem::path(dir) / "roms").string().c_str());
			if (!arg_game_zip.empty()) {
				const auto &set = game_part.romset();
				std::vector<std::string> zips{arg_game_zip};
				if (arg_io_zip.empty()) {
					const auto io_name = set.use_advanced_ioboard ? "model1io2.zip" : "model1io.zip";
					const auto beside = std::filesystem::path(arg_game_zip).parent_path() / io_name;
					if (std::filesystem::is_regular_file(beside, ec)) arg_io_zip = beside.string();
					else {
						const auto saved = std::filesystem::path(dir) / "roms" / io_name;
						if (std::filesystem::is_regular_file(saved, ec)) arg_io_zip = saved.string();
					}
				}
				if (!arg_io_zip.empty()) zips.push_back(arg_io_zip);
				romset::result result = romset::load(set, zips);
				if (!result.ok) {
					fprintf(stderr, "ROM archives: %s\n", result.error.c_str());
					if (!getenv("M1_HIDDEN")) {
						SDL_Init(SDL_INIT_VIDEO);
						message_box(SDL_MESSAGEBOX_ERROR, set.display_name, result.error);
					}
					return 1;
				}
				game = std::move(result.regions);
			} else if (!first_launch(game_part.romset(), dir, keep == dir ? std::string() : keep, roms_folder, game)) return getenv("M1_HIDDEN") ? 1 : 0;
			if (getenv("M1_VALIDATE_ROMS")) return 0;
		}
	}
	if (local_pair_mode) {
#ifdef M1_NATIVE
		return run_two_cabinets(std::move(game), dir, find_assets(), arg_scale, arg_aspect, interp,
			(split_screen || automatic_local_multiplayer) ? layout : cabinet_layout::windows, arg_full, bitmap_fonts);
#else
		fprintf(stderr, "two-cabinet modes require the native host build\n");
		return 2;
#endif
	}
	if (link_player) {
		dir += "/link-" + std::to_string(link_player);
		std::error_code ec;
		std::filesystem::create_directories(dir, ec);
		if (ec) { fprintf(stderr, "VR link: cannot create cabinet data folder %s: %s\n", dir.c_str(), ec.message().c_str()); return 1; }
	}
	const std::string settings_path = dir + "/settings.ini";
	settings cfg;
	bool cfg_dirty = false;      // saved at exit only when the player changed something
	// The first run's render scale: 2x everywhere (the pictures are drawn on the CPU, and a thread
	// count says little about how fast it is); the menu goes higher. Steam sets SteamDeck=1 on the
	// Deck: fullscreen, 16:10.
	cfg.scale = 2;
	cfg.fps = game::get_video(host_game()).default_fps;
	if (getenv("SteamDeck")) { cfg.fullscreen = true; cfg.aspect = 2; }
	for (int p = 0; p < 2; p++)
		cfg.ctl[p] = player_controls::defaults(p, controls);
	cfg.load(settings_path, controls, &game_part);
	if (hud_benchmark) {
		cfg.arcade = true;
		cfg.scale = cfg.aa = 1;
		cfg.fps = hud_benchmark_fps;
		cfg.renderer3d = 1;
	}
	if (link_player) cfg.arcade = false;
	if (arg_scale) cfg.scale = std::clamp(arg_scale, 1, 6);
	if (arg_aspect >= 0) cfg.aspect = arg_aspect;
	if (arg_full >= 0) cfg.fullscreen = arg_full;
	if (arg_arcade) cfg.arcade = true;
	if (replay_mode && !preview_credits) {
		cfg.arcade = true;
		cfg.aspect = 1;
		cfg.scale = 1;
		cfg.aa = 1;
		cfg.fps = 30;
		fprintf(stderr, "input replay: cold boot, arcade 4:3 at 1x; saves isolated; manual handoff after %zu frames\n", replay.frames.size());
	}
	g_pc_mode = !cfg.arcade;
	if (preview_credits) g_pc_mode = false;
	// the 3D's renderer: M1_3D=cpu|gpu|auto (tests) over the setting
	if (const char *r = getenv("M1_3D")) cfg.renderer3d = !strcmp(r, "cpu") ? 0 : !strcmp(r, "gpu") ? 1 : 2;
#if M1_GPU3D_METAL
	gpu3d_metal_prewarm();   // (its shaders compiled while the game boots: ready if the menu or Auto picks it)
#endif
	int aspect_i = cfg.aspect;
	const bool fullscreen = cfg.fullscreen;
	const int scale = cfg.scale;
	model1 m(std::move(game));
	m.benchmark_vertex_reuse = benchmark_vertex_reuse;
#ifdef __APPLE__
	if (hud_benchmark) {
		if (!mac_benchmark_swa) m.hud_partial_updates = mac_benchmark_hud;
		m.early_face_rejection = mac_benchmark_clip;
	}
#endif
#if defined(__ANDROID__) && defined(M1_ALWAYS_FRAME_TIMINGS)
	m.hud_benchmark_baseline = hud_benchmark_baseline;
	m.trace_simulation_phases = benchmark_sim_timing;
	if (hud_benchmark) {
		m.hud_partial_updates = hud_benchmark_partial;
		m.early_face_rejection = benchmark_early_clip;
	}
	if (hud_benchmark) fprintf(stderr, "HUD benchmark: %s at %d FPS\n",
		hud_benchmark_baseline ? "baseline" : benchmark_vertex_reuse ? "vertices" :
			benchmark_lighting ? "lighting" : benchmark_sim_timing ? "sim-timing" :
			benchmark_sustained ? (benchmark_render_hint ? "sustained-hint" : "sustained-base") :
			benchmark_render_hint ? "render-hint" : benchmark_worker_4_7 ? "worker-4-7" : benchmark_early_clip ? "early-clip" :
			hud_benchmark_partial ? "partial" : "updated", hud_benchmark_fps);
	else if (hud_benchmark_partial) fprintf(stderr, "HUD diagnostics: partial updates enabled for manual play\n");
#else
	(void)hud_benchmark_baseline;
	(void)hud_benchmark_partial;
#endif
#ifdef __ANDROID__
	if (!hud_benchmark && m.title().name == "vr")
		fprintf(stderr, "VR HUD: partial layer updates enabled\n");
	if (!hud_benchmark && m.early_face_rejection)
		fprintf(stderr, "Renderer: early face rejection enabled\n");
#endif
	if (link_player) m.enable_link([&](const m1comm::memory &out, m1comm::memory &in) { return link.exchange(out, in); });
	m.enable_sound();
	// antialiasing draws larger and averages down: within 8x the arcade's size in all (at 48:9 that is
	// already 15,872 x 3,072 and close to 1 GB of buffers; more would fail on ordinary machines)
	auto aa_fit = [](int scale, int aa) { return std::max(1, std::min(aa, 8 / scale)); };
	m.set_render_scale(scale * aa_fit(scale, cfg.aa));   // antialiasing: drawn larger, averaged down
	m.set_edge_aa(cfg.aa == 0);                           // or Low: the edges smoothed
	m.set_smooth(cfg.fps != 30);
	m.set_sky_filter(cfg.smooth_bg);
	m.set_aspect(ASPECTS[aspect_i] > 0 ? ASPECTS[aspect_i] : 16.0f / 9.0f);
	// the real I/O board's 93C46 and the stand-in's image are laid out differently
	const std::string nv_path = dir + "/nvram.sav",
		ee_path = dir + (m.real_ioboard() ? "/eeprom_93c46.sav" : "/eeprom.sav");
	if (!replay_mode) {
		load_blob(nv_path, m.nvram().data(), m.nvram().size());
		if (!load_blob(ee_path, m.eeprom(), model1::EEPROM_SIZE)) {
			const auto fresh = game_part.new_eeprom(m);   // (no saves yet: a new player's settings)
			if (fresh.size() == model1::EEPROM_SIZE) memcpy(m.eeprom(), fresh.data(), fresh.size());
		}
	} else input_replay::start(m, replay);
	// the backup as loaded: the autosave in the loop writes it once it differs (free play set at
	// boot, the game's first settings, an arcade setting changed in the first seconds)
	auto backup_hash = [&] {
		uint64_t h = 1469598103934665603ull;
		for (uint8_t b : m.nvram()) h = (h ^ b) * 1099511628211ull;
		for (size_t i = 0; i < model1::EEPROM_SIZE; i++) h = (h ^ m.eeprom()[i]) * 1099511628211ull;
		return h;
	};
	uint64_t saved_hash = backup_hash();
	if (!interp) m.run_cpu = [](int n) { rec::run(n); };
	// the game's own part of the host (its settings, pages, cheats); the menu's side is filled in
	// once the menu is made
	host_context game_ctx{ m, dir, find_assets(), g_pc_mode, [&] { cfg_dirty = true; }, {}, {}, {} };
	game_ctx.replay = replay_mode;
	game_ctx.link_player = link_player;
	game_ctx.race_replay_enabled = game_part.replay() && link_player == 0;
	if (!interp) game_ctx.restart_cpu_runtime = [] { rec::reset_run_state(); };
	game_part.start(game_ctx);   // (before the code is recompiled: an instruction it changes goes in it)
	if (!replay_mode && !load_additional_saves(game_part, dir)) return 1;
	const std::string rank_path = *game_part.save_sidecar_name() ? dir + "/" + game_part.save_sidecar_name() : std::string();
	uint32_t rank_saved = game_part.save_sidecar_version();
	if (!rank_path.empty())
		if (FILE *f = fopen(rank_path.c_str(), "rb")) {
			std::string text;
			char buf[4096];
			for (size_t n; (n = fread(buf, 1, sizeof buf, f)) > 0;) text.append(buf, n);
			fclose(f);
			game_part.load_sidecar(text);
		}
	bg_saver saver(save_blob);   // (the autosave's writes, off the game's thread)
	bool rank_put = false;   // (the game's file handed to it: the last save at quit writes it whatever, in case its write failed)
	auto save_rank_names = [&](bool now) {
		if (rank_path.empty() || (game_part.save_sidecar_version() == rank_saved && !(now && rank_put))) return;
		const std::string text = game_part.save_sidecar();
		if (!now) { saver.put(rank_path, text.data(), text.size()); rank_saved = game_part.save_sidecar_version(); rank_put = true; return; }
		if (save_blob(rank_path, reinterpret_cast<const uint8_t *>(text.data()), text.size())) rank_saved = game_part.save_sidecar_version();
	};
#ifdef M1_NATIVE
	// The game's code, recompiled to native code from this ROM, now (tens of milliseconds); the
	// address map says where the code is. Without it the game runs on the interpreter.
	const std::string map_path = recompiler_map.empty()
		? find_assets() + "/" + std::string(game::get(host_game()).recompiler_map)
		: recompiler_map;
	auto recompile = [&] {
		rec::hints map;
		std::vector<uint8_t> mem = m.maincpu_rom();
		mem.resize(0x2000000);
		rec::native_stats st;
		const bool ok = map.read(map_path) && rec::build_native(mem, map, &st);
		if (ok)
			fprintf(stderr, "recompiled %zu functions (%zu instructions) to %zu KB of native code in %.0f ms\n",
					st.functions, st.instructions, st.code_bytes / 1024, st.ms);
		return ok;
	};
	if (!interp) {
		rec::attach(m.cpu(), host_game().name);
		if (!recompile()) {
			// Still playable, just slower: say so (the log is the only console a packaged build has).
			const std::string why = "Couldn't recompile the game (" + map_path + " missing or unusable, "
									"or no executable memory): running it on the slower interpreter instead.";
			fprintf(stderr, "%s\n", why.c_str());
			message_box(SDL_MESSAGEBOX_WARNING, host_title(), why);
			rec::detach(m.cpu());
			interp = true;
			m.run_cpu = nullptr;
		}
	}
#endif
	scene_sync sync;                     // clean scene changes (the menu's Display page)
	sync.enabled = true;                 // always: it is a fix, not a choice
	// Reset; the PC build then runs through the boot screen (about 3.5 s of settings text) unseen.
	auto boot = [&] {
		m.reset();
		if (!interp) rec::attach(m.cpu(), host_game().name);   // a fresh game stack
		m.forget_camera();   // (past_boot: this boot's)
		if (!g_pc_mode) { sync.start(); return; }
		m.set_drawing(false);
		for (int i = 0; game::get(host_game()).camera_ram && i < 900 && !m.past_boot(); i++) m.run_frame();
		game_part.skip_boot();
		m.set_drawing(true);
		m.m_audio_out.clear();
		sync.start();
	};
	const game::video_traits *traits = game::get_definition(host_game()).video;
	const bool has_skies = traits && !traits->skies.empty();
	const bool has_background_filter = has_skies;
	if (has_skies) {   // hi-res stage skies: the game's, then the player's own, which win
		load_backgrounds(m, find_assets() + "/games/" + std::string(host_game().name) + "/backgrounds");
		load_backgrounds(m, dir + "/backgrounds");
	}
	game_part.set_picture_shape(ASPECTS[aspect_i]);
	game_part.before_boot();
	game_part.play_style_changed();
	boot();
	if (link.failed()) return 1;
	if (!replay_mode && game_part.booted()) boot();   // replays must start at frame zero, without operator-setting changes
	if (link.failed()) return 1;

	// Video is a must (with a message if it fails: a player's build has no console); sound and
	// pads aren't: without a sound device the game keeps time by the clock.
	auto fail = [](const char *what) {
		const std::string msg = std::string(what) + ": " + SDL_GetError();
		fprintf(stderr, "%s\n", msg.c_str());
		message_box(SDL_MESSAGEBOX_ERROR, host_title(), msg);
		return 1;
	};
#ifdef _WIN32
	// Windows only lets the program in front hand over the foreground: started from another program,
	// the game could open behind it with the keys going there. SDL's raise can force it.
	SDL_SetHint(SDL_HINT_FORCE_RAISEWINDOW, "1");
	// Power throttling off for the game (as VF2's and VF3's): its threads at the clocks and on the cores the
	// scheduler gives a program that's in use, and its timers as fine as asked for, even minimized. (Windows 11
	// otherwise may put a game it thinks is in the background on the efficiency cores, at their low clocks.)
	{
		using set_t = BOOL(WINAPI *)(HANDLE, PROCESS_INFORMATION_CLASS, LPVOID, DWORD);
		if (auto set = reinterpret_cast<set_t>(reinterpret_cast<void *>(GetProcAddress(GetModuleHandleA("kernel32.dll"), "SetProcessInformation")))) {
			PROCESS_POWER_THROTTLING_STATE st{};
			st.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
			st.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED | PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
			st.StateMask = 0;
			if (!set(GetCurrentProcess(), ProcessPowerThrottling, &st, sizeof st)) {   // (Windows 10 before 21H2 has no timer flag)
				st.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
				if (!set(GetCurrentProcess(), ProcessPowerThrottling, &st, sizeof st))
					fprintf(stderr, "couldn't disable Windows power throttling: error %lu\n", GetLastError());
			}
		}
	}
#endif
#ifdef __ANDROID__
	SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
#endif
	if (!SDL_Init(SDL_INIT_VIDEO)) return fail("Couldn't start the video");
	if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) fprintf(stderr, "no gamepads: %s\n", SDL_GetError());
	if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) fprintf(stderr, "no sound: %s\n", SDL_GetError());
	// Match the render scale and picture shape, capped to the usable display.
	int win_w = 1366, win_h = 768;
	// testing: M1_WINDOW=WxH, the window's size in points (a hidden one as large as a player's screen)
	const bool fixed_window = getenv("M1_WINDOW") && sscanf(getenv("M1_WINDOW"), "%dx%d", &win_w, &win_h) == 2;
	if (!fixed_window) {
		const auto size = initial_window_size(cfg.scale, ASPECTS[aspect_i], 16.0f / 9.0f, true);
		win_w = size.x;
		win_h = size.y;
	}
	window_fullscreen fullscreen_state;
	SDL_Window *win = SDL_CreateWindow(host_window_title(), win_w, win_h,
									   SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY |
									   window_fullscreen::creation_flags(fullscreen) |
									   (getenv("M1_HIDDEN") ? SDL_WINDOW_HIDDEN : 0));   // testing: never on screen
	if (!win) return fail("Couldn't open the window");
	if (window_fullscreen::borderless && fullscreen && !fullscreen_state.set(win, true))
		return fail("Couldn't enter fullscreen");
	set_window_icon(win);
	SDL_HideCursor();
	// Started from a terminal, the window can open behind it or without the keyboard (the keys go
	// to the terminal): take it, and again once the first picture is up if it still isn't ours.
	if (!getenv("M1_HIDDEN")) SDL_RaiseWindow(win);
	int focus_checks = 600;   // about 5 s: going fullscreen on a Mac moves to a new Space, which takes a while
	SDL_Renderer *ren = nullptr;
	// Why the pictures or the 3D are on the CPU when the setting isn't CPU: said on screen, not only in the log (a
	// player whose GPU couldn't be used just saw a slow game). cpu_why_new: not said yet.
	std::string cpu_why;
	bool cpu_why_new = false;
	// (why: what happened, in a player's words; then what to do. None with a renderer chosen by hand, SDL_RENDER_DRIVER)
#ifdef __APPLE__
	static const char *UPDATE = "Updating macOS may help; the next start tries the GPU again.";
#else
	static const char *UPDATE = "Updating the graphics driver may help; the next start tries the GPU again.";
#endif
	static const char *NEXT = "The next start tries the GPU again.";
	auto on_cpu_because = [&](const std::string &why, const char *what_to_do) {
		if (cpu_why.empty() && !getenv("SDL_RENDER_DRIVER")) { cpu_why = why + "." + (*what_to_do ? std::string(" ") + what_to_do : ""); cpu_why_new = true; }
	};
#if M1_GPU3D_SDL
	// The 3D on the GPU wanted (Auto or GPU): SDL's "gpu" renderer (Direct3D 12 on Windows, Vulkan on
	// Linux and the Deck), whose device the 3D's compute shares, drawing straight into the renderer's
	// textures: nothing comes back to the CPU and nothing waits for the GPU (vf1-recomp #11: on a
	// Radeon 780M at 6x each picture's 3D came back, 37 MB, was merged on the CPU and went up again,
	// the GPU idle at its lowest clock in between). Else, or if it won't start or can't put pictures
	// together exactly, SDL's usual one and the 3D on a device of its own, as before. (SDL_RENDER_DRIVER,
	// SDL's own, chooses over this; M1_NO_GPU_RENDERER=1 skips it, tests. A start that closed while
	// starting it leaves gpu-start.crashed, as the 3D's own start does below: SDL's usual one then.)
	const std::string gpu_marker = dir + "/gpu-start.crashed";
	// (a marker holds the build that left it: another build's, a driver or a fix since, the GPU tried again)
	auto marker_by = [&](const std::string &path) {
		std::string by;
		size_t n = 0;
		if (void *d = SDL_LoadFile(path.c_str(), &n)) { by.assign(static_cast<const char *>(d), n); SDL_free(d); }
		else fprintf(stderr, "couldn't read GPU start marker %s: %s\n", path.c_str(), SDL_GetError());
		return by;
	};
	auto marker_crashed = [&](const std::string &path) {
		if (!SDL_GetPathInfo(path.c_str(), nullptr)) return false;
		const std::string by = marker_by(path);
		if (by == settings::BUILD) { on_cpu_because("the graphics driver closed the game the last time the GPU started", "Press left or right on Display > 3D renderer to try it again from the next start."); return true; }
		fprintf(stderr, "the GPU: %s closed while starting it: this build tries it again\n", by.empty() ? "an older build" : by.c_str());
		return false;
	};
	// (one marker over the whole of the GPU's start: the renderer, the 2D's check, the 3D's device and its first test
	// picture, the Windows retries on the other driver too; taken away once Auto's first measure is done)
	bool marker_mine = false;
	auto leave_marker = [&](const std::string &path) {
		if (marker_mine) return;
		marker_mine = write_marker(path, settings::BUILD);
	};
#ifdef _WIN32
	// (Windows: a start on Vulkan, chosen first, that closed the game: Direct3D 12 first from now on and tried this start,
	// not the CPU. Display > Graphics driver says so and puts Vulkan first again. On Direct3D 12 too: the CPU, as anywhere.)
	if (cfg.renderer3d != 0 && !getenv("SDL_GPU_DRIVER") && cfg.graphics == 0 && gpu3d_prefer_vulkan() &&
		SDL_GetPathInfo(gpu_marker.c_str(), nullptr) && marker_by(gpu_marker) == settings::BUILD) {
		fprintf(stderr, "the GPU: the last start closed while starting it on Vulkan: Direct3D 12 first from now on (Display > Graphics driver)\n");
		cfg.graphics = 1;
		if (!cfg.save(settings_path, game_part)) cfg_dirty = true;
		SDL_RemovePath(gpu_marker.c_str());
	}
#endif
	// (Windows: Vulkan first on any card, unless Graphics driver is Direct3D 12; SDL_GPU_DRIVER chooses over both)
	const bool vk_first = !getenv("SDL_GPU_DRIVER") && cfg.graphics == 0 && gpu3d_prefer_vulkan();
	bool ren_vk = false;   // (the gpu renderer started on Vulkan, chosen first)
	if (cfg.renderer3d != 0 && !getenv("SDL_RENDER_DRIVER") && !getenv("M1_NO_GPU_RENDERER") && !marker_crashed(gpu_marker)) {
		leave_marker(gpu_marker);
		// (Windows: Vulkan first, Direct3D 12 if it won't start, gpu3d_prefer_vulkan)
		if (vk_first) {
			SDL_SetHint(SDL_HINT_GPU_DRIVER, "vulkan");
			ren = SDL_CreateRenderer(win, "gpu");
			ren_vk = ren != nullptr;
			fprintf(stderr, "SDL's gpu renderer: Vulkan (Windows, first): %s\n", ren ? "started" : SDL_GetError());
			SDL_ResetHint(SDL_HINT_GPU_DRIVER);
		}
		if (!ren) ren = SDL_CreateRenderer(win, "gpu");
		if (!ren) fprintf(stderr, "SDL's gpu renderer: %s (SDL's usual renderer instead)\n", SDL_GetError());
	}
#endif
	if (!ren) ren = SDL_CreateRenderer(win, nullptr);
	if (!ren) return fail("Couldn't start the graphics");
	SDL_SetRenderVSync(ren, 1);          // one picture per refresh of the screen (smooth motion fills them)
	SDL_Texture *tex = nullptr;
	std::unique_ptr<replay_session> race_session;
	model1 *race_replay_machine = nullptr;
	auto aa_now = [&] { return m.render_scale() / std::max(1, cfg.scale); };   // the antialiasing in use
	// Antialiasing: the picture is drawn cfg.aa times larger each way and each aa x aa block
	// averaged into one pixel of what is shown.
	auto shown_w = [&] { return m.frame_w() / aa_now(); };
	auto shown_h = [&] { return m.frame_h() / aa_now(); };
	std::vector<uint32_t> aa_buf;
	// the antialiased picture into dst (stride in pixels): a buffer, or the texture's own memory
	auto aa_into = [&](const model1 &picture, uint32_t *dst, size_t stride) {
		const int k = aa_now();
		const int w = shown_w(), h = shown_h(), sw = picture.frame_w();
		const uint32_t *src = picture.frame().data();
		// red and blue added together in one word (0x00ff00ff lanes), green in another: 9 pixels
		// fit (9 x 255 < 4096), and the average is a multiply and a shift, not a divide
		parallel_rows(h, [&](int y0, int y1) {
			for (int y = y0; y < y1; y++) {
				uint32_t *d = dst + size_t(y) * stride;
				const uint32_t *r0 = src + size_t(y * k) * sw;
				if (k == 2) {
					const uint32_t *r1 = r0 + sw;
					for (int x = 0; x < w; x++) {
						const uint32_t a0 = r0[2 * x], a1 = r0[2 * x + 1], b0 = r1[2 * x], b1 = r1[2 * x + 1];
						const uint32_t rb = (a0 & 0xff00ff) + (a1 & 0xff00ff) + (b0 & 0xff00ff) + (b1 & 0xff00ff);
						const uint32_t g = (a0 & 0xff00) + (a1 & 0xff00) + (b0 & 0xff00) + (b1 & 0xff00);
						d[x] = ((rb >> 2) & 0xff00ff) | ((g >> 2) & 0xff00);
					}
				} else if (k == 3) {
					const uint32_t *r1 = r0 + sw, *r2 = r1 + sw;
					for (int x = 0; x < w; x++) {
						uint32_t rb = 0, g = 0;
						for (int i = 0; i < 3; i++) {
							const uint32_t p = r0[3 * x + i], q = r1[3 * x + i], t = r2[3 * x + i];
							rb += (p & 0xff00ff) + (q & 0xff00ff) + (t & 0xff00ff);
							g += (p & 0xff00) + (q & 0xff00) + (t & 0xff00);
						}
						// / 9 as * 7282 >> 16 (exact for sums up to 2295)
						const uint32_t r = ((rb >> 16) * 7282) >> 16, bl = ((rb & 0xffff) * 7282) >> 16, gg = ((g >> 8) * 7282) >> 16;
						d[x] = r << 16 | gg << 8 | bl;
					}
				} else {
					for (int x = 0; x < w; x++) {
						uint32_t r = 0, g = 0, b = 0;
						for (int j = 0; j < k; j++) {
							const uint32_t *p = r0 + size_t(j) * sw + x * k;
							for (int i = 0; i < k; i++) { r += (p[i] >> 16) & 0xff; g += (p[i] >> 8) & 0xff; b += p[i] & 0xff; }
						}
						const uint32_t n = k * k;
						d[x] = (r / n) << 16 | (g / n) << 8 | (b / n);
					}
				}
			}
		});
	};
	auto shown_frame = [&](const model1 &picture) -> const uint32_t * {
		if (aa_now() == 1) return picture.frame().data();
		aa_buf.resize(size_t(shown_w()) * shown_h());
		aa_into(picture, aa_buf.data(), shown_w());
		return aa_buf.data();
	};
	// the picture into the texture: antialiasing averages straight into its memory (no extra copy)
	// The 2D enlarged and put together with the 3D by the GPU (gpu_compose.h), unless antialiasing
	// averages the picture down first, or the renderer can't (M1_CPU_2D=1: the CPU does it all, testing).
	// At startup the GPU puts a few known pictures together and the CPU the same ones: any difference,
	// or a feature this renderer lacks, and the CPU draws every picture whole for the session. The
	// first few of the game's own pictures are checked too. log.txt says which it is.
	gpu_compose gc;
	bool gpu_2d = false;
	// The GPU's picture against the CPU's, as vf2-recomp's check (its #3): judged by how wrong, not
	// how many. Colours (never the unused top byte) off by a little anywhere are a driver's rounding
	// (NVIDIA's on Direct3D 12 scales and blends a hair differently: vf1-recomp #16, an RTX 5080 at
	// 6x and 16:9 sent to the CPU by its first picture, then held to 60 a second); only more than 1%
	// of the picture off by more than 8 a channel is a GPU putting it together wrong.
	struct picture_diff { long long n = 0, big = 0; int most = 0; bool wrong = false; };
	auto compare = [](const std::vector<uint32_t> &g, const uint32_t *c, size_t px, bool loose) {
		picture_diff d;
		for (size_t i = 0; i < px; i++) {
			if (!((g[i] ^ c[i]) & 0xffffff)) continue;
			int off = 0;
			for (int k = 0; k < 24; k += 8) off = std::max(off, std::abs(int((g[i] >> k) & 0xff) - int((c[i] >> k) & 0xff)));
			if (loose && off <= 2) continue;   // (the 3D straight into the renderer's texture: a shadow over the 2D is the GPU's blend)
			d.n++;
			d.most = std::max(d.most, off);
			d.big += off > 8;
		}
		d.wrong = d.big > std::max(64LL, (long long)(px / 100));
		return d;
	};
	{
		const char *rname = SDL_GetRendererName(ren);
		std::string why;
		if (getenv("M1_CPU_2D")) why = "M1_CPU_2D";
		else if (!gc.init(ren)) why = "this renderer can't";
		else if (gc.self_check(why)) gpu_2d = true;
#if M1_GPU3D_SDL
		// (on Vulkan, chosen first, it can't: the gpu renderer on Direct3D 12 tried, as before Vulkan came first)
		if (!gpu_2d && ren_vk && rname && !strcmp(rname, "gpu") && !getenv("M1_CPU_2D")) {
			fprintf(stderr, "SDL's gpu renderer on Vulkan can't put pictures together exactly (%s): trying it on Direct3D 12\n", why.c_str());
			gc.reset();
			SDL_DestroyRenderer(ren);
			SDL_SetHint(SDL_HINT_GPU_DRIVER, "direct3d12");
			ren = SDL_CreateRenderer(win, "gpu");
			SDL_ResetHint(SDL_HINT_GPU_DRIVER);
			if (!ren) ren = SDL_CreateRenderer(win, nullptr);
			if (!ren) return fail("Couldn't start the graphics");
			SDL_SetRenderVSync(ren, 1);
			rname = SDL_GetRendererName(ren);
			why.clear();
			if (!gc.init(ren)) why = "this renderer can't";
			else if (gc.self_check(why)) gpu_2d = true;
		}
		if (!gpu_2d && rname && !strcmp(rname, "gpu") && !getenv("M1_CPU_2D")) {   // (SDL's usual one, which could)
			fprintf(stderr, "SDL's gpu renderer can't put pictures together exactly (%s): SDL's usual renderer instead\n", why.c_str());
			gc.reset();
			SDL_DestroyRenderer(ren);
			ren = SDL_CreateRenderer(win, nullptr);
			if (!ren) return fail("Couldn't start the graphics");
			SDL_SetRenderVSync(ren, 1);
			rname = SDL_GetRendererName(ren);
			why.clear();
			if (!gc.init(ren)) why = "this renderer can't";
			else if (gc.self_check(why)) gpu_2d = true;
		}
#endif
		if (gpu_2d) fprintf(stderr, "pictures put together on the GPU (renderer: %s)\n", rname ? rname : "?");
		else if (cfg.renderer3d != 0 && !getenv("M1_CPU_2D")) on_cpu_because("the GPU couldn't put the pictures together", UPDATE);   // (the 3D on the CPU by choice: SDL's usual renderer, which may not)
		// Low's edges smoothed there too (SDL's gpu renderer): the 3D then goes straight into its
		// texture with Low as without, nothing back to the CPU (vf1-recomp #16: an RTX 5080 at 6x,
		// Low, its 3D read back each picture for the CPU's smoothing, held at 60)
		if (!gpu_2d) fprintf(stderr, "pictures drawn on the CPU (renderer: %s; %s)\n", rname ? rname : "?", why.c_str());
		else if (gc.init_edge()) { m.set_gpu_edge(true); fprintf(stderr, "Low antialiasing's edges smoothed on the GPU\n"); }
	}
	// The 3D on the GPU (src/gpu/gpu3d.h, Display > 3D renderer): on the device SDL's Metal renderer
	// draws with; off the Mac SDL_GPU's (Direct3D 12 or Vulkan): the device of SDL's "gpu" renderer
	// when that's the renderer (its pictures straight into the renderer's textures), else a device of
	// its own (each picture's 3D back to the CPU); made only when the setting isn't CPU (M1_3D=cpu|gpu|auto
	// over it), its pictures checked against the CPU's before they're trusted. Any other renderer, or
	// no GPU: the CPU's. (Tests: M1_G3_OWN_DEVICE=1 a device of its own anyway, M1_G3_NO_TARGET=1 the
	// pictures back to the CPU anyway, M1_G3_NO_VERIFY=1 none checked.)
	std::unique_ptr<gpu3d> g3;
	bool g3_shared = false;       // (SDL_GPU: on the renderer's own device, drawing into its textures)
#if defined(__ANDROID__) && M1_GPU3D_SDL
	SDL_GPUDevice *g3_shared_device = nullptr;
#endif
	bool g3_next_start = false;   // (SDL_GPU: none made, the setting CPU as the game started)
	bool g3_crashed = false;      // (SDL_GPU: none made, the last start closed while starting it; a choice in the menu tries again)
#if M1_GPU3D_METAL
	{
		const char *rname = SDL_GetRendererName(ren);
		if (rname && !strcmp(rname, "metal")) g3 = gpu3d_create_metal_layer(SDL_GetRenderMetalLayer(ren));
		if (!g3) fprintf(stderr, "the 3D on the CPU: no GPU for it here (renderer: %s)\n", rname ? rname : "?");
	}
#elif M1_GPU3D_SDL
	{
		// (2026-10-15, as vf2-recomp's for its #6: an old card's driver (an HD 7800 with CRT Emudriver)
		// closed the game inside the GPU's start, with no message, at every start. A marker is left
		// while it starts: there next time, it crashed then, so the CPU's 3D, said so. Deleting
		// gpu-start.crashed tries again.)
		const std::string marker = dir + "/gpu-start.crashed";
		const bool crashed = cfg.renderer3d != 0 && !marker_mine && marker_crashed(marker);   // (marker_mine: this start's own)
		if (crashed) {
			fprintf(stderr, "the 3D on the CPU: the last start closed while starting the GPU's (%s; a new build tries it again)\n", marker.c_str());
			g3_next_start = g3_crashed = true;   // (the menu's choice: from the next start, the marker gone)
		}
		if (cfg.renderer3d != 0 && !crashed) {
			const uint64_t t0 = SDL_GetTicksNS();
			leave_marker(marker);
			{
				const char *rn = SDL_GetRendererName(ren);
				if (gpu_2d && rn && !strcmp(rn, "gpu") && !getenv("M1_G3_OWN_DEVICE")) {
					auto *device = SDL_GetGPURendererDevice(ren);
					g3_shared = (g3 = gpu3d_create_sdlgpu_on(device)) != nullptr;
#if defined(__ANDROID__)
					if (g3_shared) g3_shared_device = device;
#endif
				}
			}
			if (!g3 && vk_first) g3 = gpu3d_create_sdlgpu("vulkan");
			if (!g3) g3 = gpu3d_create_sdlgpu();
			fprintf(stderr, "the 3D on the GPU: %s (%.0f ms to start)\n", g3 ? g3->name() : "none here (the CPU's 3D)", (SDL_GetTicksNS() - t0) / 1e6);
			if (!g3) on_cpu_because("the GPU's 3D couldn't start here", UPDATE);
		} else if (!crashed) {
			g3_next_start = true;
			fprintf(stderr, "the 3D on the CPU (the setting): the GPU's from the next start if chosen\n");
		}
	}
#else
	fprintf(stderr, "the 3D on the CPU: no GPU 3D in this build\n");
#endif
	if (g3) {
		if (const char *r = getenv("GPU3D_REPEAT")) g3->test_repeat = std::max(1, atoi(r));   // tests: a slow GPU
		m.set_gpu3d(g3.get());
		m.set_gpu3d_target(g3_shared && !getenv("M1_G3_NO_TARGET"));   // (tests: the pictures back to the CPU anyway)
		if (g3_shared) fprintf(stderr, "the 3D on the GPU: on the renderer's device, straight into its textures\n");
		if (const char *c = getenv("M1_GPU3D_CHECK")) m.m_gpu3d_check = std::max(0, atoi(c));
#if M1_GPU3D_SDL
		m.m_gpu3d_verify = hud_benchmark || getenv("M1_G3_NO_VERIFY") ? 0 : 3;
#endif
	}
	// Auto: the GPU whenever its test picture passes (the CPU only after a GPU error, for the run).
	struct auto3d_state {
		bool gpu = false;              // the GPU in use (Auto's choice, or GPU)
		bool broken = false;           // a GPU error: the CPU for the run
		uint64_t failed = 0;
		bool tested = false;           // SDL_GPU: its test picture checked against the CPU's
	} a3;
	auto auto_key = [&] { return std::to_string(cfg.scale) + "x" + std::to_string(cfg.aa); };
	auto auto_remember = [&](bool gpu) {
		const std::string k = auto_key() + ":";
		std::string out;
		size_t i = 0;
		while (i < cfg.auto_3d.size()) {
			size_t j = cfg.auto_3d.find(',', i);
			if (j == std::string::npos) j = cfg.auto_3d.size();
			const std::string e = cfg.auto_3d.substr(i, j - i);
			if (!e.empty() && e.compare(0, k.size(), k)) out += (out.empty() ? "" : ",") + e;
			i = j + 1;
		}
		cfg.auto_3d = out + (out.empty() ? "" : ",") + k + (gpu ? "g" : "c");
	};
	auto apply_3d = [&] { m.set_gpu3d_on(g3 && !a3.broken && a3.gpu); m.m_gpu3d_chosen = cfg.renderer3d == 1; };
	auto renderer_name = [&]() -> std::string {
#if M1_GPU3D_METAL
		if (!g3 || a3.broken) return "CPU (no GPU here)";
#elif M1_GPU3D_SDL
		if (!g3 && g3_crashed) return "CPU (GPU crashed: choose to retry)";
		if (!g3 && g3_next_start && !cfg.renderer3d) return "CPU";   // (none made, the setting CPU: there may well be a GPU)
		if (!g3 && g3_next_start && cfg.renderer3d) return cfg.renderer3d == 2 ? "Auto (from the next start)" : "GPU (from the next start)";
		// (the setting first, then why it's the CPU now: the GPU won't start here, or it failed in this run)
		if (!cfg.renderer3d && (!g3 || a3.broken)) return "CPU";
		if (!g3) return std::string(cfg.renderer3d == 2 ? "Auto" : "GPU") + " (CPU: the GPU won't start)";
		if (a3.broken) return std::string(cfg.renderer3d == 2 ? "Auto" : "GPU") + " (CPU for this run)";
#else
		if (!g3 || a3.broken) return "CPU (no GPU 3D in this build)";
#endif
		if (cfg.renderer3d == 2) return a3.gpu ? "Auto (GPU)" : "Auto (CPU)";
		return cfg.renderer3d == 1 ? "GPU" : "CPU";
	};
	// Auto's measure, before the first picture and at each new scale or antialiasing
	auto auto_measure = [&](const char *why) {
		if (!g3 || a3.broken) {
			a3.gpu = false; apply_3d();
			fprintf(stderr, "3D renderer: %s (%s): the CPU (no GPU 3D here)\n", cfg.renderer3d == 2 ? "Auto" : cfg.renderer3d ? "GPU" : "CPU", why);
			return;
		}
#if M1_GPU3D_SDL
		// (SDL_GPU: its picture of the test scene checked against the CPU's before it's used)
		// (Direct3D 12's test failing, Vulkan's tried at once: SDL_GPU's other on Windows, where some
		// older cards draw nothing on one and are fine on the other (vf2-recomp #3: a GTX 970); the
		// 3D has a device of its own, so the screen's renderer is untouched. SDL_GPU_DRIVER, SDL's
		// own, chooses over this.)
		for (int attempt = 0; !hud_benchmark && cfg.renderer3d != 0 && !a3.tested; attempt++) {
			a3.tested = true;
			long long d = -1;
			m.m_gpu3d_chosen = cfg.renderer3d == 1;
			const auto &dd = m.m_bench_diff;
			const bool checked = check_gpu_picture(m, *g3, g3_shared, &d);
			const long long px = (long long)m.frame_w() * m.frame_h();
			if (!checked) {
				if (d > 0) fprintf(stderr, "the 3D on the GPU (%s): its test picture isn't the CPU's (%lld of %lld pixels differ, %lld drawn on one only, %lld by more than %d)\n",
								   g3->name(), d, px, dd.cover, dd.big, model1::GPU_ROUNDING_COLOUR);
				else fprintf(stderr, "the 3D on the GPU (%s): its test picture failed\n", g3->name());
				// (and Vulkan, chosen first on Windows, failing: Direct3D 12's tried)
				const bool d3d = !strncmp(g3->name(), "direct3d12", 10), vk = vk_first && !strncmp(g3->name(), "vulkan", 6);
				if (attempt == 0 && (d3d || vk) && !getenv("SDL_GPU_DRIVER")) {
					m.set_gpu3d(nullptr);
					m.set_gpu3d_target(false);
					g3_shared = false;
					g3.reset();
					g3 = gpu3d_create_sdlgpu(d3d ? "vulkan" : "direct3d12");
					fprintf(stderr, "the 3D on the GPU: trying %s instead: %s\n", d3d ? "Vulkan" : "Direct3D 12", g3 ? g3->name() : "none here");
					if (g3) { m.set_gpu3d(g3.get()); a3.tested = false; continue; }
					a3.broken = true; a3.gpu = false; apply_3d();   // (g3 gone: the CPU's)
					on_cpu_because(d > 0 ? "the GPU drew the 3D wrongly here" : "the GPU's 3D failed its test here", UPDATE);
					return;
				}
				a3.broken = true; a3.gpu = false; apply_3d();
				fprintf(stderr, "the 3D on the GPU: the CPU for this run\n");
				on_cpu_because(d > 0 ? "the GPU drew the 3D wrongly here" : "the GPU's 3D failed its test here", UPDATE);
				return;
			}
			if (d > 0) fprintf(stderr, "the 3D on the GPU (%s): its test picture: %lld of %lld pixels differ by rounding (%lld drawn on one only, %lld by more than %d, colours by %d at most): keeping the GPU\n",
							   g3->name(), d, px, dd.cover, dd.big, model1::GPU_ROUNDING_COLOUR, dd.most);
			else fprintf(stderr, "the 3D on the GPU (%s): its test picture is the CPU's, pixel for pixel\n", g3->name());
			// (a test picture that failed on the first driver counted a failure: the one that passed starts clean,
			// else auto_tick took it for a failure in play at the first picture and threw a working GPU away)
			a3.failed = m.m_g3.failed;
		}
#endif
		if (cfg.renderer3d != 2) {
			a3.gpu = cfg.renderer3d == 1; apply_3d();
			fprintf(stderr, "3D renderer: the player's setting (%s): the %s\n", why, a3.gpu ? "GPU" : "CPU");
			return;
		}
		// Auto: the GPU, whenever it works (its test picture passed; any error later, the CPU for the
		// run). Measuring the two at the start and every 10 s chose the CPU on fast processors at low
		// scales (the GPU's measure waited for its picture to come back: an overestimate), and each
		// check drew four of the game's pictures on the CPU at the full size: a hitch at high scales
		// (a GPU drawn on the CPU, as in a virtual machine or a container: several times slower than the
		// CPU's own drawing, the CPU; as VF2's Auto)
		a3.gpu = !g3->software();
		auto_remember(a3.gpu);
		fprintf(stderr, "3D renderer: Auto (%s) at %dx, antialiasing %d: the %s\n", why, cfg.scale, cfg.aa, a3.gpu ? "GPU" : "CPU (its GPU is drawn on the CPU)");
		if (!a3.gpu) on_cpu_because("this computer has no graphics driver for its GPU, so the CPU's own 3D is faster here", "Installing the graphics card's driver puts it on the GPU.");
		apply_3d();
	};
	// after each picture: its time; Auto's checks
	auto auto_tick = [&] {
		if (!g3) return;
		const model1::gpu3d_stats &st = m.m_g3;
		if (st.failed != a3.failed) {
			a3.failed = st.failed;
			if (!a3.broken) {
				fprintf(stderr, "3D renderer: the GPU failed: the CPU for this run\n");
				if (st.wrong) on_cpu_because("the GPU drew the 3D wrongly here", UPDATE);   // (a game's picture checked: not the CPU's)
				else on_cpu_because("the GPU's 3D stopped working", NEXT);
			}
			a3.broken = true;
			a3.gpu = false;
			apply_3d();
			return;
		}
		if (st.ms <= 0.01) return;   // (no 3D)
		{   // every 10 s, to the log: the 3D's time a picture
			static uint64_t since = SDL_GetTicksNS();
			static double sum[2] = {}, gsum = 0, rsum = 0; static int n[2] = {};
			sum[st.gpu] += st.ms; n[st.gpu]++;
			if (st.gpu) { gsum += st.gpu_ms; rsum += st.rec_ms; }
			if (SDL_GetTicksNS() - since >= 10000000000ull) {
				fprintf(stderr, "the 3D: %s", renderer_name().c_str());
				for (int k = 1; k >= 0; k--) if (n[k]) fprintf(stderr, ", the %s %.2f ms a picture (%d)", k ? "GPU" : "CPU", sum[k] / n[k], n[k]);
				if (n[1]) fprintf(stderr, " [GPU: recording %.2f ms, on the GPU %.2f ms]", rsum / n[1], gsum / n[1]);
				{
					static uint64_t handed0 = 0;
					if (m.m_g3.handed > handed0) fprintf(stderr, ", %llu straight into the renderer's texture (not waited for)", (unsigned long long)(m.m_g3.handed - handed0));
					handed0 = m.m_g3.handed;
				}
				if (m.m_g3.checked) fprintf(stderr, ", checked %llu, %llu differ", (unsigned long long)m.m_g3.checked, (unsigned long long)m.m_g3.differ);
				fprintf(stderr, "\n");
				since = SDL_GetTicksNS(); sum[0] = sum[1] = gsum = rsum = 0; n[0] = n[1] = 0;
			}
		}
		// (Auto doesn't check the CPU against the GPU as it plays: the GPU, see auto_measure)
	};
	auto_measure("the start");
#if M1_GPU3D_SDL
	if (marker_mine) SDL_RemovePath(gpu_marker.c_str());   // (the GPU's start done, its first test picture too)
#endif
	std::set<int> gpu_failed;           // render scales the GPU couldn't put together (a part too large for it)
	// the pictures put together on the GPU (with antialiasing too: gpu_compose::resolve averages them
	// there, at_gpu_aa), or drawn whole by the CPU
	auto on_gpu = [&] { return gpu_2d && !gpu_failed.count(m.render_scale()); };
	int gpu_recheck = 0;                // a check that failed: the next pictures checked too (up to 2)
	bool gpu_dumped = false;            // a failed check's pictures written beside the log
	int gpu_verified = 0;               // the game's own pictures checked so far (the 1st, 60th and 600th)
	model1::gpu_parts parts;
	// The 3D's textures on the renderer's device (gpu3d::draw_target's), wrapped as the renderer's
	// own, made before a picture that needs them: the picture's size, again when it changes. Any
	// failure: the 3D comes back to the CPU as before, from then on.
	SDL_Texture *g3_tex[model1::G3_TARGETS] = {};
	uint64_t g3_wrapped = 0;
	int g3_tw = 0, g3_th = 0;
#if defined(__ANDROID__) && M1_GPU3D_SDL
	bool g3_resume_rewrap = false;
#endif
	auto g3_unwrap = [&] {
		gc.set_3d_targets(g3_tex, 0);
		for (SDL_Texture *&t : g3_tex) if (t) { SDL_DestroyTexture(t); t = nullptr; }
		g3_wrapped = 0; g3_tw = g3_th = 0;
	};
	auto g3_prepare = [&] {
		if (!g3 || !m.gpu3d_target()) return;
		const int w = m.frame_w(), h = m.frame_h();
		if (g3_tex[0] && g3_tw == w && g3_th == h && g3_wrapped == g3->targets_made()) return;
		g3_unwrap();
		bool ok = g3->make_targets(w, h, model1::G3_TARGETS);
		for (int i = 0; ok && i < model1::G3_TARGETS; i++) {
			SDL_PropertiesID pr = SDL_CreateProperties();
			SDL_SetNumberProperty(pr, SDL_PROP_TEXTURE_CREATE_FORMAT_NUMBER, SDL_PIXELFORMAT_ABGR8888);   // (RGBA8 in memory)
			SDL_SetNumberProperty(pr, SDL_PROP_TEXTURE_CREATE_ACCESS_NUMBER, SDL_TEXTUREACCESS_STATIC);
			SDL_SetNumberProperty(pr, SDL_PROP_TEXTURE_CREATE_WIDTH_NUMBER, w);
			SDL_SetNumberProperty(pr, SDL_PROP_TEXTURE_CREATE_HEIGHT_NUMBER, h);
			SDL_SetPointerProperty(pr, SDL_PROP_TEXTURE_CREATE_GPU_TEXTURE_POINTER, g3->target_handle(i));
			g3_tex[i] = SDL_CreateTextureWithProperties(ren, pr);
			SDL_DestroyProperties(pr);
			ok = g3_tex[i] != nullptr;
		}
		if (ok) ok = gc.set_3d_targets(g3_tex, model1::G3_TARGETS);
		if (!ok) {
			fprintf(stderr, "the 3D on the GPU: no %dx%d textures on the renderer for it (%s): its pictures come back to the CPU from now on\n", w, h, SDL_GetError());
			g3_unwrap();
			m.set_gpu3d_target(false);
#if defined(__ANDROID__) && M1_GPU3D_SDL
			g3_resume_rewrap = false;
#endif
			return;
		}
		g3_wrapped = g3->targets_made(); g3_tw = w; g3_th = h;
#if defined(__ANDROID__) && M1_GPU3D_SDL
		if (g3_resume_rewrap) {
			fprintf(stderr, "the 3D on the GPU: shared renderer textures restored after reset\n");
			g3_resume_rewrap = false;
		}
#endif
	};
	bool show_target = false;           // the picture on show is the GPU's (else tex)
	const int gpu_check = getenv("M1_GPU_CHECK") ? atoi(getenv("M1_GPU_CHECK")) : 0;   // testing: every nth checked
	int gpu_pictures = 0, gpu_checked = 0, gpu_differ = 0;
	int gpu_check_from = 0;             // (the GPU's pictures counted from here for the checks: a new scale or antialiasing checks again)
	// the picture on screen, for a file: put together by the GPU, it's drawn whole again first
	auto saved_frame = [&]() -> const uint32_t * {
		if (race_replay_machine) {
			if (race_replay_machine->frame_w() != m.frame_w() || race_replay_machine->frame_h() != m.frame_h()) {
				fprintf(stderr, "replay screenshot: picture size differs from the live display\n");
				return nullptr;
			}
			if (race_replay_machine->smooth())
				race_replay_machine->render_smooth(double(race_replay_machine->frame_number() - 1) +
					race_session->clock().presentation_offset(), false);
			return shown_frame(*race_replay_machine);
		}
		if (m.frame_unshown()) m.redraw();
		return shown_frame(m);
	};
	bool curtain = false;                // this pass: the frame to show is a curtain shown during a held scene change
	auto upload = [&] {
		show_target = false;
		// frame() put together in parts holds only the 3D, or a held scene's unshown picture: the
		// picture on show, drawn whole, is what goes up (but a curtain shown during a hold is
		// frame() as it is: redrawn, it was the scene before the hold, at the cost of a whole picture)
		if (m.frame_unshown() && !curtain &&
			!(race_replay_machine && !race_session->player()->seeking())) m.redraw();
		void *px; int pitch;
		if (aa_now() > 1 && SDL_LockTexture(tex, nullptr, &px, &pitch)) {
			aa_into(m, static_cast<uint32_t *>(px), size_t(pitch) / 4);
			SDL_UnlockTexture(tex);
		} else SDL_UpdateTexture(tex, nullptr, shown_frame(m), shown_w() * 4);
	};
	bool still_dirty = true;   // paused or in the menu: the picture changed since it was last uploaded
	auto make_texture = [&] {
		still_dirty = true;
		gc.reset();
		show_target = false;
		if (tex) SDL_DestroyTexture(tex);
		// ARGB8888 is the GPU's own order (BGRA in memory): no conversion on upload. The top byte
		// isn't alpha to us, so no blending.
		tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, shown_w(), shown_h());
		// Too big for this graphics card (some take 4096 or 8192 pixels at most): a lower render scale.
		while (!tex && cfg.scale > 1) {
			fprintf(stderr, "a %dx%d picture is too large here (%s): trying %dx\n", shown_w(), shown_h(), SDL_GetError(), cfg.scale - 1);
			cfg.scale--;
			m.set_render_scale(cfg.scale * aa_fit(cfg.scale, cfg.aa));
			tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, shown_w(), shown_h());
		}
		SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_NONE);
		std::vector<uint32_t> black(size_t(shown_w()) * shown_h(), 0);
		SDL_UpdateTexture(tex, nullptr, black.data(), shown_w() * 4);
		SDL_SetTextureScaleMode(tex, m.render_scale() > 1 ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST);
	};
	make_texture();
	// the picture's shape: the chosen one, or the window's (between 4:3 and 48:9)
	float shape_now = 4.0f / 3.0f;
	auto apply_aspect = [&] {
		float a = ASPECTS[aspect_i];
		if (a <= 0) {
			int w = 0, h = 0;
			SDL_GetWindowSizeInPixels(win, &w, &h);
			a = h > 0 ? std::clamp(float(w) / float(h), 4.0f / 3.0f, 48.0f / 9.0f) : 16.0f / 9.0f;
		}
		shape_now = a;
		// (a game's own widescreen mode: its 4:3 picture stretched, not widened)
		const float drawn = game_part.picture_stretched() ? 4.0f / 3.0f : a;
		if (std::fabs(drawn - m.aspect()) > 0.001f)
			m.set_aspect(drawn);
	};
	// 496x384 fills a 4:3 tube on the cabinet; widescreen widens the same picture
	auto present_shape = [&] {
		char title[96];
		if (link_player) snprintf(title, sizeof title, "%s  Cabinet %d  %dx  %s", host_window_title(), link_player, cfg.scale, ASPECT_NAMES[aspect_i]);
		else snprintf(title, sizeof title, "%s  %dx  %s", host_window_title(), cfg.scale, ASPECT_NAMES[aspect_i]);
		SDL_SetRenderLogicalPresentation(ren, int(std::lround(384 * shape_now)), 384, SDL_LOGICAL_PRESENTATION_LETTERBOX);
		SDL_SetWindowTitle(win, title);
	};
	// the saved shape from the start (else the picture fills the window, stretched, until F6)
	apply_aspect(); make_texture(); present_shape();
	// Screen filters: a picture of the monitor's glass multiplied over the game's, at the window's own
	// pixels (made again when the picture's size changes). Scanlines darkens between the arcade's 384
	// lines; CRT adds an aperture grille (red, green and blue stripes) and slightly darker corners.
	const char *FILTER_NAMES[] = { "Off", "Scanlines", "CRT" };
	SDL_Texture *glass = nullptr;
	int glass_w = 0, glass_h = 0, glass_kind = 0;
	// CRT colours, brightness and gamma (crt_colours.h): the game's picture drawn through them as it goes to the window
	crt::Colours crt_paint;
	screen_composite screen_picture;
	bool crt_on = false;   // (any of them set: the menu says when this renderer can't)
	auto draw_filter = [&] {
		SDL_FRect picture;
		if (!cfg.filter || !SDL_GetRenderLogicalPresentationRect(ren, &picture)) return;
		// The extra fullscreen row can put picture edges between pixels; keep the CRT grille one-to-one.
		const SDL_FRect r = screen_filter_rect(picture);
		const int w = int(r.w), h = int(r.h);
		if (w < 1 || h < 1) return;
		if (!glass || w != glass_w || h != glass_h || cfg.filter != glass_kind) {
			if (glass) SDL_DestroyTexture(glass);
			glass = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, w, h);
			if (!glass) return;
			glass_w = w; glass_h = h; glass_kind = cfg.filter;
			const bool crt = cfg.filter == 2;
			// the lines want a couple of pixels each to show: they fade in from 1.5 to 3 per line
			const float per_line = h / 384.0f;
			const float depth = (crt ? 0.45f : 0.6f) * std::clamp((per_line - 1.5f) / 1.5f, 0.0f, 1.0f);
			// The lines are a whole number of screen pixels apart: the picture's lines to the nearest,
			// so every line looks the same. Sampled at a fraction of a line apart (the Deck's 800-pixel
			// screen: 2.08 pixels a line), the pattern beat into uneven bands every dozen lines. At a
			// whole number of pixels a line this is the picture's own lines, as before; two pixels a
			// line: a bright row and a dark one.
			const int period = std::max(1, int(std::lround(per_line)));
			std::vector<float> row(h);
			for (int y = 0; y < h; y++) {
				const float f = period == 2 ? float(y % 2) * 0.5f : (float(y % period) + 0.5f) / float(period);
				row[y] = 1 - depth * (1 - std::sin(f * 3.14159265f));   // 1 mid-line, darker at its edges
			}
			auto glass_at = [&](int x, int y, float rgb[3]) {
				rgb[0] = rgb[1] = rgb[2] = row[y];
				if (!crt) return;
				for (int c = 0; c < 3; c++) if (c != x % 3) rgb[c] *= 0.78f;   // the grille: one colour per pixel column
				const float dx = (x + 0.5f) / w * 2 - 1, dy = (y + 0.5f) / h * 2 - 1;
				const float d = std::min(1.0f, (dx * dx + dy * dy) / 2);
				for (int c = 0; c < 3; c++) rgb[c] *= 1 - 0.22f * d * d;      // the corners
			};
			// Multiplying only darkens: drawn as twice the product instead (dst * glass * 2), the glass
			// also brightens the middle of each line, so the picture keeps about its brightness.
			const SDL_BlendMode times2 = SDL_ComposeCustomBlendMode(SDL_BLENDFACTOR_DST_COLOR, SDL_BLENDFACTOR_SRC_COLOR,
				SDL_BLENDOPERATION_ADD, SDL_BLENDFACTOR_ZERO, SDL_BLENDFACTOR_ONE, SDL_BLENDOPERATION_ADD);
			const bool doubled = SDL_SetTextureBlendMode(glass, times2);
			if (!doubled) SDL_SetTextureBlendMode(glass, SDL_BLENDMODE_MOD);   // a renderer without it: darker
			float gain = 1;
			if (doubled) {
				double sum = 0; int n = 0;
				for (int y = 0; y < h; y += 3)
					for (int x = 0; x < w; x += 7) { float v[3]; glass_at(x, y, v); sum += v[0] + v[1] + v[2]; n += 3; }
				gain = std::min(1.4f, float(n / sum));
			}
			const float scale = 255 * gain / (doubled ? 2 : 1);
			std::vector<uint32_t> px(size_t(w) * h);
			parallel_rows(h, [&](int y0, int y1) {   // on every core: a 4K window's is ~20 ms on one
				for (int y = y0; y < y1; y++)
					for (int x = 0; x < w; x++) {
						float v[3];
						glass_at(x, y, v);
						uint32_t c[3];
						for (int i = 0; i < 3; i++) c[i] = uint32_t(std::min(255.0f, v[i] * scale + 0.5f));
						px[size_t(y) * w + x] = 0xff000000u | c[0] << 16 | c[1] << 8 | c[2];
					}
			}, 4);
			SDL_UpdateTexture(glass, nullptr, px.data(), w * 4);
			SDL_SetTextureScaleMode(glass, SDL_SCALEMODE_NEAREST);
		}
		int lw = 0, lh = 0;
		SDL_RendererLogicalPresentation mode = SDL_LOGICAL_PRESENTATION_DISABLED;
		if (!SDL_GetRenderLogicalPresentation(ren, &lw, &lh, &mode) ||
			!SDL_SetRenderLogicalPresentation(ren, 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED)) {
			fprintf(stderr, "screen filter: window pixel coordinates: %s\n", SDL_GetError());
			return;
		}
		if (!SDL_RenderTexture(ren, glass, nullptr, &r))
			fprintf(stderr, "screen filter: draw: %s\n", SDL_GetError());
		if (!SDL_SetRenderLogicalPresentation(ren, lw, lh, mode))
			fprintf(stderr, "screen filter: restore logical presentation: %s\n", SDL_GetError());
	};

	SDL_AudioSpec spec{ SDL_AUDIO_S16, 2, m1audio::OUT_RATE };
	std::unique_ptr<SDL_AudioStream, decltype(&SDL_DestroyAudioStream)> audio(
		SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr), SDL_DestroyAudioStream);
	audio_recovery sound_recovery;
	if (audio) {
		SDL_SetAudioStreamGain(audio.get(), getenv("M1_HIDDEN") ? 0.0f : cfg.volume / 100.0f);   // tests: silent
		m.set_volumes(cfg.music / 100.0f, cfg.effects / 100.0f);
		SDL_ResumeAudioStreamDevice(audio.get());
	} else fprintf(stderr, "no audio: %s\n", SDL_GetError());
	const int frame_bytes = int(m1audio::OUT_RATE / FRAME_HZ) * 4;
	constexpr int QUEUED = 3;            // frames of sound kept queued: the slack for a slow or late screen

	SDL_Gamepad *pads[2] = { nullptr, nullptr };
	pad_state pstate[2];
	bool pads_swapped = link_player == 2; // second cabinet defaults to the second of two connected pads
#ifdef __ANDROID__
	SDL_JoystickID touch_pad_id = android_touch_update();
	bool touch_menu_open = false;
	bool touch_replay_open = false;
	std::optional<bool> touch_pc_mode;
#else
	constexpr SDL_JoystickID touch_pad_id = 0;
#endif
	auto guid_of = gamepad_guid;
	// each player's pad: the one chosen (by its GUID) if it is there, else the next free one
	// ("auto"), or none
	auto open_pads = [&] {
#ifdef __ANDROID__
		const bool changed = refresh_gamepads(pads, cfg.ctl, touch_pad_id ? false : pads_swapped, {touch_pad_id, 0});
#else
		const bool changed = refresh_gamepads(pads, cfg.ctl, pads_swapped);
#endif
		if (changed) pstate[0] = pstate[1] = pad_state{};
		return changed;
	};
	open_pads();
	uint64_t next_pad_scan = SDL_GetTicks() + 1000;

	bool running = true, paused = false, show_frame = true;
	// F9: timings in the title bar (and on stderr) every 120 frames; a frame has 17.4 ms
	struct phase_time {
		uint64_t total = 0, peak = 0;
		void add(uint64_t ns) { total += ns; peak = std::max(peak, ns); }
	};
	struct perf_stats {
		bool show = false;
		int frames = 0, starved = 0, held = 0, long_frame = 0, long_picture = 0, long_other = 0, ahead = 0, early = 0;
		uint64_t emu = 0, emu_max = 0, present = 0, work = 0, shown = 0, since = SDL_GetTicksNS();
		phase_time prep, scene, compose, prep_other, pre_present, render_present, game_wait;
		phase_time scene_3d, scene_screen_other, scene_outside_screen;
	};
#ifdef M1_ALWAYS_FRAME_TIMINGS
	constexpr bool force_frame_timings = true;
#else
	constexpr bool force_frame_timings = false;
#endif
	perf_stats perf{ force_frame_timings || cfg.timings || getenv("M1_PERF") != nullptr };
	if (force_frame_timings) fprintf(stderr, "frame timing diagnostics: always enabled in this build (phase breakdown)\n");
	// No load governor: the render scale, antialiasing and frame rate are the player's.
	uint64_t started_at = 0;              // (the first picture: the log's start)
	double picture_budget = 1;
	bool arcade_picture_pending = false;
	int64_t arcade_next_picture = 0;
	double test_load_ms = 0, test_load_s = 0;
	if (const char *tl = getenv("M1_TEST_LOAD")) sscanf(tl, "%lf:%lf", &test_load_ms, &test_load_s);
	// The render state in use, to the log: at the start and at each change.
	auto log_state = [&](const char *why) {
		int vsync = 0, pw = 0, ph = 0;
		SDL_GetRenderVSync(ren, &vsync);
		SDL_GetWindowSizeInPixels(win, &pw, &ph);
		float hz = 0;
		if (const SDL_DisplayMode *dm = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(win))) hz = dm->refresh_rate;
		const char *rn = SDL_GetRendererName(ren);
		const char *pictures = !m.smooth() || !game::get_video(host_game()).smooth_frames ?
			"whole-frame pictures" : "interpolated pictures";
#ifdef __ANDROID__
		if (!m.smooth())
			pictures = "arcade pictures (GPU parts when available)";
#endif
		fprintf(stderr, "render state (%s): %dx (drawn at %dx), antialiasing %s, %s, the 3D: %s, the 2D on the %s (%s), %d FPS, %s, vsync %d, screen %.2f Hz, window %d x %d\n",
				why, cfg.scale, m.render_scale(), cfg.aa == 0 ? "Low" : aa_now() > 1 ? (aa_now() == 2 ? "2x" : "3x") : "off",
				aspect_i ? ASPECT_NAMES[aspect_i] : "fit", renderer_name().c_str(), on_gpu() ? "GPU" : "CPU",
				rn ? rn : "?", cfg.fps, pictures, vsync, hz, pw, ph);
	};

	// ---- the menu (Esc, or View on a pad) ----
	game_menu menu;
	if (!menu.init(win, ren, find_assets(), game_part.replay_wheel_image(),
		bitmap_fonts ? game_part.menu_titles() : menu_title_images{}))
		fprintf(stderr, "menu: couldn't load assets/ui (the game runs without it)\n");
	menu.set_footer(host_display_app_name() + " " + M1_VERSION + (*M1_DATE ? std::string(" \u00b7 ") + M1_DATE : ""));
	// a new scale or shape reallocates the picture: draw it again at once when the game is stopped
	display_frame_trace display_trace;
	auto redraw_if_stopped = [&] {
		if (paused || menu.is_open()) {
			display_trace.log("stopped redraw begin", win);
			m.set_stopped(true); m.redraw(); m.set_stopped(false); still_dirty = true;
			display_trace.log("stopped redraw returned", win);
		}
	};
	// Reset (the menu, F3): the menu closes, a paused game unpauses, and the screen goes black at
	// once while the boot runs unseen (a few seconds on a slow machine), not the last picture held.
	bool shape_restart = false;   // a new picture shape the game reads at boot, chosen in the menu
	// --record-inputs: the replayed prefix plus every live frame, with the RAM hash after the last
	// one, so --replay-inputs on the file reproduces (and verifies) this exact moment
	auto save_recording = [&](const char *why) {
		if (!recording) return;
		record.expected_ram = input_replay::ram_hash(m);
		if (const auto error = input_replay::save(record_path, host_game(), record); !error.empty())
			fprintf(stderr, "input recording: %s\n", error.c_str());
		else
			fprintf(stderr, "input recording: %s: saved %zu frames (%zu live) to %s, RAM hash %016llx\n", why, record.frames.size(),
				record.frames.size() - replay.frames.size(), record_path.c_str(), (unsigned long long)record.expected_ram);
	};
	auto reset_game = [&](bool keep_settings = true, bool force_code = false) {
		if (recording) { save_recording("reset ends the recording"); recording = false; }
		// (after a replay's handoff a reset ends its reproduction: the game's settings, coins and play
		// style apply as in normal play. Saves stay isolated: replay_mode)
		game_ctx.replay = false;
		arcade_picture_pending = false;
		arcade_next_picture = 0;
		if (keep_settings) game_part.keep_arcade_settings();     // (Arcade: as the service menu may have left them)
		menu.close();
		paused = false;
		const bool code = game_part.before_restart() || force_code;
#ifdef M1_NATIVE
		if (code && !interp && !recompile()) {
			// (the old native code would run on the new patches: the interpreter from now on, as at a start)
			fprintf(stderr, "Couldn't recompile the game after its code patches: running it on the slower interpreter instead.\n");
			rec::detach(m.cpu());
			interp = true;
			m.run_cpu = nullptr;
		}
#else
		(void)code;
#endif
		SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
		SDL_RenderClear(ren);
		SDL_RenderPresent(ren);
		shape_restart = false;
		boot();
		if (game_part.booted()) boot();   // (the service menu may have changed a setting the game reads at boot)
		apply_aspect();
		make_texture();
		present_shape();
		show_frame = false;
	};
	auto save_settings = [&] { return replay_mode || cfg.save(settings_path, game_part); };
	auto set_scale = [&](int v) {
		// (a new picture size or antialiasing: the GPU's pictures checked against the CPU's again, as at the
		// start. Low's edge pass on the GPU, chosen after the start's checks, was never checked: on some
		// NVIDIA cards, Direct3D 12, it left the 3D frozen or gone (vf1-recomp #29); now that's caught and
		// the CPU draws instead)
		gpu_check_from = gpu_pictures;
		gpu_verified = 0;
		gpu_recheck = 0;
		cfg.scale = v; cfg_dirty = true;
		m.set_render_scale(v * aa_fit(v, cfg.aa));
		m.set_edge_aa(cfg.aa == 0);
		m.set_smooth(cfg.fps != 30);
		sync.reset();                          // a new picture size: show the next frame as it is
		auto_measure("a new scale or antialiasing");
		make_texture(); present_shape(); redraw_if_stopped();
		log_state("the player's scale or antialiasing");
	};
	auto player_scale_to = [&](int v) { set_scale(v); };
	auto set_shape = [&](int v) {
		aspect_i = cfg.aspect = v; cfg_dirty = true;
		sync.reset();
		// (the game's own widescreen setting: a restart, once the menu closes)
		shape_restart = game_part.set_picture_shape(ASPECTS[v]);
		if (shape_restart && !menu.is_open()) { reset_game(); return; }
		apply_aspect(); make_texture(); present_shape(); redraw_if_stopped();
	};
	auto set_fullscreen = [&](bool on) {
		display_trace.arm();
		log_display_state(on ? "enter fullscreen: request" : "leave fullscreen: request", win, ren);
		if (!fullscreen_state.set(win, on)) {
			fprintf(stderr, "display: fullscreen change failed: %s\n", SDL_GetError());
			fflush(stderr);
			return;
		}
		cfg.fullscreen = on; cfg_dirty = true;
		log_display_state("fullscreen change returned; syncing", win, ren);
		if (!SDL_SyncWindow(win))     // macOS animates into fullscreen: wait for it to finish
			fprintf(stderr, "display: SDL_SyncWindow failed: %s\n", SDL_GetError());
		log_display_state("SDL_SyncWindow returned", win, ren);
	};
	auto on_off = [](bool b) { return std::string(b ? "On" : "Off"); };
	auto wrap = [](int v, int n) { return (v % n + n) % n; };
	auto back_item = [&] { return menu_item{ "Back", "Back to the previous page.", {}, {}, [&] { menu.pop(); } }; };
	game_ctx.push_page = [&](menu_page p) { menu.push(std::move(p)); };
	game_ctx.back_item = back_item;
	game_ctx.service_menu = [&] { menu.close(); paused = false; g_service.test_pending = true; };
	game_ctx.replace_page = [&](menu_page p, int selected) { menu.replace(std::move(p), selected); };
	game_ctx.capture = [&](const std::string &hint, std::function<bool(const SDL_Event &)> input, std::function<void()> cancel) {
		menu.capture(hint, std::move(input), std::move(cancel));
	};
	game_ctx.refresh_menu = [&] { menu.refresh(); };
	bool race_replay_active = false, menu_plays_attract = false;
	size_t race_replay_audio_cursor = 0;
	int race_replay_audio_direction = 1;
	bool race_replay_audio_eligible = false;
	auto free_camera_machine = [&]() -> model1& {
		return race_replay_active && race_replay_machine ? *race_replay_machine : m;
	};
	auto notify_free_camera = [&](bool enabled) {
		menu.toast(enabled ? "Free camera on (WASD, Q/E, arrow keys; R resets)" : "Free camera off");
	};
	auto display_page = [&] {
		display_menu_actions actions;
		actions.push_page = [&](menu_page p) { menu.push(std::move(p)); };
		actions.back_item = back_item;
		actions.picture_shape_help = game_part.picture_shape_help();
		actions.render_scale = [&] { return std::to_string(cfg.scale) + "x"; };
		actions.change_render_scale = [&](int d) { player_scale_to(std::clamp(cfg.scale + d, 1, 6)); };
		actions.antialiasing = [&] {
			return cfg.aa == 0 ? std::string("Low") :
				aa_now() <= 1 ? std::string("Off") : std::to_string(aa_now()) + "x";
		};
		actions.change_antialiasing = [&](int d) {
			static const int order[] = {1, 0, 2, 3};
			int i = 0;
			while (i < 3 && order[i] != cfg.aa) i++;
			cfg.aa = order[std::clamp(i + d, 0, 3)];
			set_scale(cfg.scale);
		};
		actions.renderer = [&] { return renderer_name(); };
		actions.change_renderer = [&](int d) {
			SDL_RemovePath((dir + "/gpu-start.crashed").c_str());
			const bool was_crashed = g3_crashed;
			g3_crashed = false;
			menu.toast("");
			if (!g3 && g3_next_start) {
				if (!was_crashed) { cfg.renderer3d = wrap(cfg.renderer3d + d, 3); cfg_dirty = true; }
				return;
			}
			if (!g3) { cfg.renderer3d = wrap(cfg.renderer3d + d, 3); cfg_dirty = true; g3_next_start = true; return; }
			cfg.renderer3d = wrap(cfg.renderer3d + d, 3); cfg_dirty = true;
			auto_measure("chosen");
			redraw_if_stopped();
			log_state("the player's 3D renderer");
		};
#ifdef _WIN32
		actions.has_graphics_driver = true;
		actions.graphics_driver = [&] { return std::string(cfg.graphics ? "Direct3D 12" : "Auto (Vulkan first)"); };
		actions.change_graphics_driver = [&](int) {
			cfg.graphics = !cfg.graphics;
			cfg_dirty = true;
			SDL_RemovePath((dir + "/gpu-start.crashed").c_str());
			g3_crashed = false;
			menu.toast("");
		};
#endif
		actions.picture_shape = [&] { return std::string(aspect_i ? ASPECT_NAMES[aspect_i] : "Fit the window"); };
		actions.change_picture_shape = [&](int d) { set_shape(wrap(aspect_i + d, N_ASPECTS)); };
		actions.frame_rate = [&] { return std::to_string(cfg.fps) + (cfg.fps == 30 ? " FPS (Arcade)" : " FPS"); };
		actions.change_frame_rate = [&](int d) {
			constexpr int rates[] = {30, 60, 120};
			const int index = cfg.fps == 30 ? 0 : cfg.fps == 60 ? 1 : 2;
			cfg.fps = rates[wrap(index + d, 3)];
			cfg_dirty = true;
			picture_budget = 1;
			arcade_picture_pending = false;
			arcade_next_picture = 0;
			m.set_smooth(cfg.fps != 30);
			sync.reset();
			redraw_if_stopped();
			log_state("the player's frame rate");
		};
		actions.fullscreen = [&] { return on_off(fullscreen_state.active(win)); };
		actions.change_fullscreen = [&](int) { set_fullscreen(!fullscreen_state.active(win)); };
		actions.background_filter = [&] { return std::string(cfg.smooth_bg ? "Smooth" : "Off"); };
		actions.change_background_filter = [&](int) {
			cfg.smooth_bg = !cfg.smooth_bg;
			cfg_dirty = true;
			m.set_sky_filter(cfg.smooth_bg);
			redraw_if_stopped();
		};
		actions.screen_filter = [&] { return std::string(FILTER_NAMES[cfg.filter]); };
		actions.change_screen_filter = [&](int d) { cfg.filter = wrap(cfg.filter + d, 3); cfg_dirty = true; };
		actions.crt_colours = [&] {
			return std::string(crt::PRESETS[cfg.crt_colours].name) +
				(crt_on && crt_paint.failed() ? " (not with this renderer)" : "");
		};
		actions.change_crt_colours = [&](int d) { cfg.crt_colours = wrap(cfg.crt_colours + d, crt::N_PRESETS); cfg_dirty = true; };
		actions.brightness = [&] {
			return std::to_string(cfg.brightness) + "%" + (crt_on && crt_paint.failed() ? " (not with this renderer)" : "");
		};
		actions.change_brightness = [&](int d) { cfg.brightness = std::clamp(cfg.brightness + 5 * d, crt::BRIGHT_MIN, crt::BRIGHT_MAX); cfg_dirty = true; };
		actions.gamma = [&] {
			return std::to_string(cfg.gamma) + "%" + (crt_on && crt_paint.failed() ? " (not with this renderer)" : "");
		};
		actions.change_gamma = [&](int d) { cfg.gamma = std::clamp(cfg.gamma + 5 * d, crt::GAMMA_MIN, crt::GAMMA_MAX); cfg_dirty = true; };
		actions.show_fps = [&] { return on_off(cfg.show_fps); };
		actions.change_show_fps = [&](int) {
			cfg.show_fps = !cfg.show_fps;
			cfg_dirty = true;
			if (!cfg.show_fps) menu.set_fps("");
		};
		actions.free_camera = [&] { return on_off(free_camera_machine().free_cam()); };
		actions.change_free_camera = [&](int) {
			auto &camera = free_camera_machine();
			camera.set_free_cam(!camera.free_cam());
			camera.set_stopped(true);
			camera.redraw();
			camera.set_stopped(false);
			if (race_replay_active) show_frame = true;
			else still_dirty = true;
			notify_free_camera(camera.free_cam());
			menu.refresh();
		};
		actions.has_background_filter = has_background_filter;
		actions.has_show_fps = true;
		actions.has_free_camera = free_cam_supported;
		actions.picture_items = game_part.display_picture_menu_items();
		actions.quality_items = game_part.display_quality_menu_items();
		return make_display_menu(std::move(actions));
	};
	auto sound_page = [&] {
		menu_page p{ "Sound", "", {} };
		p.items.push_back({ "Volume", "The overall volume.",
			[&] { return std::to_string(cfg.volume) + "%"; },
			[&](int d) {
				cfg.volume = std::clamp(cfg.volume + 10 * d, 0, 100); cfg_dirty = true;
				if (audio && !getenv("M1_HIDDEN")) SDL_SetAudioStreamGain(audio.get(), cfg.volume / 100.0f);
			} });
		p.items.push_back({ "Music", "The music's volume, within the overall volume.",
			[&] { return std::to_string(cfg.music) + "%"; },
			[&](int d) {
				cfg.music = std::clamp(cfg.music + 10 * d, 0, 100); cfg_dirty = true;
				m.set_volumes(cfg.music / 100.0f, cfg.effects / 100.0f);
			} });
		p.items.push_back({ "Effects and voices", "Hits, voices and the announcer, within the overall volume.",
			[&] { return std::to_string(cfg.effects) + "%"; },
			[&](int d) {
				cfg.effects = std::clamp(cfg.effects + 10 * d, 0, 100); cfg_dirty = true;
				m.set_volumes(cfg.music / 100.0f, cfg.effects / 100.0f);
			} });
		for (menu_item &i : game_part.sound_menu_items()) p.items.push_back(std::move(i));
		p.items.push_back(back_item());
		return p;
	};
	auto game_page = [&] {
		menu_page p{ "Game", "", {} };
		if (game_part.has_play_style()) p.items.push_back({ "Play style",
			"PC skips the boot screen and is always free play. Arcade has the boot screen, coins and credits, like the real cabinet: Start needs a credit, and Coin adds one (set it in Controls: a key, or a pad button such as View; its coin settings are kept for it). Changing it restarts the game.",
			[&] { return std::string(cfg.arcade ? "Arcade" : "PC"); },
			[&](int) {
				game_part.keep_arcade_settings();
				cfg.arcade = !cfg.arcade; g_pc_mode = !cfg.arcade; cfg_dirty = true;
				game_part.play_style_changed();
				reset_game(false);   // (kept above, in the style it was)
			} });
		for (menu_item &i : game_part.game_menu_items()) p.items.push_back(std::move(i));
		if (game_part.has_reset_game_menu())
			p.items.push_back({ "Reset game",
				"Restarts the game, like switching the arcade off and on. Rankings and settings are kept. (F3)",
				{}, {}, [&] { reset_game(); } });
		p.items.push_back(back_item());
		return p;
	};
	// ---- controls: per player, keys and pad buttons, and which pad ----
	auto key_name = [](SDL_Scancode k) { return std::string(k ? SDL_GetScancodeName(k) : "-"); };
	auto pad_name = [&](int p) {
		const std::string &c = cfg.ctl[p].pad_choice;
		const char *nm = pads[p] ? SDL_GetGamepadName(pads[p]) : nullptr;
		std::string now = pads[p] ? (nm && *nm ? nm : "Gamepad") : "";
		if (c == "none") return std::string("None");
		if (c == "auto") return now.empty() ? std::string("Any pad (none connected)") : "Any pad: " + now;
		return now.empty() ? std::string("Chosen pad (not connected)") : now;
	};
	// the pad choices: any free pad, each connected pad, none
	auto cycle_pad = [&](int p, int d) {
		std::vector<std::string> opts = { "auto" };
		int n = 0;
		SDL_JoystickID *ids = SDL_GetGamepads(&n);
		for (int i = 0; i < n; i++) opts.push_back(guid_of(ids[i]));
		SDL_free(ids);
		opts.push_back("none");
		auto it = std::find(opts.begin(), opts.end(), cfg.ctl[p].pad_choice);
		int i = it == opts.end() ? 0 : int(it - opts.begin());
		cfg.ctl[p].pad_choice = opts[wrap(i + d, int(opts.size()))];
		// a pad chosen by one player is no longer the other's
		if (cfg.ctl[p].pad_choice != "auto" && cfg.ctl[p].pad_choice != "none" && cfg.ctl[1 - p].pad_choice == cfg.ctl[p].pad_choice)
			cfg.ctl[1 - p].pad_choice = "auto";
		cfg_dirty = true;
		open_pads();
	};
	auto keys_page = [&](int p) {
		menu_page pg{ p ? "Player 2 keyboard" : "Player 1 keyboard", "", {} };
		for (int a = 0; a < C_COUNT; a++) {
			if (!controls.visible(a, p)) continue;
			pg.items.push_back({ controls.label(a), std::string(a == C_COIN ? "A coin for this player in Arcade mode (a cabinet's coin slot). "
													: a == C_MENU ? "Opens this menu (as Esc always does): for a cabinet's button. " : "") +
					"Select, then press the key to use. Delete clears it.",
				[&, p, a] { return key_name(cfg.ctl[p].key[a]); }, {},
				[&, p, a] {
					menu.capture(std::string("Press a key for ") + controls.label(a) + (p ? " (player 2)" : " (player 1)") +
								 ". Backspace or Delete clears it, Esc keeps it.",
						[&, p, a](const SDL_Event &e) {
							if (e.type != SDL_EVENT_KEY_DOWN) return false;
							const SDL_Scancode k = e.key.scancode == SDL_SCANCODE_BACKSPACE || e.key.scancode == SDL_SCANCODE_DELETE ? SDL_SCANCODE_UNKNOWN : e.key.scancode;
							// the game's own keys (pause, reset, the menu's shortcuts, the cabinet's coin and
							// test buttons) stay theirs: wait for another key
							static const SDL_Scancode RESERVED[] = { SDL_SCANCODE_P, SDL_SCANCODE_TAB, SDL_SCANCODE_F3, SDL_SCANCODE_F4,
								SDL_SCANCODE_F5, SDL_SCANCODE_F6, SDL_SCANCODE_F9, SDL_SCANCODE_F11,
								SDL_SCANCODE_F12, SDL_SCANCODE_SPACE };
							for (SDL_Scancode r : RESERVED) if (k == r) return false;
							for (const auto &sk : SYS_KEYS) if (k == sk.key) return false;
							// a key does one thing: take it off whatever had it
							if (k) for (auto &c : cfg.ctl) for (auto &x : c.key) if (x == k) x = SDL_SCANCODE_UNKNOWN;
							cfg.ctl[p].key[a] = k;
							cfg_dirty = true;
							return true;
						});
				}, false, [&, p, a] { cfg.ctl[p].key[a] = SDL_SCANCODE_UNKNOWN; cfg_dirty = true; } });
		}
		pg.items.push_back(back_item());
		return pg;
	};
	auto pad_buttons_page = [&](int p) {
		menu_page pg{ p ? "Player 2 pad buttons" : "Player 1 pad buttons", "", {} };
		for (int a : controls.pad_actions) {
			if (!controls.visible(a, p)) continue;
			pg.items.push_back({ controls.label(a), std::string(a == C_COIN ? "A coin for this player in Arcade mode (a cabinet's coin slot). "
												   : a == C_MENU ? "Opens this menu. L3 + R3 and the touchpad click (when it isn't set to something else) always do too, and Esc on a keyboard. " : "") +
												   "Select, then press the button (or trigger) to use. Y (or Delete) clears it." +
												   controls.pad_page_help,
				[&, p, a] { return player_controls::pad_label(cfg.ctl[p].pad[a]); }, {},
				[&, p, a] {
					menu.capture(std::string("Press a pad button for ") + controls.label(a) + (p ? " (player 2)" : " (player 1)") +
								 (a >= C_COIN ? ". Esc keeps it; Delete clears it." : ". View or Esc keeps it; Delete clears it."),
						[&, p, a](const SDL_Event &e) {
							int code = PAD_NONE;
							if (e.type == SDL_EVENT_KEY_DOWN) {
								if (e.key.scancode != SDL_SCANCODE_DELETE && e.key.scancode != SDL_SCANCODE_BACKSPACE) return false;
								cfg.ctl[p].pad[a] = PAD_NONE;
								cfg_dirty = true;
								return true;
							}
							if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
								// View: keep it (View is for the menu's hotkeys, not moves), unless it's for Coin or Menu
								if (e.gbutton.button == SDL_GAMEPAD_BUTTON_BACK && a < C_COIN) return true;
								code = e.gbutton.button;
							} else if (e.type == SDL_EVENT_GAMEPAD_AXIS_MOTION && e.gaxis.value > 16000 &&
									   (e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER || e.gaxis.axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER))
								code = e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER ? PAD_LT : PAD_RT;
							else return false;
							for (int b : controls.pad_actions)
								if (cfg.ctl[p].pad[b] == code) cfg.ctl[p].pad[b] = PAD_NONE;
							cfg.ctl[p].pad[a] = code;
							cfg_dirty = true;
							return true;
						});
				}, false, [&, p, a] { cfg.ctl[p].pad[a] = PAD_NONE; cfg_dirty = true; } });
		}
		pg.items.push_back(back_item());
		return pg;
	};
	auto analog_axes_page = [&](int p) {
		const auto &profile = game::get_io_profile(m.title());
		menu_page pg{ p ? "Player 2 analog axes" : "Player 1 analog axes", "", {} };
		if (controls.steering_curve)
			pg.items.push_back({ "Steering curve",
				"Arcade keeps the original response. Standard (default) softens small stick movements, ramps keyboard/D-pad steering up and back to center, and progressively limits steering range and sudden changes as speed rises. Pedals and course/initials selection are unchanged.",
				[&, p] { return cfg.ctl[p].standard_steering ? "Standard" : "Arcade"; },
				[&, p](int d) {
					if (d % 2) cfg.ctl[p].standard_steering = !cfg.ctl[p].standard_steering;
					cfg_dirty = true;
				} });
		for (size_t channel = 0; channel < profile.analog_controls.size(); channel++) {
			if (profile.analog_controls[channel].empty() || profile.analog_player[channel] != p) continue;
			pg.items.push_back({ std::string(profile.analog_controls[channel]),
				controls.analog_help,
				[&, p, channel] { return player_controls::axis_label(cfg.ctl[p].analog_axis[channel]); }, {},
				[&, p, channel] {
					menu.capture("Move the desired stick axis or squeeze a trigger. Esc keeps the current binding.",
						[&, p, channel](const SDL_Event &e) {
							if (e.type == SDL_EVENT_KEY_DOWN) {
								if (e.key.scancode != SDL_SCANCODE_DELETE && e.key.scancode != SDL_SCANCODE_BACKSPACE) return false;
								cfg.ctl[p].analog_axis[channel] = game::host_axis::none;
								cfg_dirty = true;
								return true;
							}
							if (e.type != SDL_EVENT_GAMEPAD_AXIS_MOTION) return false;
							const game::host_axis axis = player_controls::axis_from_event(
								static_cast<SDL_GamepadAxis>(e.gaxis.axis));
							if (axis == game::host_axis::none) return false;
							const bool trigger = axis == game::host_axis::left_trigger || axis == game::host_axis::right_trigger;
							if (trigger ? e.gaxis.value < 16000 : std::abs(int(e.gaxis.value)) < 16000) return false;
							// an axis drives one of this player's channels (each player has their own pad)
							auto &own = cfg.ctl[p];
							for (size_t other = 0; other < own.analog_axis.size(); other++)
								if (other != channel && profile.analog_player[other] == p && own.analog_axis[other] == axis)
									own.analog_axis[other] = game::host_axis::none;
							cfg.ctl[p].analog_axis[channel] = axis;
							cfg_dirty = true;
							return true;
						});
				}, false, [&, p, channel] { cfg.ctl[p].analog_axis[channel] = game::host_axis::none; cfg_dirty = true; } });
		}
		pg.items.push_back(back_item());
		return pg;
	};
	auto player_page = [&](int p) {
		menu_page pg{ p ? "Player 2" : "Player 1", "", {} };
		pg.items.push_back({ "Pad", "Which controller this player uses: any free one, a particular one, or none.",
							 [&, p] { return pad_name(p); }, [&, p](int d) { cycle_pad(p, d); } });
		pg.items.push_back({ "Keyboard", "Change this player's keys.", {}, {}, [&, p] { menu.push(keys_page(p)); } });
		pg.items.push_back({ "Pad buttons", controls.pad_buttons_help,
							 {}, {}, [&, p] { menu.push(pad_buttons_page(p)); } });
		const auto &io_profile = game::get_io_profile(m.title());
		bool has_analog = false;
		for (size_t channel = 0; channel < io_profile.analog_controls.size(); channel++)
			has_analog |= !io_profile.analog_controls[channel].empty() && io_profile.analog_player[channel] == p;
		if (has_analog)
			pg.items.push_back({ "Analog axes", "Pad axes for this player's analog controls.", {}, {},
								 [&, p] { menu.push(analog_axes_page(p)); } });
		pg.items.push_back({ "Reset to defaults", "Put this player's keys and buttons back as they were.", {}, {},
							 [&, p] {
								 cfg.ctl[p] = player_controls::defaults(p, controls);
								 // the default keys may be the other player's now: take them off there
								 for (auto k : cfg.ctl[p].key)
									 if (k) for (auto &x : cfg.ctl[1 - p].key) if (x == k) x = SDL_SCANCODE_UNKNOWN;
								 cfg_dirty = true;
								 open_pads();
							 } });
		pg.items.push_back(back_item());
		return pg;
	};
	auto controls_page = [&] {
		menu_page pg{ "Controls", "", {} };
		pg.items.push_back({ "Player 1", "Player 1's controller, keys and buttons.", [&] { return pad_name(0); }, {},
							 [&] { menu.push(player_page(0)); } });
		if (controls.show_player_2) {
			pg.items.push_back({ "Player 2", "Player 2's controller, keys and buttons.", [&] { return pad_name(1); }, {},
							 [&] { menu.push(player_page(1)); } });
			pg.items.push_back({ "Swap pads", "Player 1 and player 2 swap controllers.", {}, {},
							 [&] {
								 auto choice = [&](int p) { return pads[p] ? guid_of(SDL_GetGamepadID(pads[p])) : std::string("none"); };
								 std::string a = choice(0), b = choice(1);
								 if (a == b) {          // alike (same model, Steam Input): swap who holds which
									 pads_swapped = !pads_swapped;
									 std::swap(pads[0], pads[1]);
									 return;
								 }
								 cfg.ctl[0].pad_choice = b;
								 cfg.ctl[1].pad_choice = a;
								 cfg_dirty = true;
								 open_pads();
							 } });
		}
		pg.items.push_back(back_item());
		return pg;
	};
	bool resume_requested = false;
	bool prepare_pause_replay = false;
	bool watch_replay_requested = false;
	std::shared_ptr<const race_replay::race_recording> saved_replay_requested;
	race_replay_file::background_save replay_save;
	race_replay_file::background_load replay_load;
	std::shared_ptr<saved_replays_menu> replays;
	bool quit_race_requested = false;
	bool restart_race_requested = false;
	auto restart_race_item = [&] {
		return menu_item{ "Restart race", "Restart the solo race from the countdown.", {}, {}, [&] {
			restart_race_requested = true;
			menu.close();
		} };
	};
	auto solo_race_replay = [&] {
		return race_replay_active && !link_player && race_session->instant() && game_part.in_active_race();
	};
	auto main_page = [&] {
		menu_page p{ "", "", {} };
		if (race_replay_active) {
			const bool solo_replay = solo_race_replay();
			if (!solo_replay)
				p.items.push_back({ "Back to replay", "Close the menu and return to replay.", {}, {}, [&] { menu.close(); } });
			p.items.push_back({ solo_replay ? "Resume race" : "Exit replay", "Exit replay and return to the live game.", {}, {}, [&] {
				resume_requested = true;
				menu.close();
			} });
			if (solo_replay)
				p.items.push_back({ "Back to replay", "Close the menu and return to replay.", {}, {}, [&] { menu.close(); } });
			if (race_session->player())
				p.items.push_back(replay_info_item(menu, *race_session->player()));
			if (!solo_replay) p.items.push_back(quit_item([&] { running = false; }));
			return p;
		}
		const bool racing = game_part.in_active_race();
		const bool solo_race = racing && game_ctx.race_replay_enabled && !link_player;
		if (!menu_plays_attract)
			p.items.push_back({ solo_race ? "Resume race" : "Resume", "Back to the live game.", {}, {}, [&] {
				resume_requested = game_ctx.race_replay_enabled && !link_player;
				menu.close();
			} });
		if (solo_race && !m.free_cam() && game_part.replay()->instant_replay_available() && race_replay_available(game_part))
			p.items.push_back({ "Replay", "Watch the recorded race so far.", {}, {}, [&] {
				prepare_pause_replay = true;
				menu.close();
			} });
		if (racing) {
			p.items.push_back({ "Settings", "Display, sound and controls.", {}, {}, [&] {
				menu_page settings{ "Settings", "", {} };
				settings.items.push_back({ "Display", "Picture, quality, screen filter and colours.",
					{}, {}, [&] { menu.push(display_page()); } });
				settings.items.push_back({ "Sound", "The overall, music and effects volumes.", {}, {},
					[&] { menu.push(sound_page()); } });
				settings.items.push_back({ "Controls", "Each player's controller, keys and buttons.", {}, {},
					[&] { menu.push(controls_page()); } });
				settings.items.push_back(back_item());
				menu.push(std::move(settings));
			} });
			if (solo_race && game_part.supports_quick_restart_race())
				p.items.push_back(restart_race_item());
			p.items.push_back({ "Quit race", "End the race and return to attract mode.", {}, {}, [&] {
				quit_race_requested = true;
				menu.close();
			} });
			return p;
		}
		p.items.push_back({ "Display", "Picture, quality, screen filter and colours.",
							{}, {}, [&] { menu.push(display_page()); } });
		p.items.push_back({ "Sound", "The overall, music and effects volumes.", {}, {}, [&] { menu.push(sound_page()); } });
		p.items.push_back({ "Game", !game_part.has_reset_game_menu() ? "Game settings." :
							game_part.has_play_style() ? "Play style and reset." : "Reset the game.",
							{}, {}, [&] { menu.push(game_page()); } });
		if (m.title().name == "vr")
			p.items.push_back({ "Replays", "Browse saved Virtua Racing races and their results.", {}, {},
				[&] {
					const auto directory = std::filesystem::path(game_ctx.data_dir) / "replays";
					std::function<std::optional<menu_item>()> save;
					if (!game_part.in_active_race() && completed_race_replay_available(game_part)) {
						const auto recording = game_part.replay()->race_recording(true);
						if (recording && recording->metadata)
							save = [&, recording, directory] {
								return replay_save_item(menu, m, replay_save, recording, directory);
							};
					}
					if (!replays) replays = std::make_shared<saved_replays_menu>(menu, directory,
						[&](const std::filesystem::path &path) {
							if (!game_ctx.race_replay_enabled || link_player) {
								show_replay_result(menu, "Saved replay playback requires solo Virtua Racing.");
								return;
							}
							if (const auto error = replay_load.start(m, path); !error.empty()) {
								show_replay_result(menu, "Could not load replay: " + error);
								return;
							}
							menu.push(replay_result_page(menu, "Loading replay in the background.", "Loading replay"));
						},
						[&] {
							return !race_replay_active && !game_part.in_active_race() &&
								completed_race_replay_available(game_part);
						},
						[&] { watch_replay_requested = true; menu.close(); });
					replays->refresh(std::move(save));
					menu.push(replays->page());
				} });
		for (menu_item &i : game_part.menu_items()) p.items.push_back(std::move(i));   // (the game's own pages)
		p.items.push_back({ "Controls", "Each player's controller, keys and buttons.", {}, {}, [&] { menu.push(controls_page()); } });
		for (menu_item &i : game_part.menu_items_after_controls()) p.items.push_back(std::move(i));
		p.items.push_back(quit_item([&] { running = false; }));
		return p;
	};
	auto open_menu = [&](bool pause_into_replay = true) {
		if (menu.ready() && !menu.is_open()) {
			prepare_pause_replay = pause_into_replay && game_ctx.race_replay_enabled && !link_player && !m.free_cam() &&
				race_replay_available(game_part);
			if (prepare_pause_replay && !race_replay_active) return;
			menu_plays_attract = !paused && !race_replay_active &&
				(!link_player || host_game().name == "vr") && game_part.in_attract_mode();
			menu.open(main_page(), !menu_plays_attract);
		}
	};
	// The game's clock: game frames due since it started, paced by the wall clock at the arcade's
	// rate, trimmed by up to 1% to keep the sound queue at QUEUED frames. A frame runs when the
	// clock passes it, and smooth motion's picture is for the clock's moment: its fraction is how
	// far into the next frame it is, so the pictures are evenly spaced in the game's time. (The
	// sound queue alone can't say: the device takes it in chunks of a frame or more.)
	double frame_clock = 0, queue_avg = QUEUED * frame_bytes;
	int64_t game_run = 0;                    // frames run by the loop
	uint64_t clock_t = SDL_GetTicksNS();
	// A picture each refresh with smooth motion (from VF3, 73c4b27 and 90d61ae): the clock moves the
	// refreshes each pass took, pulled a tenth of the way to the real clock (more than 2 refreshes off,
	// a real hitch: taken whole). By the real clock each picture showed the game where it was when its
	// pass began, early or late in the refresh as the last pass's work took (the frame run during the
	// present's wait, a picture's drawing), and shown a refresh apart the motion wobbled. Only while the
	// passes keep to the screen's refreshes, a whole number of them apart on average: not with vsync
	// off or not honoured, nor a minimised or covered window; never back. M1_NO_EVEN_PACE=1: as before.
	double even_real = 0, even_shown = 0, pass_avg = 0, dt_avg = 1.0 / 120;
	double sound_lead = 0;                   // frames the sound's running dry has run ahead of the clock
	auto restart_clock = [&] {
		clock_t = SDL_GetTicksNS();
		frame_clock = double(game_run);
		even_real = even_shown = pass_avg = 0;
		dt_avg = 1.0 / 120;
		sound_lead = 0;
	};
	auto resume_clock = [&](bool recover_sound = false) {
		restart_clock();
		picture_budget = 1;
		queue_avg = QUEUED * frame_bytes;
		if (recover_sound) sound_recovery.update(audio, spec, getenv("M1_HIDDEN") ? 0 : cfg.volume / 100.0f,
			!menu.is_open(), SDL_GetTicks(), true, menu.is_open());
		if (audio && !SDL_ClearAudioStream(audio.get()))
			fprintf(stderr, "sound: cannot clear queued audio after resume: %s\n", SDL_GetError());
	};
	int shot = 0;
	// testing: M1_QUIT_AFTER=n runs n frames, saves build/host_last.png (the game's frame) and
	// build/host_window.png (the window, menu and all) and quits; M1_MENU_KEYS="esc,down,enter"
	// presses those keys 6 frames apart from frame 30
	const int quit_after = getenv("M1_QUIT_AFTER") ? atoi(getenv("M1_QUIT_AFTER")) : -1;
	int64_t frames_run = 0;            // passes of the loop (test hooks)
	int64_t free_cam_paused_ticks = 0;
	freecam::path free_cam_path;
	const bool free_cam_path_enabled = getenv("M1_TEST_FREECAM_PATH") != nullptr;
	if (free_cam_path_enabled && !free_cam_supported) {
		fprintf(stderr, "free-camera paths are supported only in Virtua Racing, Star Wars Arcade, and Wing War\n");
		return 1;
	}
	if (const char *file = getenv("M1_TEST_FREECAM_PATH")) {
		std::ifstream input(file);
		if (!input || !free_cam_path.load(input)) {
			fprintf(stderr, "free-camera path: %s\n", input ? free_cam_path.last_error().c_str() : "can't open path file");
			return 1;
		}
	}
	const char *record_dir_env = getenv("M1_RECORD");
	const bool record_requested = record_dir_env != nullptr;
	const std::string record_dir = record_dir_env ? record_dir_env : "";
	if (record_requested && !free_cam_supported) {
		fprintf(stderr, "recording is supported only in Virtua Racing, Star Wars Arcade, and Wing War\n");
		return 1;
	}
	int64_t record_from = 0, record_to = INT64_MAX;
	auto read_record_frame = [&](const char *name, int64_t &value) {
		const char *text = getenv(name);
		if (!text) return true;
		char *end = nullptr;
		errno = 0;
		const long long parsed = strtoll(text, &end, 10);
		if (errno || end == text || *end || parsed < 0) {
			fprintf(stderr, "record: invalid %s value '%s'\n", name, text);
			return false;
		}
		value = parsed;
		return true;
	};
	if (record_requested && (record_dir.empty() ||
		!read_record_frame("M1_RECORD_FROM", record_from) ||
		!read_record_frame("M1_RECORD_TO", record_to) || record_to < record_from)) {
		fprintf(stderr, "record: expected M1_RECORD=directory and a nonnegative frame range with TO >= FROM\n");
		return 1;
	}
	int record_fps = 60;
	if (const char *text = getenv("M1_RECORD_HZ")) {
		char *end = nullptr;
		errno = 0;
		const long parsed = strtol(text, &end, 10);
		if (errno || end == text || *end) {
			fprintf(stderr, "record: invalid M1_RECORD_HZ value '%s'\n", text);
			return 1;
		}
		record_fps = int(std::clamp(parsed, 1l, 240l));
	}
	frame_recorder recorder;
	bool record_started = false, record_failed = false;
	int64_t record_game_start = 0;
	uint64_t recorded_frames = 0, recorded_stopped_frames = 0, recorded_silent_samples = 0;
	double record_pause_fraction = 0;
	const bool hidden = getenv("M1_HIDDEN") != nullptr;
	std::vector<std::string> test_keys;
	if (const char *k = getenv("M1_MENU_KEYS"))
		for (std::string t, all = std::string(k) + ","; !all.empty(); all.erase(0, all.find(',') + 1))
			if (!(t = all.substr(0, all.find(','))).empty()) test_keys.push_back(t);
	// testing: M1_TRACE=file writes a line a pass (a refresh of the screen): when it started, the game
	// frames run and their time, what was shown (N a new smooth picture, W one drawn whole, C a cut's
	// hold keeping the last, H a scene change held, S none due, X stopped, F a frame shown without
	// smooth motion) and its moment, the times to draw, put together on the GPU, upload and present,
	// and the one-off work in it (tile maps decoded whole, layers drawn, stage skies built and scaled,
	// backdrops padded, GPU textures made, pixels uploaded)
	static FILE *trace = getenv("M1_TRACE") ? fopen(getenv("M1_TRACE"), "w") : nullptr;
	struct trace_pass { char kind = 'S'; int due = 0; double now = -1; uint64_t emu = 0, draw = 0, compose = 0, upload = 0, present = 0; } tp;
	const uint64_t trace_t0 = SDL_GetTicksNS();
	if (trace) fprintf(trace, "# pass t_ms due frame emu draw compose upload present kind now hold tiles_full tiles_ms layers layers_ms sky_build sky_build_ms sky_scale sky_scale_ms padded tex_made up_kpx stopped hp1 hp2 replay live r1 r2 quads mode alpha list0 list1 px py pz edge_ms queued_ms\n");
	// The game on a thread of its own while the screen waits (from VF3, 7647ac6): a frame that will be
	// due by the next refresh is run during the present's wait for vsync, its inputs read as it starts;
	// what follows it (the hold, its sound) as the present returns. Only with smooth motion, whose
	// pictures are drawn when shown, on this thread: the frame draws nothing. M1_NO_GAME_THREAD=1: off.
	struct game_thread {
		std::mutex mu;
		std::condition_variable cv;
		std::function<void()> job;
		bool busy = false, quit = false;
		std::thread th;
		void start(std::function<void()> f) { { std::lock_guard<std::mutex> l(mu); job = std::move(f); busy = true; } cv.notify_all(); }
		void wait() { std::unique_lock<std::mutex> l(mu); cv.wait(l, [&] { return !busy; }); }
		explicit game_thread([[maybe_unused]] bool worker_4_7 = false) : th([this, worker_4_7] {
#ifdef __APPLE__
			pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);   // (not the efficiency cores)
#endif
#if defined(__ANDROID__) && defined(M1_ALWAYS_FRAME_TIMINGS)
			if (worker_4_7) {
				cpu_set_t allowed, target;
				CPU_ZERO(&target);
				if (sched_getaffinity(0, sizeof allowed, &allowed) != 0) {
					perror("HUD benchmark worker affinity read");
				} else {
					for (int cpu = 4; cpu <= 7; ++cpu)
						if (CPU_ISSET(cpu, &allowed)) CPU_SET(cpu, &target);
					if (CPU_COUNT(&target) == 0) {
						fprintf(stderr, "HUD benchmark worker affinity: no allowed CPUs in 4-7\n");
					} else if (sched_setaffinity(0, sizeof target, &target) != 0) {
						perror("HUD benchmark worker affinity set");
					} else if (sched_getaffinity(0, sizeof allowed, &allowed) != 0) {
						perror("HUD benchmark worker affinity verify");
					} else if (!CPU_EQUAL(&allowed, &target)) {
						fprintf(stderr, "HUD benchmark worker affinity: effective mask did not match request\n");
					} else {
						fprintf(stderr, "HUD benchmark worker affinity verified: CPUs 4-7 mask=0x%x\n",
							unsigned(CPU_ISSET(4, &allowed) << 4 | CPU_ISSET(5, &allowed) << 5 |
								CPU_ISSET(6, &allowed) << 6 | CPU_ISSET(7, &allowed) << 7));
					}
				}
			}
#else
			(void)worker_4_7;
#endif
			std::unique_lock<std::mutex> l(mu);
			for (;;) {
				cv.wait(l, [&] { return busy || quit; });
				if (quit) return;
				auto f = std::move(job);
				l.unlock();
				f();
				l.lock();
				busy = false;
				cv.notify_all();
			}
		}) {}
		~game_thread() { { std::lock_guard<std::mutex> l(mu); quit = true; } cv.notify_all(); th.join(); }
	};
	static const bool no_game_thread = getenv("M1_NO_GAME_THREAD") != nullptr;
#if defined(__ANDROID__) && defined(M1_ALWAYS_FRAME_TIMINGS)
	game_thread gt(benchmark_worker_4_7);
#else
	game_thread gt;
#endif
	bool carried_curtain = false;      // (a curtain from the frame run during the last present)
	bool carried_on_gpu = false;       // (... and put together by the GPU)
	double screen_hz_now = 0;          // (the screen's Hz, looked up each second)
	bool vsync_now = true;             // (vsync forced off, or not taken: present returns at once, so not every pass)
	// A game frame's inputs (false: a hotkey opened the menu, no frame runs) and what follows one: the
	// scene changes' hold, its sound
	bool replay_manual_first = replay_mode;
	bool controller_restart_pending = false;
	const race_replay::race_player *race_replay_player = nullptr;
	uint64_t race_replay_gpu_failed = 0;
	bool race_replay_was_paused = false;
	bool race_replay_camera_was = false;
	bool race_replay_live_was = false, race_replay_vr_was = false;
	int race_replay_target_was = 0;
	auto restart_solo_race = [&](bool controller) {
		gt.wait();
		if (game_part.quick_restart_race()) {
			m.m_audio_out.clear();
			if (audio) SDL_ClearAudioStream(audio.get());
			pstate[0] = pstate[1] = pad_state{};
			if (controller)
				for (pad_state &s : pstate) s.back_was = s.back_combo = true;
			sync.reset();
			frame_clock = double(game_run);
			menu.toast("Race restarted");
		} else menu.toast("Quick restart is available during the solo race countdown or race.");
	};
	auto stop_race_replay = [&] {
		if (!race_replay_active) return;
		gt.wait();
		race_session->stop();
		race_replay_player = nullptr;
		race_replay_machine = nullptr;
		race_replay_active = false;
		race_replay_audio_cursor = 0;
		race_replay_audio_eligible = false;
		gc.reset();
		show_target = false;
		paused = race_replay_was_paused;
		m.redraw();
		show_frame = true;
		sync.reset();
		frame_clock = double(game_run);
		if (audio) {
			SDL_ClearAudioStream(audio.get());
			if (paused || menu.is_open()) SDL_PauseAudioStreamDevice(audio.get());
			else SDL_ResumeAudioStreamDevice(audio.get());
		}
		menu.toast("Replay closed; live race restored");
	};
	auto start_race_replay = [&](bool paused_view = false, bool completed_only = false,
		std::shared_ptr<const race_replay::race_recording> saved = {}) {
		if (race_replay_active) {
			if (paused_view) {
				race_session->pause(SDL_GetTicksNS());
				paused = true;
				race_replay_was_paused = false;
				show_frame = true;
				return;
			}
			stop_race_replay();
			return;
		}
		if (!game_part.replay() || !game_part.replay()->replay_enabled()) {
			menu.toast("Race replay is available only in a solo Virtua Racing game");
			return;
		}
		if (saved && link_player) {
			menu.toast("Saved replay playback requires solo Virtua Racing.");
			return;
		}
		gt.wait();
		paused_view = !completed_only && (paused_view || paused);
		try {
			if (!race_session) race_session = game_part.replay()->create_replay_session(m);
			const auto error = saved
				? race_session->start_recording(saved, false, SDL_GetTicksNS(), cfg.smooth_bg, cfg.aa == 0)
				: race_session->start(paused_view, !completed_only, SDL_GetTicksNS(),
					cfg.smooth_bg, cfg.aa == 0);
			if (!error.empty()) {
				menu.toast(error);
				return;
			}
			race_session->set_hud_visible(menu.replay_inputs_enabled());
			race_replay_machine = race_session->machine();
			race_replay_player = race_session->player();
			race_replay_audio_cursor = race_replay_player->position();
			race_replay_audio_direction = race_session->clock().direction();
			race_replay_audio_eligible = false;
			race_replay_gpu_failed = 0;
			race_replay_active = true;
			gc.reset();
			show_target = false;
			const auto controls = race_session->controls(game_part.controls(), cfg.ctl[0], pads[0], touch_pad_id);
			race_replay_camera_was = controls.camera;
			race_replay_target_was = controls.target_direction;
			race_replay_live_was = controls.live;
			race_replay_vr_was = controls.alternate;
			race_replay_was_paused = paused_view ? false : paused;
			paused = true;
			show_frame = true;
			if (audio) {
				SDL_ClearAudioStream(audio.get());
				SDL_PauseAudioStreamDevice(audio.get());
			}
		} catch (const std::bad_alloc &) {
			if (race_session) race_session->stop();
			race_replay_player = nullptr;
			race_replay_machine = nullptr;
			menu.toast("Could not allocate the race replay machine");
		} catch (const std::exception &error) {
			if (race_session) race_session->stop();
			race_replay_player = nullptr;
			race_replay_machine = nullptr;
			menu.toast(std::string("Race replay failed: ") + error.what());
		}
	};
	auto pause_race_replay = [&] {
		const auto error = race_session->toggle_pause(SDL_GetTicksNS());
		if (!error.empty()) menu.toast("Replay seek failed: " + error);
	};
	auto change_replay_speed = [&](int delta) {
		race_session->change_speed(delta, SDL_GetTicksNS());
	};
	auto change_replay_direction = [&](int direction) {
		if (!race_session->paused() && race_session->clock().direction() == direction) return;
		const auto error = race_session->set_direction(direction, SDL_GetTicksNS());
		if (!error.empty()) menu.toast("Replay seek failed: " + error);
		show_frame = true;
	};
	auto restart_race_replay = [&] {
		if (const auto error = race_session->restart(SDL_GetTicksNS()); !error.empty())
			menu.toast("Replay seek failed: " + error);
		show_frame = true;
	};
	auto step_race_replay = [&](int direction) {
		if (const auto error = race_session->step(direction, SDL_GetTicksNS()); !error.empty())
			menu.toast("Replay seek failed: " + error);
		show_frame = true;
	};
	auto forward_race_replay = [&] {
		if (race_session->frame_stepping())
			step_race_replay(1);
		else change_replay_direction(1);
	};
	auto rewind_race_replay = [&] {
		if (race_session->frame_stepping()) step_race_replay(-1);
		else change_replay_direction(-1);
	};
	auto change_race_replay_camera = [&](replay_session::camera_action action) {
		if (const auto error = race_session->change_camera(action); !error.empty()) menu.toast(error);
	};
	auto change_race_replay_target = [&](int direction) {
		if (const auto error = race_session->change_target(direction); !error.empty()) menu.toast(error);
	};
	auto toggle_replay_hud = [&] {
		menu.toggle_replay_inputs();
		race_session->set_hud_visible(menu.replay_inputs_enabled());
		show_frame = true;
	};
	// (in two: what the host reads, on its thread; what the frame's start does with them, before_frame
	// on the game's thread when the frame runs there mid-picture)
	auto read_frame_inputs = [&]() -> bool {
		if (menu.is_open()) {
			if (!menu_plays_attract) return false;
			suppress_game_inputs(m);
			return true;
		}
		if (hud_benchmark) {
			const auto in = hud_benchmark->frame(int(game_run + 1), m);
			for (size_t port = 0; port < in.pressed.size(); ++port) m.m_inputs[port] = uint8_t(~in.pressed[port]);
			for (size_t channel = 0; channel < in.analog.size(); ++channel)
				if (in.analog[channel] >= 0) m.set_analog_input(int(channel), uint8_t(in.analog[channel]));
			return true;
		}
#ifdef __ANDROID__
		const player_controls *input_controls = cfg.ctl;
		std::optional<std::array<player_controls, 2>> touch_controls;
		if (touch_pad_id && pads[0] && SDL_GetGamepadID(pads[0]) == touch_pad_id) {
			touch_controls.emplace(std::array<player_controls, 2>{cfg.ctl[0], cfg.ctl[1]});
			const player_controls defaults = player_controls::defaults(0, controls);
			std::copy(std::begin(defaults.pad), std::end(defaults.pad), std::begin((*touch_controls)[0].pad));
			(*touch_controls)[0].pad[C_COIN] = SDL_GAMEPAD_BUTTON_DPAD_UP;
			(*touch_controls)[0].analog_axis = defaults.analog_axis;
			input_controls = touch_controls->data();
		}
#else
		const player_controls *input_controls = cfg.ctl;
#endif
		switch (read_inputs(m, pads, pstate, input_controls, controls, game_part, g_service,
			race_replay_active)) {
		case hotkey::menu: open_menu(false); break;
		case hotkey::scale: player_scale_to(cfg.scale % 4 + 1); break;
		case hotkey::aspect: set_shape((aspect_i + 1) % N_ASPECTS); break;
		case hotkey::free_cam:
			if (race_replay_active) {
				auto &camera = free_camera_machine();
				camera.set_free_cam(!camera.free_cam());
				camera.set_stopped(true);
				camera.redraw();
				camera.set_stopped(false);
				show_frame = true;
			} else {
				if (paused) redraw_if_stopped();
			}
			notify_free_camera(free_camera_machine().free_cam());
			break;
		case hotkey::restart_race: controller_restart_pending = true; break;
		case hotkey::none: break;
		}
		if (menu.is_open() || controller_restart_pending) return false;
		if (replay_manual_first) {
			fprintf(stderr, "input replay: live controls active at machine frame %llu; buttons=%02x,%02x,%02x pilot=%u,%u throttle=%u gunner=%u,%u\n",
				(unsigned long long)m.frame_number(), uint8_t(~m.m_inputs[0]), uint8_t(~m.m_inputs[1]), uint8_t(~m.m_inputs[2]),
				m.m_analog_inputs[0], m.m_analog_inputs[1], m.m_analog_inputs[2], m.m_analog_inputs[4], m.m_analog_inputs[5]);
			replay_manual_first = false;
		}
		return true;
	};
	auto apply_frame_inputs = [&] {
		game_part.before_frame();
		if (menu_plays_attract) suppress_game_inputs(m);
		if (!hud_benchmark && recording) {
			if (record.frames.size() < input_replay::MAX_FRAMES) record.frames.push_back(input_replay::capture(m));
			else { save_recording("frame limit reached"); recording = false; }
		}
	};
	auto frame_inputs = [&]() -> bool {
		if (!read_frame_inputs()) return false;
		apply_frame_inputs();
		return true;
	};
	bool curtain_on_gpu = false;       // a curtain shown during a hold, put together by the GPU
	auto after_frame = [&](bool ff) -> bool {
				game_part.after_frame();
				game_run++;
#ifdef __ANDROID__
				if (!m.smooth()) auto_tick();
#endif
				// leaving the service menu: the PC build restarts at once, past the boot screen
				if (g_service.left_test_menu) { g_service.left_test_menu = false; if (g_pc_mode) { reset_game(); m.m_audio_out.clear(); return false; } }
				// With smooth motion a frame is only drawn when shown: while a scene change is held,
				// draw it anyway so the hold sees the real picture (else it waits on black forever),
				// though it isn't shown
				// (in parts when the GPU puts the pictures together: only the 3D drawn at the render scale)
				bool probe_parts = false;
				if (m.smooth() && sync.holding()) {
					if (on_gpu()) {
						g3_prepare();
						probe_parts = m.render_parts(double(m.frame_number()), parts, false) == 1;
					}
					else m.render_smooth(double(m.frame_number()), false);
				}
				const bool was_holding = sync.holding();
				const bool show_it = sync.show(m);
				// a curtain shown while the hold goes on: frame() as just drawn, or that picture put
				// together by the GPU
				if (show_it) {
					curtain = sync.holding();
					curtain_on_gpu = probe_parts && sync.holding() &&
									 gc.draw(parts, m.frame_w(), m.frame_h(), m.render_scale() > 1 ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST) &&
									 (aa_now() == 1 || gc.resolve(aa_now(), shown_w(), shown_h()));
				}
				if (!m.smooth()) arcade_picture_pending = arcade_picture_pending || show_it;
				show_frame = (show_it && m.smooth() && (was_holding || sync.holding())) || show_frame;
				// a new scene: nothing to blend from, unless both lists kept are its own (it was built
				// after frames with no 3D, which forget the old scene's): then it moves from its first
				// picture on, instead of standing still until a third list came
				static uint64_t hold_from = 0;
				if (!was_holding && sync.holding()) hold_from = m.frame_number();
				if (was_holding && !sync.holding()) {
					float sa; int older, newer;
					m.smooth_state(sa, older, newer);
					if (older < 0 || uint64_t(older) + 1 < hold_from) m.smooth_cut();
				}
				if (recorder.active() && !menu_plays_attract && !recorder.write_audio(m.m_audio_out)) {
					fprintf(stderr, "record: %s\n", recorder.error().c_str());
					record_failed = true;
					running = false;
					recorder.finish();
				}
				if (audio && !ff && !menu_plays_attract) {
					if (SDL_GetAudioStreamQueued(audio.get()) == 0) perf.starved++;   // the sound ran dry: a crackle
					const int bytes = int(m.m_audio_out.size() * 2);
					if (!SDL_PutAudioStreamData(audio.get(), m.m_audio_out.data(), bytes))
						fprintf(stderr, "sound: cannot queue audio: %s\n", SDL_GetError());
					else sound_recovery.submitted(bytes);
				}
				m.m_audio_out.clear();
				return true;
	};
	// The next frame, if it'll be due by the next refresh, run on the game's thread: from the
	// picture's middle (early: as soon as what's left of the picture no longer reads the game's state,
	// model1::machine_free), else during the present's wait. M1_NO_EARLY_FRAME=1: only the latter.
	static const bool no_early_frame = getenv("M1_NO_EARLY_FRAME") != nullptr;
	static const bool capturing = getenv("M1_CAPTURE") != nullptr;
	uint64_t ahead_ns = 0;                 // (the frame's own time, on its thread)
	auto ahead_due = [&] {
		return !no_game_thread && running && m.smooth() && !paused && !menu.is_open() && !sync.holding() &&
			!SDL_GetKeyboardState(nullptr)[SDL_SCANCODE_TAB] && frame_clock - double(game_run) >= 0.5 &&
			!(audio && SDL_GetAudioStreamQueued(audio.get()) > frame_bytes * int(FRAME_HZ * 0.3));   // (the game waiting for the sound: none ahead either)
	};
	auto start_ahead = [&](bool early) {
		gt.start([&, early] {
			android_frame_trace simulation(early ? "M1 early simulation" : "M1 ahead simulation");
			const uint64_t t = SDL_GetTicksNS();
			if (early) {
				// (a frame with no 3D is drawn after, on this thread: the picture is still being made)
				m.set_defer_capture(true);
				apply_frame_inputs();
			}
			if (auto *replay = game_part.replay()) replay->begin_race_record_frame();
			m.run_frame();
			m.set_defer_capture(false);
			ahead_ns = SDL_GetTicksNS() - t;
		});
	};
	// Fullscreen: F11, Alt+Enter, or F (F only while no player has it as a control; the menu takes
	// keys first, so a seed typed there isn't one)
	auto fullscreen_key = [&](const SDL_KeyboardEvent &k) {
		if (k.scancode == SDL_SCANCODE_RETURN && (k.mod & SDL_KMOD_ALT)) return true;
		if (k.scancode != SDL_SCANCODE_F || (k.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI))) return false;
		for (const auto &c : cfg.ctl)
			for (SDL_Scancode s : c.key) if (s == SDL_SCANCODE_F) return false;
		return true;
	};
	if (replay_mode) {
		const float preview_aspect = m.aspect();
		const bool preview_smooth = m.smooth();
		if (preview_credits) {
			m.set_aspect(4.0f / 3);
			m.set_smooth(false);
		}
		auto replay_to_handoff = [&] {
			SDL_SetWindowTitle(win, "SWA: replaying inputs to manual handoff...");
			const uint64_t replay_start = SDL_GetTicksNS();
			m.set_drawing(false);
			for (size_t i = 0; i < replay.frames.size(); i++) {
				if (i % 120 == 0) {
					const std::string title = "SWA: replaying inputs " + std::to_string(i) + "/" +
						std::to_string(replay.frames.size()) + " (Esc cancels)";
					SDL_SetWindowTitle(win, title.c_str());
					SDL_Event event;
					while (SDL_PollEvent(&event))
						if (event.type == SDL_EVENT_QUIT ||
							(event.type == SDL_EVENT_KEY_DOWN && event.key.scancode == SDL_SCANCODE_ESCAPE)) {
							fprintf(stderr, "input replay: cancelled\n"); return false;
						}
				}
				if (const auto error = input_replay::apply(m, replay.frames[i]); !error.empty()) {
					fprintf(stderr, "input replay frame %zu: %s\n", i + 1, error.c_str()); return false;
				}
				m.run_frame();
				m.m_audio_out.clear();
			}
			const uint64_t actual = input_replay::ram_hash(m);
			// (the file's hash is for its last frame: a prefix has none to check. What's recorded from
			// it is still a cold-boot run whatever this machine did, its own hash taken as it's saved.)
			if (replay_until < 0 && actual != replay.expected_ram) {
				const std::string error = "Input replay diverged before handoff; refusing manual play. Expected RAM hash " +
					[&] { std::ostringstream s; s << std::hex << replay.expected_ram << ", got " << actual; return s.str(); }();
				fprintf(stderr, "%s\n", error.c_str());
				message_box(SDL_MESSAGEBOX_ERROR, host_title(), error);
				return false;
			}
			if (preview_credits) {
				if (m.read8(0x40f008) != 13 || m.read8(0x40f009) != 9) {
					message_box(SDL_MESSAGEBOX_ERROR, host_title(), "Credits preview: the verified recording did not reach the ending.");
					fprintf(stderr, "credits preview: ending sequence missing\n");
					return false;
				}
				game_ctx.replay = false;
				game_part.start(game_ctx);
				m.set_aspect(preview_aspect);
				m.set_smooth(preview_smooth);
			}
			m.set_drawing(true);
			m.redraw();
			m.smooth_cut();
			sync.reset();
			paused = !getenv("M1_REPLAY_PLAY");   // testing: live frames at once, no P needed
			show_frame = still_dirty = true;
			for (auto &port : m.m_inputs) port = 0xff;
			pstate[0] = pstate[1] = pad_state{};
			resume_clock();
			SDL_SetWindowTitle(win, preview_credits ? "SWA: credits preview - P to play, Esc for display settings" :
				(std::string(host_window_title()) + ": manual handoff paused - P to play").c_str());
			fprintf(stderr, "input replay: %s %zu frames, RAM hash %016llx in %.1f s; paused for manual control (P to play)\n",
				replay_until < 0 ? "verified" : "replayed the first", replay.frames.size(), (unsigned long long)actual,
				double(SDL_GetTicksNS() - replay_start) / 1e9);
			if (!record_path.empty()) {
				record.frames = replay.frames;
				record.eeprom = replay.eeprom;
				recording = true;
				fprintf(stderr, "input recording: on; saved to %s when you pause (P), reset or quit\n", record_path.c_str());
			}
			return true;
		};
		if (!replay_to_handoff()) return 1;
	}
	audio_wake_clock wake_clock;
	int hud_boundary = hud_benchmark_begin;
#ifdef __ANDROID__
	std::unique_ptr<APerformanceHintSession, decltype(&APerformanceHint_closeSession)>
		render_hint(nullptr, &APerformanceHint_closeSession);
	unsigned render_hint_reports = 0;
	int render_hint_fps = 0;
	bool benchmark_hint_required = false;
#if defined(M1_ALWAYS_FRAME_TIMINGS)
	benchmark_hint_required = benchmark_render_hint;
#endif
	const char *hint_name = m.title().name == "vr" ? "VR" : host_title();
	{
		if (__builtin_available(android 33, *)) {
			auto *manager = APerformanceHint_getManager();
			const int32_t tid = gettid();
			const int target_fps = hud_benchmark ? hud_benchmark_fps : cfg.fps;
			if (manager)
				render_hint.reset(APerformanceHint_createSession(manager, &tid, 1, 1000000000LL / target_fps));
			if (render_hint) {
				render_hint_fps = target_fps;
				if (benchmark_hint_required)
					fprintf(stderr, "HUD benchmark render hint: tid=%d target=%lld ns\n", tid,
						(long long)(1000000000LL / target_fps));
				else
					fprintf(stderr, "%s performance hint: enabled for render thread %d at %d FPS\n",
						hint_name, tid, target_fps);
			}
		}
		if (!render_hint) {
			if (benchmark_hint_required) {
				fprintf(stderr, "HUD benchmark render hint: couldn't create session (requires Android 13 and device support)\n");
				return 1;
			}
			fprintf(stderr, "%s performance hint: unavailable on this Android version or device; continuing without it\n", hint_name);
		}
	}
	pin_render_thread();
#endif
#if defined(__ANDROID__) && defined(M1_ALWAYS_FRAME_TIMINGS)
	bool sustained_racing = false;
#endif
	while (running) {
#ifdef REPLAY_DESKTOP_SHUTDOWN_TESTING
		if (frames_run >= 30 && getenv("M1_DESKTOP_SHUTDOWN_MARKER")) {
			const auto error = start_desktop_shutdown_fixture(m, replay_save, game_ctx.data_dir,
				getenv("M1_DESKTOP_SHUTDOWN_MARKER"));
			if (!error.empty()) { fprintf(stderr, "desktop shutdown fixture: %s\n", error.c_str()); return 1; }
			fprintf(stderr, "desktop shutdown fixture: save blocked, sending quit event\n");
			SDL_Event event{};
			event.type = SDL_EVENT_QUIT;
			if (!SDL_PushEvent(&event)) { fprintf(stderr, "cannot send quit event: %s\n", SDL_GetError()); return 1; }
			unsetenv("M1_DESKTOP_SHUTDOWN_MARKER");
		}
#endif
		std::string replay_save_message;
		if (replay_save.poll(replay_save_message)) {
			if (replays) replays->refresh();
			show_replay_save_result(menu, replay_save_message);
		}
		if (replays) replays->poll();
		if (link.failed()) break;
		if (controller_restart_pending) {
			controller_restart_pending = false;
			restart_solo_race(true);
		}
#ifdef __APPLE__
		if (hud_benchmark && game_run >= hud_boundary) {
			if (mac_benchmark_swa)
				fprintf(stderr, "Mac SWA benchmark boundary: frame %lld trace_ms %.3f sequence %02x time %04x\n",
					(long long)game_run, double(SDL_GetTicksNS() - trace_t0) / 1e6,
					unsigned(m.nvram()[0xf008]), unsigned(m.nvram()[0xf334] | m.nvram()[0xf335] << 8));
			else
				fprintf(stderr, "Mac VR benchmark boundary: frame %lld trace_ms %.3f mode %02x\n",
					(long long)game_run, double(SDL_GetTicksNS() - trace_t0) / 1e6, unsigned(m.work_ram()[0x1138]));
			if (hud_boundary == hud_benchmark_end) break;
			hud_boundary = hud_benchmark_end;
		}
#endif
#if defined(__ANDROID__) && defined(M1_ALWAYS_FRAME_TIMINGS)
		if (benchmark_sustained && game_run >= hud_benchmark_begin && game_run < hud_benchmark_end) {
			// VR's dispatcher state 0x14 is the active race, not the grid or results.
			const bool racing = m.work_ram()[0x1138] == 0x14;
			if (racing != sustained_racing) {
				timespec stamp{};
				if (clock_gettime(CLOCK_BOOTTIME, &stamp) != 0) {
					perror("HUD benchmark race boot clock");
					break;
				}
				fprintf(stderr, "HUD benchmark race: %s frame %lld boot %llu\n",
					racing ? "begin" : "end", (long long)game_run,
					(unsigned long long)stamp.tv_sec * 1000000000ull + stamp.tv_nsec);
				sustained_racing = racing;
			}
		}
		if (hud_benchmark && game_run >= hud_boundary) {
			timespec stamp{};
			if (clock_gettime(CLOCK_BOOTTIME, &stamp) != 0) {
				perror("HUD benchmark boot clock");
				break;
			}
			fprintf(stderr, "HUD benchmark boundary: frame %lld mode %02x camera %08x boot %llu\n",
				(long long)game_run, unsigned(m.game_mode()), m.camera(),
				(unsigned long long)stamp.tv_sec * 1000000000ull + stamp.tv_nsec);
			if (hud_boundary == hud_benchmark_end) {
				if (render_hint) fprintf(stderr, "HUD benchmark render hint: %u successful reports\n", render_hint_reports);
				if (benchmark_lighting) {
					m.benchmark_face_lighting = nullptr;
					fprintf(stderr, "Face lighting: lit=%llu evaluations=%llu rejected=%llu rejected_evaluations=%llu shared_plane=%llu before_crossing=%llu\n",
						(unsigned long long)face_lighting.lit, (unsigned long long)face_lighting.evaluations,
						(unsigned long long)face_lighting.rejected, (unsigned long long)face_lighting.rejected_evaluations,
						(unsigned long long)face_lighting.shared_plane, (unsigned long long)face_lighting.before_crossing);
				}
				break;
			}
			if (benchmark_lighting) m.benchmark_face_lighting = &face_lighting;
			hud_boundary = hud_benchmark_end;
		}
#elif !defined(__APPLE__)
		(void)hud_boundary;
#endif
		if (!started_at) { started_at = SDL_GetTicksNS(); log_state("the start"); }
		bool in_texture = false;           // this pass's picture is on the GPU already (or the last one stays)
		bool replay_composed = false;
		bool replay_held = false;
		curtain = carried_curtain;
		carried_curtain = false;
		bool cut_hold = false;             // this pass's picture stays on purpose (a camera cut's hold)
		bool picture_due = false;
		bool inputs_early = false;         // the next frame's inputs read before the picture, to start it mid-picture
		bool ahead_early = false;          // ... and started there
		int hide_early = -1;               // (game_part.hide_frame() as the frame started)
		curtain_on_gpu = carried_on_gpu;
		carried_on_gpu = false;
		const uint64_t pass_t = SDL_GetTicksNS();
		tp = trace_pass{};
		const int64_t pass = frames_run++;   // counted in every run: M1_MENU_KEYS and M1_SHOT_AT work without M1_QUIT_AFTER
		if (quit_after >= 0 && pass >= quit_after) {
			if (const auto *picture = saved_frame())
				write_png("build/host_last.png", picture, shown_w(), shown_h());
			break;
		}
		if (frames_run >= 30 && (frames_run - 30) % 6 == 0 && size_t((frames_run - 30) / 6) < test_keys.size()) {
			static const std::map<std::string, SDL_Scancode> names = {
				{ "esc", SDL_SCANCODE_ESCAPE }, { "up", SDL_SCANCODE_UP }, { "down", SDL_SCANCODE_DOWN },
				{ "left", SDL_SCANCODE_LEFT }, { "right", SDL_SCANCODE_RIGHT }, { "enter", SDL_SCANCODE_RETURN } };
			const std::string &name = test_keys[(frames_run - 30) / 6];
			auto it = names.find(name);
			const SDL_Scancode sc = it != names.end() ? it->second : SDL_GetScancodeFromName(name.c_str());
			if (sc != SDL_SCANCODE_UNKNOWN) {
				SDL_Event k{};
				k.type = SDL_EVENT_KEY_DOWN;
				k.key.scancode = sc;
				k.key.key = SDL_GetKeyFromScancode(sc, SDL_KMOD_NONE, true);   // (as a keyboard's: the seed's letters read it)
				k.key.down = true;
				SDL_PushEvent(&k);
			}
		}
		// testing: M1_EVENTS_AT="2000:p,2050:reset,2060:targets" at those passes presses a key, or
		// sends the renderer's device reset or render targets reset (as Direct3D does); "stall" and
		// "unstall" stop and restart the sound device; "gulp": for 2 s the device takes the sound as
		// fast as it comes (as macOS's does after waking)
		static const char *events_at = getenv("M1_EVENTS_AT");
		static uint64_t gulp_until = 0;
		if (audio && SDL_GetTicksNS() < gulp_until) SDL_ClearAudioStream(audio.get());
		for (const char *c = events_at; c && *c; c = strchr(c, ',') ? strchr(c, ',') + 1 : "") {
			char what[32] = "";
			long at = -1;
			if (sscanf(c, "%ld:%31[^,]", &at, what) != 2 || at != pass) continue;
			fprintf(stderr, "test: pass %ld: %s\n", at, what);
			if (!strcmp(what, "sleep")) {
				wake_clock = audio_wake_clock(audio_wake_clock::ticks() - 60000000000ull);
				continue;
			}
			if (!strcmp(what, "gulp")) {
				gulp_until = SDL_GetTicksNS() + 2000000000ull;
				continue;
			}
			if (!strcmp(what, "stall") || !strcmp(what, "unstall")) {   // the sound device stops taking data
				if (audio) { if (what[0] == 's') SDL_PauseAudioStreamDevice(audio.get()); else SDL_ResumeAudioStreamDevice(audio.get()); }
				continue;
			}
			if (!strcmp(what, "status")) {
				gt.wait();
				const auto status = game_part.local_status(m);
				fprintf(stderr, "single cabinet: status phase=%02x frame=%llu menu=%d paused=%d replay=%d\n",
					status.phase, (unsigned long long)m.frame_number(), menu.is_open(), paused, race_replay_active);
				continue;
			}
			SDL_Event t{};
			if (!strcmp(what, "reset")) t.type = SDL_EVENT_RENDER_DEVICE_RESET;
			else if (!strcmp(what, "targets")) t.type = SDL_EVENT_RENDER_TARGETS_RESET;
			else {
				t.type = SDL_EVENT_KEY_DOWN;
				t.key.scancode = !strcmp(what, "esc") ? SDL_SCANCODE_ESCAPE : SDL_GetScancodeFromName(what);
				t.key.down = true;
			}
			SDL_PushEvent(&t);
		}
		SDL_Event e;
		const bool menu_was_open = menu.is_open();
		poll_replay_load(menu, replay_load, [&] {
			gt.wait();
			return game_ctx.race_replay_enabled && !link_player && !race_replay_active && !game_part.in_active_race();
		}, saved_replay_requested);
		bool pads_changed = false;
#ifdef __ANDROID__
		const SDL_JoystickID next_touch_pad = android_touch_update();
		pads_changed = next_touch_pad != touch_pad_id;
		touch_pad_id = next_touch_pad;
		if (!touch_pc_mode || *touch_pc_mode != g_pc_mode || touch_menu_open != menu.is_open() ||
			touch_replay_open != race_replay_active) {
			touch_menu_open = menu.is_open();
			touch_pc_mode = g_pc_mode;
			touch_replay_open = race_replay_active;
			android_touch_ui_state(touch_menu_open, *touch_pc_mode, race_replay_active);
		}
#endif
		while (SDL_PollEvent(&e)) {
			log_display_event(e, win, ren, display_trace);
			if ((e.type == SDL_EVENT_GAMEPAD_BUTTON_UP || e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) &&
				!menu.is_open() && game_ctx.race_replay_enabled && !link_player && pads[0] &&
				SDL_GetGamepadID(pads[0]) == e.gbutton.which &&
				(e.gbutton.button == SDL_GAMEPAD_BUTTON_BACK ||
				 (pstate[0].back_was && back_combo_button(e.gbutton.button))))
				gt.wait();
			if (e.type == SDL_EVENT_GAMEPAD_BUTTON_UP && !menu.is_open() &&
				e.gbutton.button == SDL_GAMEPAD_BUTTON_BACK && pads[0] &&
				SDL_GetGamepadID(pads[0]) == e.gbutton.which && !is_touch_gamepad(pads[0], touch_pad_id) &&
				(paused || (game_ctx.race_replay_enabled && !link_player && game_part.in_active_race() &&
				 cfg.ctl[0].pad[C_MENU] == SDL_GAMEPAD_BUTTON_BACK))) {
				if (pstate[0].back_was && !pstate[0].back_combo) open_menu(false);
				pstate[0].back_was = pstate[0].back_combo = false;
			}
			if (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && !menu.is_open() &&
				pads[0] && SDL_GetGamepadID(pads[0]) == e.gbutton.which) {
				if (e.gbutton.button == SDL_GAMEPAD_BUTTON_BACK && !is_touch_gamepad(pads[0], touch_pad_id) &&
					(paused || (game_ctx.race_replay_enabled && !link_player && game_part.in_active_race() &&
					 cfg.ctl[0].pad[C_MENU] == SDL_GAMEPAD_BUTTON_BACK))) {
					pstate[0].back_was = true;
					pstate[0].back_combo = false;
					pstate[0].back_hold.started = SDL_GetTicks();
					continue;
				}
				if (!race_replay_active && game_ctx.race_replay_enabled && !link_player &&
					pstate[0].back_was && back_combo_button(e.gbutton.button) && game_part.in_active_race())
					pstate[0].back_combo = true;
				if (!race_replay_active && e.gbutton.button == SDL_GAMEPAD_BUTTON_START &&
					menu.ready() && game_ctx.race_replay_enabled && !link_player) {
					gt.wait();
					if (game_part.in_active_race()) {
						open_menu(false);
						continue;
					}
				}
				const auto global_action = race_replay_active
					? race_session->global_button_action(SDL_GamepadButton(e.gbutton.button))
					: replay_control_action::none;
				if (global_action == replay_control_action::pause) {
					pause_race_replay();
					continue;
				}
				if (race_replay_active) {
					const auto button = SDL_GamepadButton(e.gbutton.button);
					const bool touch = is_touch_gamepad(pads[0], touch_pad_id);
					const bool view_held = player_controls::pad_down(pads[0], SDL_GAMEPAD_BUTTON_BACK);
					const auto action = race_session->button_action(button, SDL_GetGamepadButtonLabel(pads[0], button),
						touch, view_held);
					if ((action == replay_control_action::end || action == replay_control_action::menu) &&
						!link_player && race_session->instant()) {
						gt.wait();
						if (solo_race_replay()) {
							open_menu(false);
							continue;
						}
					}
					if (!touch && view_held) {
						pstate[0].back_combo = true;
					}
					switch (action) {
					case replay_control_action::toggle_inputs: toggle_replay_hud(); continue;
					case replay_control_action::pause: pause_race_replay(); continue;
					case replay_control_action::end: stop_race_replay(); continue;
					case replay_control_action::menu: open_menu(false); continue;
					case replay_control_action::restart: restart_race_replay(); continue;
					case replay_control_action::slower: change_replay_speed(-1); continue;
					case replay_control_action::faster: change_replay_speed(1); continue;
					case replay_control_action::rewind: rewind_race_replay(); continue;
					case replay_control_action::forward_direction: change_replay_direction(1); continue;
					case replay_control_action::forward:
						forward_race_replay();
						continue;
					case replay_control_action::previous_car: change_race_replay_target(-1); continue;
					case replay_control_action::next_car: change_race_replay_target(1); continue;
					default: break;
					}
				}
				if (global_action == replay_control_action::toggle_speed) {
					change_replay_speed(0);
					continue;
				}
			}
			if (e.type == SDL_EVENT_QUIT) running = false;
			else if (e.type == SDL_EVENT_DID_ENTER_FOREGROUND) { fprintf(stderr, "clock: back in the foreground, restarted\n"); resume_clock(true); }
			else if (e.type == SDL_EVENT_RENDER_TARGETS_RESET || e.type == SDL_EVENT_RENDER_DEVICE_RESET) {
				screen_picture.release();
				// Direct3D lost what render targets held (a device reset: every texture). The GPU's
				// parts are made again whatever is on show (their old textures can't be used), and
				// after a device reset the picture's texture and the screen filter's glass too; the
				// picture on show goes up again, drawn whole.
				gc.reset();
				if (e.type == SDL_EVENT_RENDER_DEVICE_RESET) {
					crt_paint.lost();
					if (g3_tex[0]) {
#if defined(__ANDROID__) && M1_GPU3D_SDL
						auto *device = SDL_GetGPURendererDevice(ren);
						const char *driver = device ? SDL_GetGPUDeviceDriver(device) : nullptr;
						// Android's EGL context reset does not reset SDL_GPU's Vulkan device.
						const bool rewrap = g3_shared && device == g3_shared_device && driver && !strcmp(driver, "vulkan");
#else
						const bool rewrap = false;
#endif
						g3_unwrap();
						if (rewrap) {
#if defined(__ANDROID__) && M1_GPU3D_SDL
							g3_resume_rewrap = true;
#endif
							fprintf(stderr, "the 3D on the GPU: rewrapping shared textures after reset\n");
						} else {
							fprintf(stderr, "the 3D on the GPU: the renderer's device was reset: its pictures come back to the CPU from now on\n");
							m.set_gpu3d_target(false);
						}
					}
					make_texture();
					if (glass) { SDL_DestroyTexture(glass); glass = nullptr; }
				}
				upload();
			}
			// (F11 and Alt+Enter with the menu open too, unless it's waiting for a key: Alt+Enter was its Enter)
			else if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat && menu.is_open() && !menu.capturing()
					 && (e.key.scancode == SDL_SCANCODE_F11 || (e.key.scancode == SDL_SCANCODE_RETURN && (e.key.mod & SDL_KMOD_ALT))))
				set_fullscreen(!fullscreen_state.active(win));
			else if (e.type == SDL_EVENT_GAMEPAD_ADDED || e.type == SDL_EVENT_GAMEPAD_REMOVED ||
					 e.type == SDL_EVENT_GAMEPAD_REMAPPED || e.type == SDL_EVENT_JOYSTICK_ADDED ||
					 e.type == SDL_EVENT_JOYSTICK_REMOVED) pads_changed = true;
			else if (menu.handle_event(e)) continue;
			else if (e.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED && ASPECTS[aspect_i] <= 0) {
				display_trace.log("resize resources begin", win);
				float before = shape_now;
				apply_aspect();
				if (shape_now != before) { sync.reset(); make_texture(); present_shape(); redraw_if_stopped(); }
				display_trace.log("resize resources returned", win);
			}
			else if (e.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN || e.type == SDL_EVENT_WINDOW_LEAVE_FULLSCREEN) {
				menu.refresh();
				if (SDL_GetKeyboardFocus() != win) SDL_RaiseWindow(win);   // (the move to a new Space can lose it)
			}
			else if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat) {
				const auto replay_key = race_replay_active
					? race_session->key_action(game_part.controls(), cfg.ctl[0],
						e.key.scancode, e.key.mod, menu.is_open())
					: replay_control_action::none;
				if (e.key.scancode == SDL_SCANCODE_ESCAPE) open_menu(false);
				else if (replay_key == replay_control_action::toggle_inputs)
					toggle_replay_hud();
				else if (replay_key == replay_control_action::camera_key) {
					if (!race_replay_camera_was)
						change_race_replay_camera(replay_session::camera_action::vr_view);
					race_replay_camera_was = true;
				}
				else if (replay_key == replay_control_action::camera_live)
					change_race_replay_camera(replay_session::camera_action::toggle_live);
				else if (replay_key == replay_control_action::restart)
					restart_race_replay();
				else if (replay_key == replay_control_action::pause) {
					pause_race_replay();
				}
				else if (replay_key == replay_control_action::toggle_speed && free_camera_machine().free_cam()) {
					auto &camera = free_camera_machine();
					camera.free_cam_reset();
					camera.set_stopped(true);
					camera.redraw();
					camera.set_stopped(false);
					show_frame = true;
				}
				else if (replay_key == replay_control_action::toggle_speed)
					change_replay_speed(0);
				else if (race_replay_active && free_camera_machine().free_cam() &&
					(replay_key == replay_control_action::rewind || replay_key == replay_control_action::forward ||
					 replay_key == replay_control_action::faster || replay_key == replay_control_action::slower))
					continue;
				else if (replay_key == replay_control_action::rewind || replay_key == replay_control_action::forward) {
					if (replay_key == replay_control_action::rewind) rewind_race_replay();
					else forward_race_replay();
				}
				else if (replay_key == replay_control_action::faster || replay_key == replay_control_action::slower)
					change_replay_speed(replay_key == replay_control_action::faster ? 1 : -1);
				else if (replay_key == replay_control_action::end) {
					gt.wait();
					if (solo_race_replay()) open_menu(false);
					else stop_race_replay();
				}
				else if (e.key.scancode == SDL_SCANCODE_F4 && free_cam_supported && !menu.is_open()) {
					auto &camera = free_camera_machine();
					camera.set_free_cam(!camera.free_cam());
					camera.set_stopped(true);
					camera.redraw();
					camera.set_stopped(false);
					notify_free_camera(camera.free_cam());
					if (race_replay_active) show_frame = true;
					else if (paused) redraw_if_stopped();
				}
				else if (e.key.scancode == SDL_SCANCODE_R && free_camera_machine().free_cam()) {
					auto &camera = free_camera_machine();
					camera.free_cam_reset();
					camera.set_stopped(true);
					camera.redraw();
					camera.set_stopped(false);
					if (race_replay_active) show_frame = true;
					else if (paused) redraw_if_stopped();
				}
				else if (e.key.scancode == SDL_SCANCODE_P) {
					gt.wait();
					if (host_game().name == "vr" && !paused && !race_replay_active &&
						game_part.in_attract_mode()) continue;
					if (menu.ready() && game_ctx.race_replay_enabled && !link_player && game_part.in_active_race()) {
						open_menu(false);
					} else if (!paused && game_ctx.race_replay_enabled && !link_player && !m.free_cam() &&
						race_replay_available(game_part)) {
						start_race_replay(true);
						paused = true;
					} else paused = !paused;
					if (replay_mode) SDL_SetWindowTitle(win, paused ? (std::string(host_window_title()) + ": manual play paused - P to play").c_str() : host_window_title());
					if (paused) save_recording("paused");
				}
				else if (e.key.scancode == SDL_SCANCODE_F9 && !force_frame_timings) { perf.show = cfg.timings = !perf.show; cfg_dirty = true; if (!perf.show) present_shape(); }
				else if (e.key.scancode == SDL_SCANCODE_F3) {
					if (race_replay_active) stop_race_replay();
					if ((e.key.mod & SDL_KMOD_SHIFT) && game_part.supports_quick_restart_race()) {
						restart_solo_race(false);
					} else reset_game();
				}
				else if (race_replay_active && (e.key.scancode == SDL_SCANCODE_F5 || e.key.scancode == SDL_SCANCODE_F6))
					menu.toast("Close the replay before changing display geometry");
				else if (e.key.scancode == SDL_SCANCODE_F5) player_scale_to(cfg.scale % 6 + 1);
				else if (e.key.scancode == SDL_SCANCODE_F6) set_shape((aspect_i + 1) % N_ASPECTS);
				else if (e.key.scancode == SDL_SCANCODE_F12) {
					// F12: the picture as drawn, into Screenshots in the data folder (numbered, never overwritten)
					std::error_code ec;
					const std::string shots = dir + "/Screenshots";
					std::filesystem::create_directories(shots, ec);
					char name[64];
					do snprintf(name, sizeof name, "/%s_%04d.png", host_game().name.data(), ++shot);
					while (std::filesystem::exists(shots + name, ec) && shot < 9999);
					if (const auto *picture = saved_frame())
						write_png((shots + name).c_str(), picture, shown_w(), shown_h());
					else menu.toast("Replay screenshot failed: picture size differs from the display");
				} else if (e.key.scancode == SDL_SCANCODE_F11 || fullscreen_key(e.key))
					set_fullscreen(!fullscreen_state.active(win));
			}
		}
		// Retry delayed Bluetooth opens, and recover even if a connection event was missed.
		if (pads_changed || SDL_GetTicks() >= next_pad_scan) {
			if (open_pads()) menu.refresh();
			next_pad_scan = SDL_GetTicks() + 1000;
		}
		// The menu always silences the game, including when attract mode keeps running.
		if (menu.is_open() != menu_was_open && audio) {
			if (menu.is_open()) {
				SDL_PauseAudioStreamDevice(audio.get());
				if (menu_plays_attract && !SDL_ClearAudioStream(audio.get()))
					fprintf(stderr, "sound: cannot clear audio for the menu: %s\n", SDL_GetError());
			}
			else if (!paused) SDL_ResumeAudioStreamDevice(audio.get());
		}
		if (menu.is_open() != menu_was_open && !menu.is_open()) {
			menu_plays_attract = false;
			// settings changed in the menu are saved as it closes (not only at quit: a crash or a
			// force quit would lose them); test runs save nothing
			if (cfg_dirty && quit_after < 0) {
				cfg.scale = m.render_scale() / aa_now();
				cfg.aspect = aspect_i;
				if (save_settings()) cfg_dirty = false;   // (else tried again at the next close, and at quit)
			}
			// the game's settings it reads as it starts: a restart if one is different
			const auto r = game_part.menu_closed();
			const bool quit_race = quit_race_requested;
			if (quit_race) {
				quit_race_requested = false;
				stop_race_replay();
			}
			if (r != game_host::restart::none || shape_restart || quit_race)
				reset_game(true, r == game_host::restart::game_and_code);
			if (quit_race) {
				sync.reset();
				frame_clock = double(game_run);
				if (audio) {
					SDL_ClearAudioStream(audio.get());
					SDL_ResumeAudioStreamDevice(audio.get());
				}
			}
			pstate[0] = pstate[1] = pad_state{};   // the button that closed it isn't a move
			pstate[0].back_was = pstate[1].back_was = true;
			pstate[0].back_combo = pstate[1].back_combo = true;
			pstate[0].start_was = pstate[1].start_was = true;
			for (pad_state &s : pstate) s.menu_was = s.touch_was = s.sticks_was = true;
		}
		if (prepare_pause_replay) {
			prepare_pause_replay = false;
			start_race_replay(true);
			if (!race_replay_active) {
				paused = true;
				if (audio) SDL_PauseAudioStreamDevice(audio.get());
			}
		}
		if (resume_requested) {
			resume_requested = false;
			stop_race_replay();
			paused = false;
			sync.reset();
			frame_clock = double(game_run);
			if (audio) SDL_ResumeAudioStreamDevice(audio.get());
		}
		if (restart_race_requested) {
			restart_race_requested = false;
			stop_race_replay();
			paused = false;
			restart_solo_race(false);
			if (audio) SDL_ResumeAudioStreamDevice(audio.get());
		}
		if (saved_replay_requested) {
			auto recording = std::move(saved_replay_requested);
			start_race_replay(false, true, std::move(recording));
		} else if (watch_replay_requested) {
			watch_replay_requested = false;
			start_race_replay(false, true);
		}
		if (paused || menu.is_open()) free_cam_paused_ticks++;
		const double free_cam_time = double(game_run + free_cam_paused_ticks);
		free_cam_path.events_through(free_cam_time, [&](const std::string &action) {
			if (action == "on") m.set_free_cam(true);
			else if (action == "off") m.set_free_cam(false);
			else if (action == "pause") paused = true;
			else if (action == "unpause") paused = false;
			else if (action == "quit") running = false;
		});
		if (free_cam_path_enabled) {
			freecam::pose pose;
			if (free_cam_path.at(free_cam_time, pose)) {
				model1::free_cam_pose machine_pose;
				std::copy(std::begin(pose.position), std::end(pose.position), std::begin(machine_pose.position));
				machine_pose.yaw = pose.yaw;
				machine_pose.pitch = pose.pitch;
				m.set_free_cam_pose(machine_pose);
			}
		}
		static uint64_t free_cam_last = SDL_GetTicksNS();
		const uint64_t free_cam_now = SDL_GetTicksNS();
		const float free_cam_dt = float(std::clamp(double(free_cam_now - free_cam_last) / 1e9, 0.0, 0.1));
		free_cam_last = free_cam_now;
		auto &free_camera = free_camera_machine();
		if (free_camera.free_cam() && !free_cam_path_enabled && !menu.is_open()) {
			const bool *keys = SDL_GetKeyboardState(nullptr);
			const float speed = keys[SDL_SCANCODE_LSHIFT] || keys[SDL_SCANCODE_RSHIFT] ? 4.0f : 1.0f;
			const float forward = float(int(keys[SDL_SCANCODE_W]) - int(keys[SDL_SCANCODE_S])) * 35.0f * speed * free_cam_dt;
			const float right = float(int(keys[SDL_SCANCODE_D]) - int(keys[SDL_SCANCODE_A])) * 35.0f * speed * free_cam_dt;
			const float up = float(int(keys[SDL_SCANCODE_E]) - int(keys[SDL_SCANCODE_Q])) * 35.0f * speed * free_cam_dt;
			const float yaw = float(int(keys[SDL_SCANCODE_RIGHT]) - int(keys[SDL_SCANCODE_LEFT])) * 1.5f * free_cam_dt;
			const float pitch = float(int(keys[SDL_SCANCODE_UP]) - int(keys[SDL_SCANCODE_DOWN])) * 1.5f * free_cam_dt;
			if (forward || right || up || yaw || pitch) {
				free_camera.free_cam_move(forward, right, up, yaw, pitch);
				if (race_replay_active) {
					free_camera.redraw();
					show_frame = true;
				} else if (paused) redraw_if_stopped();
			}
		}
		if (race_replay_active) {
			if (race_replay_machine->m_g3.failed > race_replay_gpu_failed) {
				race_replay_gpu_failed = race_replay_machine->m_g3.failed;
				if (!a3.broken) {
					fprintf(stderr, "3D renderer: the replay GPU failed: the CPU for this run\n");
					on_cpu_because("the GPU's 3D stopped working", NEXT);
				}
				a3.broken = true;
				a3.gpu = false;
				apply_3d();
			}
			const bool render_settings_changed = race_replay_machine->sync_replay_render_settings(m);
			if (render_settings_changed && !race_replay_player->seeking())
				race_replay_machine->redraw();
			const auto controls = race_session->controls(game_part.controls(), cfg.ctl[0], pads[0], touch_pad_id);
			if (controls.camera && !race_replay_camera_was && !menu.is_open())
				change_race_replay_camera(
					controls.camera_key
						? replay_session::camera_action::vr_view : replay_session::camera_action::cycle);
			race_replay_camera_was = controls.camera;
			if (controls.live && !race_replay_live_was && !menu.is_open())
				change_race_replay_camera(replay_session::camera_action::toggle_live);
			race_replay_live_was = controls.live;
			if (controls.alternate && !race_replay_vr_was && !menu.is_open())
				change_race_replay_camera(replay_session::camera_action::vr_view);
			race_replay_vr_was = controls.alternate;
			if (controls.target_direction && controls.target_direction != race_replay_target_was &&
				!controls.camera && !menu.is_open())
				change_race_replay_target(controls.target_direction);
			race_replay_target_was = controls.target_direction;
			// (paced in whole refreshes like the live game's smooth motion: at frame_clock)
			static const bool replay_no_even = getenv("M1_NO_EVEN_PACE") != nullptr;
			const double replay_refresh_hz = !replay_no_even && !hidden && vsync_now && screen_hz_now > 0 &&
				!(SDL_GetWindowFlags(win) & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_OCCLUDED)) ? screen_hz_now : 0;
			const auto replay_error = race_session->update(SDL_GetTicksNS(), replay_refresh_hz, true,
				menu.is_open() || menu_was_open);
			if (!replay_error.empty()) {
				stop_race_replay();
				menu.toast(std::string("Replay stopped: ") + replay_error);
			} else if (!race_replay_player->seeking()) {
				const bool rear = !menu.is_open() && controls.look_back;
				const bool rear_changed = race_replay_machine->rear_view() != rear;
				race_replay_machine->set_rear_view(rear);
				if (rear_changed && !race_replay_machine->smooth()) race_replay_machine->redraw();
				if (race_replay_machine->smooth()) {
					const double now = double(race_replay_machine->frame_number() - 1) +
						race_session->clock().presentation_offset();
					if (on_gpu()) {
						g3_prepare();
						race_replay_machine->set_gpu3d_target(m.gpu3d_target());
						race_replay_machine->set_gpu_edge(m.m_gpu_edge);
						const int rendered = race_replay_machine->render_parts(now, parts, false);
						if (m.gpu3d_target() && !race_replay_machine->gpu3d_target()) {
							m.set_gpu3d_target(false);
							g3_unwrap();
						}
						if (rendered == 0) replay_held = true;
						if (rendered == 1) {
							replay_composed = gc.draw(parts, race_replay_machine->frame_w(), race_replay_machine->frame_h(),
								race_replay_machine->render_scale() > 1 ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST) &&
								(aa_now() == 1 || gc.resolve(aa_now(), shown_w(), shown_h()));
							if (!replay_composed) {
								fprintf(stderr, "replay GPU composition failed at %dx (%s); drawing whole pictures\n",
									race_replay_machine->render_scale(), SDL_GetError());
								gpu_failed.insert(m.render_scale());
								if (cfg.renderer3d != 0)
									on_cpu_because("the GPU couldn't put the replay together at this size",
										m.render_scale() > 1 ? "A lower Display > Render scale puts it back on the GPU." : NEXT);
								gc.reset();
								race_replay_machine->set_gpu3d_target(false);
								race_replay_machine->set_gpu_edge(false);
								race_replay_machine->render_smooth(now, false);
							}
						}
					} else race_replay_machine->render_smooth(now, false);
				}
				if (replay_held) {
					in_texture = cut_hold = true;
				} else if (replay_composed && (m.frame_w() != race_replay_machine->frame_w() ||
					m.frame_h() != race_replay_machine->frame_h())) {
					stop_race_replay();
					menu.toast("Replay picture size differs from the live display");
					replay_composed = false;
				} else if (replay_composed) {
					show_frame = true;
					cut_hold = false;
					show_target = in_texture = true;
				} else if (!m.copy_picture_from(*race_replay_machine)) {
					stop_race_replay();
					menu.toast("Replay picture size differs from the live display");
				} else {
					show_frame = true;
					cut_hold = false;
					show_target = in_texture = false;
				}
			}
		}
		uint64_t record_frames_due = 0;
		if (record_requested && !record_started && !record_failed && game_run >= record_from) {
			int width = 0, height = 0;
			if (!SDL_GetRenderOutputSize(ren, &width, &height) || !recorder.start(record_dir, width, height, record_fps)) {
				fprintf(stderr, "record: %s\n", recorder.error().empty() ? SDL_GetError() : recorder.error().c_str());
				record_failed = true;
				running = false;
			} else {
				record_started = true;
				record_game_start = game_run;
				record_pause_fraction = 0;
				fprintf(stderr, "record: starting at game frame %lld, %dx%d at %d FPS in %s\n",
					(long long)game_run, width & ~1, height & ~1, record_fps, record_dir.c_str());
			}
		}
		if (recorder.active()) {
			if (paused || menu.is_open()) {
				record_pause_fraction += double(free_cam_dt) * record_fps;
				record_frames_due = uint64_t(record_pause_fraction);
				record_pause_fraction -= record_frames_due;
			} else {
				const double now = double(game_run - record_game_start) +
					std::clamp(frame_clock - double(game_run), 0.0, 1.0);
				const uint64_t wanted = 1 + uint64_t(std::max(0.0, now) * record_fps / FRAME_HZ);
				if (wanted > recorded_frames) record_frames_due = wanted - recorded_frames;
			}
			if (game_run > record_to) {
				record_frames_due = 0;
				running = false;
			}
		}
		if (paused || (menu.is_open() && !menu_plays_attract)) { restart_clock(); picture_budget = 1; }
		if (wake_clock.update()) {
			if (audio_debug_enabled())
				fprintf(stderr, "clock: sleep-inclusive clock detected a gap; restarting playback\n");
			resume_clock(true);
		} else if (sound_recovery.update(audio, spec, hidden ? 0 : cfg.volume / 100.0f,
			(!paused || race_replay_active) && !menu.is_open() &&
				!SDL_GetKeyboardState(nullptr)[SDL_SCANCODE_TAB], SDL_GetTicks(), false, menu.is_open()))
			resume_clock();
		const bool replay_audio_now = race_replay_active && !menu.is_open() && !menu_was_open &&
			!race_replay_player->seeking() && race_replay::audio_enabled(race_session->clock(), race_session->paused());
		const int replay_audio_direction = race_replay_active ? race_session->clock().direction() : 1;
		if (audio) {
			const float playback_speed = race_replay_active ? float(race_session->clock().speed()) : 1;
			if (!set_audio_playback_speed(audio.get(), playback_speed)) return 1;
			const bool reset_audio = race_replay_active &&
				(replay_audio_direction > 0 ? race_replay_player->position() < race_replay_audio_cursor
					: race_replay_player->position() > race_replay_audio_cursor);
			if ((reset_audio || replay_audio_direction != race_replay_audio_direction ||
				(race_replay_audio_eligible && !replay_audio_now)) && !SDL_ClearAudioStream(audio.get())) {
				fprintf(stderr, "replay: cannot clear audio: %s\n", SDL_GetError());
				return 1;
			}
			if (replay_audio_now && !reset_audio) {
				try {
					std::vector<int16_t> samples;
					if (const auto error = race_replay::append_audio(*race_replay_player, race_replay_audio_cursor,
						race_replay_player->position(), samples); !error.empty()) {
						fprintf(stderr, "replay: cannot prepare audio: %s\n", error.c_str());
						return 1;
					}
					if (samples.size() > size_t(INT_MAX) / sizeof(int16_t)) {
						fprintf(stderr, "replay: audio batch is too large\n");
						return 1;
					}
					const int bytes = int(samples.size() * sizeof(int16_t));
					if (bytes && !SDL_PutAudioStreamData(audio.get(), samples.data(), bytes)) {
						fprintf(stderr, "replay: cannot queue audio: %s\n", SDL_GetError());
						return 1;
					}
					sound_recovery.submitted(bytes);
				} catch (const std::bad_alloc &) {
					fprintf(stderr, "replay: audio allocation failed\n");
					return 1;
				}
				if (!race_replay_audio_eligible && !SDL_ResumeAudioStreamDevice(audio.get())) {
					fprintf(stderr, "replay: cannot resume audio: %s\n", SDL_GetError());
					return 1;
				}
			}
		}
		race_replay_audio_cursor = race_replay_active ? race_replay_player->position() : 0;
		race_replay_audio_direction = replay_audio_direction;
		race_replay_audio_eligible = replay_audio_now;
		if (!paused && (!menu.is_open() || menu_plays_attract)) {
			// Run the game by its clock (frame_clock): the frames it has passed, however often the
			// screen comes round (a 30 or 15 fps limit runs 2 or 4 frames a pass), and more at once if
			// the sound is about to run dry. Tab held: flat out. The controls are read for each frame
			// the game runs, so their timing is the game's, not the screen's.
			const bool *ks = SDL_GetKeyboardState(nullptr);
			const bool ff = !menu_plays_attract && ks[SDL_SCANCODE_TAB];
			const uint64_t now_ns = SDL_GetTicksNS();
			// testing: M1_STEP_HZ=n steps the game's clock 1/n s a pass, whatever the time the pass took (with
			// M1_HIDDEN, M1_HZ high and M1_CAPTURE: every in-between picture, on a machine too slow to keep up)
			static const double fixed_dt = getenv("M1_STEP_HZ") ? 1.0 / atof(getenv("M1_STEP_HZ")) : 0;
			double dt = fixed_dt > 0 ? fixed_dt : double(now_ns - clock_t) / 1e9;
			// Sleep and long suspensions are not game time. Reset the pacing filters too: feeding
			// the gap into their averages can keep the game accelerated long after waking.
			if (fixed_dt == 0 && dt > 0.5) {
				static int told = 0;
				if (told++ < 5) fprintf(stderr, "clock: a %.1f s gap (sleep or a stall) not run as game time\n", dt);
				resume_clock(true);
				pass_avg = screen_hz_now > 0 ? 1.0 / screen_hz_now : 0;
				dt = 1.0 / FRAME_HZ;
			}
			clock_t = now_ns;
			{   // (even steps: above, at frame_clock)
				static const bool no_even = getenv("M1_NO_EVEN_PACE") != nullptr;
				pass_avg += (dt - pass_avg) * 0.05;
				const double per = pass_avg * screen_hz_now, whole = std::round(per);
				const bool unseen_now = SDL_GetWindowFlags(win) & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_OCCLUDED);
				if (!no_even && fixed_dt == 0 && m.smooth() && !hidden && !unseen_now && vsync_now && screen_hz_now > 0 &&
					whole >= 1 && std::fabs(per - whole) < 0.12) {
					const double unit = 1.0 / screen_hz_now, step = std::max(1.0, std::round(dt * screen_hz_now)) * unit;
					even_real += dt;
					const double behind = even_real - even_shown;
					dt = std::fabs(behind - step) > 2 * unit ? behind : step + (behind - step) * 0.1;
					dt = std::max(0.0, dt);
					even_shown += dt;
					if (even_shown > 1e6) { even_real -= even_shown; even_shown = 0; }   // (kept small)
				} else even_real = even_shown = 0;
			}
			picture_budget = std::min(2.0, picture_budget + dt * cfg.fps);
			picture_due = picture_budget >= 1.0 - 1e-6;
			if (picture_due) picture_budget = std::max(0.0, picture_budget - std::floor(picture_budget + 1e-6));
			double rate = FRAME_HZ;
			int low = 0;                         // frames the sound needs at once (it's nearly run dry)
			bool sound_full = false;             // over 300 ms queued: no frames run this pass
			if (audio && !ff && !menu_plays_attract) {
				const int q = SDL_GetAudioStreamQueued(audio.get());
				// a sound device that stopped taking data without going away, or takes it slower than
				// the 1% trim can follow (Wine's on a Mac: 5%): the queue would grow without end, the
				// sound ever further behind the picture. Over 300 ms queued, the game waits for the
				// sound (as v1.1.6 always did), so the two stay together.
				if (q > frame_bytes * int(FRAME_HZ * 0.3)) {
					static int told = 0;
					if (told++ == 0) fprintf(stderr, "sound: %d ms queued (the device is slow or stalled): the game waits for it\n", int(q * 1000.0 / (frame_bytes * FRAME_HZ)));
					sound_full = true;
				}
				queue_avg += (q - queue_avg) * std::min(1.0, dt / 0.5);
				rate *= 1 - std::clamp((queue_avg / frame_bytes - QUEUED) * 0.005, -0.01, 0.01);
				if (q < frame_bytes * 3 / 2) low = int(std::ceil(QUEUED - double(q) / frame_bytes));
			}
			frame_clock += dt * rate;
			m.set_attract_menu_open(menu.is_open() && menu_plays_attract);
			m.set_parts_mode(on_gpu());
#ifdef __ANDROID__
			const bool arcade_parts = !m.smooth() &&
				on_gpu() && m.gpu3d_on() && m.gpu3d_target();
			if (arcade_parts) g3_prepare();
			m.set_arcade_parts_mode(arcade_parts && m.gpu3d_target());
			// Only the last frame of a pass that reaches the next arcade picture can be shown: the
			// others aren't drawn (in Wing War's busiest attract scenes, drawing every board tick
			// took longer than the tick itself).
			const bool arcade_skip = !m.smooth();
			m.set_arcade_skip_mode(arcade_skip);
#else
			const bool arcade_skip = false;
#endif
			int due = int(int64_t(std::floor(frame_clock)) - game_run);
			// A pass that came late (a scene change's work, the machine busy elsewhere) doesn't run
			// the time it lost as frames back to back: that made the game, and smooth motion's
			// pictures, race to catch up (a 50 ms pass ran 3 frames in one, the next picture three
			// frames on). No more frames a pass than the screen's pace runs (one at 120 Hz, two at 60
			// or 50, more under an FPS limit); the rest of the lost time is dropped and the clock
			// carries on from there, its fraction kept, so the pictures go on at their pace. The
			// sound's slack (QUEUED frames) covers it, and the 1% trim makes it up.
			dt_avg += (std::min(dt, 0.1) - dt_avg) * 0.05;
			const int pace = std::max(1, int(std::ceil(dt_avg * rate + 0.25)));
			if (due > pace) {
				frame_clock = double(game_run + pace) + (frame_clock - std::floor(frame_clock));
				due = pace;
			}
			// The sound about to run dry: a frame more at most, and no more than its slack (QUEUED
			// frames) ahead of the clock, won back at the trim's 1%. A device that takes data faster than
			// it plays (macOS's for a second or two after waking from sleep, after its stall) otherwise
			// ran the game at three times its speed while it did: each frame for it moved the clock on.
			sound_lead = std::max(0.0, sound_lead - dt * rate * 0.01);
			if (const int want = std::min(low, pace + 1); want > due) {
				const int extra = std::min(want - std::max(due, 0), std::max(0, int(QUEUED - sound_lead)));
				due = std::max(due, 0) + extra;
				sound_lead += extra;
			}
			if (due > 0) frame_clock = std::max(frame_clock, double(game_run + due));
			due = std::max(due, 0);
			if (ff) { due = 8; frame_clock = double(game_run + due); }
			else if (sound_full) due = 0;   // (the clock stops at the next frame, below)
			const uint64_t t0 = SDL_GetTicksNS();
			display_trace.log("simulation begin", win);
			if (due) {
				android_frame_trace simulation("M1 synchronous simulation");
				for (int i = 0; i < due; i++) {
					if (!frame_inputs()) break;
					if (arcade_skip) m.set_arcade_draw_next(i == due - 1 && game_run + 1 >= arcade_next_picture);
					if (auto *replay = game_part.replay()) replay->begin_race_record_frame();
					m.run_frame();
					if (!after_frame(ff)) break;
				}
				m.set_arcade_draw_next(true);
			}
			display_trace.log("simulation returned; picture preparation begin", win);
			frame_clock = std::min(frame_clock, double(game_run) + 0.999);   // (frames not run: the menu opened, a restart)
			if (curtain_on_gpu) { show_target = in_texture = true; tp.kind = 'F'; }
			tp.due = due;
			// testing: M1_TEST_LOAD, a slow start (the governor's tests)
			if (test_load_ms > 0 && due && started_at && SDL_GetTicksNS() < started_at + uint64_t(test_load_s * 1e9))
				for (const uint64_t until = SDL_GetTicksNS() + uint64_t(test_load_ms * 1e6 * due * cfg.scale * cfg.scale / 9); SDL_GetTicksNS() < until;) {}
			if (due) tp.emu = SDL_GetTicksNS() - t0;
			if (due) {
				perf.emu += SDL_GetTicksNS() - t0;
				perf.work += SDL_GetTicksNS() - t0;
				perf.emu_max = std::max(perf.emu_max, SDL_GetTicksNS() - t0);
			}
			// smooth motion: the picture for this moment of the screen, between the last two game
			// frames. The sound's playback is the steady clock: the newest frame minus what's still queued.
			// The selected frame rate caps pictures, not the game's logic or audio clock.
			// a stage's sky scaled on its threads and done, not yet in use: a band of it to the GPU
			if (on_gpu()) {
				model1::gpu_image pending;
				if (m.sky_pending(pending)) {
					android_frame_trace preload("M1 sky preload");
					const uint64_t tq = SDL_GetTicksNS();
					gc.preload(pending);
					tp.upload += SDL_GetTicksNS() - tq;
				}
			}
			const bool unseen = SDL_GetWindowFlags(win) & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_OCCLUDED);
			double &screen_hz = screen_hz_now;
			bool &vsync_on = vsync_now;
			{ static uint64_t hz_t = 0;
			  if (SDL_GetTicksNS() - hz_t > 1000000000ull) {
				  hz_t = SDL_GetTicksNS();
				  if (const SDL_DisplayMode *dm = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(win))) screen_hz = dm->refresh_rate;
				  int v = 0;
				  vsync_on = SDL_GetRenderVSync(ren, &v) && v != 0;
			  } }
			if (m.smooth() && !sync.holding() && !unseen && picture_due) {
				android_frame_trace prepare("M1 picture preparation");
				const double now = double(m.frame_number() - 1) + std::clamp(frame_clock - double(game_run), 0.0, 1.0);
				const uint64_t tr = SDL_GetTicksNS();
				const uint64_t screen_before = force_frame_timings ? m.m_work.screen_ns : 0;
				const uint64_t scene_3d_before = force_frame_timings ? m.m_work.scene_3d_ns : 0;
				auto scene_timing = [&] {
					if (!force_frame_timings) return;
					const uint64_t screen = m.m_work.screen_ns - screen_before;
					const uint64_t scene_3d = m.m_work.scene_3d_ns - scene_3d_before;
					perf.scene_3d.add(scene_3d);
					perf.scene_screen_other.add(screen - scene_3d);
					// SDL and the machine use separate monotonic clocks.
					perf.scene_outside_screen.add(tp.draw - std::min(tp.draw, screen));
				};
				const double t = std::min(now, double(m.frame_number()));
				tp.now = t;
				tp.kind = 'N';
				if (on_gpu()) {
					{   // (not with this picture checked against the CPU's: that draws it again, from the game's state)
						const int next = gpu_pictures + 1;
						const bool checked = (gpu_verified < 3 && (next - gpu_check_from == (gpu_verified == 0 ? 1 : gpu_verified == 1 ? 60 : 600) || gpu_recheck)) ||
							(gpu_2d && gpu_check && next % gpu_check == 0);
						if (!no_early_frame && !hud_benchmark && !recording && !capturing && !checked && ahead_due() && read_frame_inputs()) {
							inputs_early = true;
							hide_early = game_part.hide_frame();
							m.machine_free = [&] { ahead_early = true; start_ahead(true); };
						}
					}
					const int r = [&] {
						android_frame_trace scene("M1 prepare scene");
						g3_prepare();
#if defined(__ANDROID__) && defined(M1_ALWAYS_FRAME_TIMINGS)
						if (benchmark_worker_4_7 && ATrace_isEnabled()) {
							model1::geometry_counts counts;
							m.benchmark_geometry = &counts;
							const int result = m.render_parts(t, parts);
							m.benchmark_geometry = nullptr;
							char name[128];
							snprintf(name, sizeof name, "M1 geometry t=%.6f o=%llu f=%llu d=%llu q=%llu clip=%llu spans=%llu rows=%llu",
								t, (unsigned long long)counts.objects, (unsigned long long)counts.faces,
								(unsigned long long)counts.direct_faces, (unsigned long long)counts.quads,
								(unsigned long long)counts.clip_crossings, (unsigned long long)counts.spans,
								(unsigned long long)counts.rows);
							android_frame_trace geometry(name);
							return result;
						}
#endif
						return m.render_parts(t, parts);
					}();
					m.machine_free = nullptr;
					const uint64_t tc = SDL_GetTicksNS();
					tp.draw = tc - tr;
					scene_timing();
					if (r == 0) tp.kind = 'C';
					else if (r == 2) tp.kind = 'W';
					const bool composed = r == 1 && [&] {
						android_frame_trace compose("M1 prepare composition");
						return gc.draw(parts, m.frame_w(), m.frame_h(), m.render_scale() > 1 ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST) &&
							(aa_now() == 1 || gc.resolve(aa_now(), shown_w(), shown_h()));
					}();
					if (r == 1) tp.compose = SDL_GetTicksNS() - tc;
					if (composed) {
						show_target = in_texture = true;
						++gpu_pictures;
						if (!hud_benchmark && gpu_verified < 3 && (gpu_pictures - gpu_check_from == (gpu_verified == 0 ? 1 : gpu_verified == 1 ? 60 : 600) || gpu_recheck)) {
							if (!gpu_recheck) gpu_verified++;
							std::vector<uint32_t> back;
							const size_t px = size_t(m.frame_w()) * m.frame_h();
							const bool read = gc.read(back) && back.size() == px;
							m.redraw();
							picture_diff d = read ? compare(back, m.frame().data(), px, parts.d3_target >= 0) : picture_diff{};
							if (read && d.n && !d.wrong)
								fprintf(stderr, "the GPU's picture %d: %lld of %d x %d pixels differ by rounding (%lld by more than 8, colours by %d at most): kept on the GPU\n",
										gpu_pictures, d.n, m.frame_w(), m.frame_h(), d.big, d.most);
							if (read && d.wrong) {
								// both pictures beside the log, for a report (the first time only)
								if (!gpu_dumped) {
									gpu_dumped = true;
									write_png((dir + "/gpu_check_gpu.png").c_str(), back.data(), m.frame_w(), m.frame_h());
									write_png((dir + "/gpu_check_cpu.png").c_str(), m.frame().data(), m.frame_w(), m.frame_h());
								}
								// one picture off (a moment caught mid-change) isn't the GPU being wrong: the
								// next two are checked too, and only the three together send it to the CPU
								if (gpu_recheck < 2) {
									fprintf(stderr, "the GPU's picture %d differs from the CPU's (%lld of %d x %d pixels, %lld by more than 8, colours by %d at most): checking the next\n",
											gpu_pictures, d.n, m.frame_w(), m.frame_h(), d.big, d.most);
									gpu_recheck++;
									d.wrong = false;
								}
							} else if (read)
								gpu_recheck = 0;
							if (!read || d.wrong) {   // the CPU's picture, from now on
								if (read) fprintf(stderr, "pictures drawn on the CPU from now on: the GPU's picture %d differs from the CPU's (%lld of %d x %d pixels, %lld by more than 8, colours by %d at most)\n",
												  gpu_pictures, d.n, m.frame_w(), m.frame_h(), d.big, d.most);
								else fprintf(stderr, "pictures drawn on the CPU from now on: the GPU's picture %d couldn't be read back\n", gpu_pictures);
								if (cfg.renderer3d != 0) on_cpu_because(read ? "the GPU put the pictures together wrongly here" : "the GPU's pictures couldn't be read back here", NEXT);
								gpu_2d = false;
								m.set_gpu_edge(false);
								gc.reset();
								show_target = in_texture = false;
							}
						}
						if (gpu_2d && gpu_check && gpu_pictures % gpu_check == 0) {   // the CPU's picture of the same moment
							std::vector<uint32_t> back;
							if (gc.read(back)) {
								m.redraw();
								const long long n = back.size() == size_t(m.frame_w()) * m.frame_h() ? compare(back, m.frame().data(), back.size(), parts.d3_target >= 0).n : -1;
								gpu_checked++;
								if (n) fprintf(stderr, "gpu check: picture %d: %lld pixels differ (frame %llu, moment %.4f)\n", gpu_pictures, n, (unsigned long long)m.frame_number(), t);
								if (n && getenv("M1_GPU_CHECK_DUMP")) {   // testing: both pictures
									char path[512];
									snprintf(path, sizeof path, "%s/gpu_%d.png", getenv("M1_GPU_CHECK_DUMP"), gpu_pictures);
									write_png(path, back.data(), m.frame_w(), m.frame_h());
									snprintf(path, sizeof path, "%s/cpu_%d.png", getenv("M1_GPU_CHECK_DUMP"), gpu_pictures);
									write_png(path, m.frame().data(), m.frame_w(), m.frame_h());
								}
								gpu_differ += n != 0;
							}
						}
					} else if (r == 0) in_texture = cut_hold = true;   // (a cut's hold: the picture on show stays)
					else if (r == 1) {                        // the GPU failed: drawn whole, and at this scale from now on
						fprintf(stderr, "pictures drawn on the CPU at %dx: the GPU couldn't put them together (%s)\n", m.render_scale(), SDL_GetError());
						gpu_failed.insert(m.render_scale());
						if (cfg.renderer3d != 0) on_cpu_because("the GPU couldn't put the pictures together at this size", m.render_scale() > 1 ? "A lower Display > Render scale puts it back on the GPU." : NEXT);
						gc.reset();
						if (ahead_early) gt.wait();   // (drawn from the game's state: the frame begun stops first)
						m.redraw();
					}
				} else {
					if (!m.render_smooth(t)) { tp.kind = 'C'; cut_hold = true; }
					tp.draw = SDL_GetTicksNS() - tr;
					scene_timing();
				}
				const uint64_t prep_ns = SDL_GetTicksNS() - tr;
#ifdef __ANDROID__
				if (__builtin_available(android 33, *)) {
					if (render_hint) {
						int error = 0;
						if (cfg.fps != render_hint_fps) {
							error = APerformanceHint_updateTargetWorkDuration(render_hint.get(),
								1000000000LL / cfg.fps);
							if (!error) {
								render_hint_fps = cfg.fps;
								fprintf(stderr, "%s performance hint: target updated to %d FPS\n", hint_name, render_hint_fps);
							}
						}
						if (!error)
							error = APerformanceHint_reportActualWorkDuration(render_hint.get(), prep_ns);
						if (error) {
							if (benchmark_hint_required) {
								fprintf(stderr, "HUD benchmark render hint: report failed (%d)\n", error);
								return 1;
							}
							fprintf(stderr, "%s performance hint: update/report failed (%d); disabling session\n", hint_name, error);
							render_hint.reset();
						} else {
							++render_hint_reports;
						}
					}
				}
#endif
				perf.present += prep_ns;
				perf.work += prep_ns;
				if (force_frame_timings) {
					perf.prep.add(prep_ns);
					perf.scene.add(tp.draw);
					perf.compose.add(tp.compose);
					perf.prep_other.add(prep_ns - tp.draw - tp.compose);
				}
				show_frame = true;
				auto_tick();
			}
		}
		if (!m.smooth() && !paused && (!menu.is_open() || menu_plays_attract)) {
			// Arcade motion advances every two board ticks, not on a separate 30 Hz clock.
			picture_due = game_run >= arcade_next_picture;
			show_frame = picture_due && arcade_picture_pending && !sync.holding();
			if (show_frame) {
				arcade_picture_pending = false;
				arcade_next_picture = game_run + 2 - game_run % 2;
				if (const auto *arcade_parts = m.arcade_parts()) {
					const bool composed = on_gpu() &&
						gc.draw(*arcade_parts, m.frame_w(), m.frame_h(),
							m.render_scale() > 1 ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST) &&
						(aa_now() == 1 || gc.resolve(aa_now(), shown_w(), shown_h()));
					if (composed) {
						show_target = in_texture = true;
					} else {
						fprintf(stderr, "arcade picture composition failed at %dx (%s); drawing whole pictures at this scale\n",
							m.render_scale(), SDL_GetError());
						gpu_failed.insert(m.render_scale());
						if (cfg.renderer3d != 0)
							on_cpu_because("the GPU couldn't put the pictures together at this size",
								m.render_scale() > 1 ? "A lower Display > Render scale puts it back on the GPU." : NEXT);
						gc.reset();
						m.redraw();
					}
				}
			}
		}
		const uint64_t t1 = SDL_GetTicksNS();
		const bool show_frame_was_new = show_frame && !paused && (!menu.is_open() || menu_plays_attract);
		display_trace.log("picture preparation returned", win);
		if (race_replay_active && !race_replay_player->seeking() && !replay_composed && !replay_held) {
			if (!m.copy_picture_from(*race_replay_machine)) {
				stop_race_replay();
			} else {
				show_frame = true;
				show_target = in_texture = false;
				cut_hold = false;
			}
		}
		if (show_frame && !in_texture) {
			const uint64_t tu = SDL_GetTicksNS();
			display_trace.log("texture upload begin", win);
			upload();
			display_trace.log("texture upload returned", win);
			perf.work += SDL_GetTicksNS() - tu;
			tp.upload = SDL_GetTicksNS() - tu;
			if (tp.kind == 'S') tp.kind = 'F';
		}
		// the FPS (Display > Show FPS): new pictures shown, counted over half a second
		{
			static int shown = 0;
			static uint64_t since = SDL_GetTicksNS();
			if (show_frame_was_new) perf.shown++;
			// the counter: pictures shown a second, where a picture held on purpose (a scene change
			// held until it's whole, a camera cut's hold) counts as shown: the screen kept its pace,
			// and counting it as missed showed a drop to 80-odd at every scene change
			if (show_frame_was_new || (picture_due && !paused && (!menu.is_open() || menu_plays_attract) &&
				(sync.holding() || cut_hold))) shown++;
			static const char *cap = getenv("M1_CAPTURE");
			static int captured = 0;
			if (cap && show_frame_was_new && g_plan_i >= g_rec_from && g_plan_i < g_rec_to) {
				char path[512];
				snprintf(path, sizeof path, "%s/%05d.png", cap, captured++);
				if (const auto *picture = saved_frame()) {
					write_png(path, picture, shown_w(), shown_h());
					fprintf(stderr, "CAP %d frame %zu\n", captured - 1, g_plan_i);
				}
			}
			if (cap && g_rec_to != SIZE_MAX && g_plan_i >= g_rec_to) running = false;
			const uint64_t now = SDL_GetTicksNS();
			// (the pictures or the 3D on the CPU with the setting not CPU: why, on screen once)
			if (cpu_why_new) {
				cpu_why_new = false;
				menu.toast("Drawing on the CPU: " + cpu_why, 12);
				fprintf(stderr, "the notice: Drawing on the CPU: %s\n", cpu_why.c_str());   // (in the log too: what the player was told)
			}
			if (now - since >= 500000000) {
				menu.set_fps(cfg.show_fps ? std::to_string(int(std::lround(shown * 1e9 / double(now - since)))) + " FPS" : "");
				shown = 0; since = now;
			}
		}
		// otherwise only when there is a new picture; a still one (paused, the menu) is uploaded once,
		// and again only when it's redrawn, not every refresh
		{
			static bool was_stopped = false;
			const bool stopped = paused || (menu.is_open() && !menu_plays_attract);
			if (stopped != was_stopped) still_dirty = true;
			// stopped in a held scene change: the picture to keep is the one on screen, not the
			// scene being built that was drawn to look at
			if (stopped && !was_stopped && m.frame_unshown()) m.redraw();
			was_stopped = stopped;
			show_frame = stopped && still_dirty;
			if (show_frame) still_dirty = false;
		}
		if (recorder.active()) show_frame = true;
		bool status_ready = true;
		if (!menu.ready()) menu.clear_replay_inputs();
		else if (race_replay_active) {
			status_ready = menu.set_replay_progress(
				race_replay::progress_fraction(race_replay_player->position(), race_replay_player->length(), race_session->clock()),
				race_replay::speed_label(race_session->clock().speed()),
				race_replay::elapsed_label(race_replay_player->position(), race_replay_player->length(), race_session->clock(), FRAME_HZ),
				race_replay::duration_label(race_replay_player->length(), FRAME_HZ));
			const double position = double(race_replay_player->position()) + race_session->clock().presentation_offset();
			const auto *input = race_replay_player->analog_input_at(position);
			if (input) {
				const auto values = race_session->input_indicators(*input);
				if (values)
					status_ready = menu.set_replay_inputs((*values)[0], (*values)[1], (*values)[2]) && status_ready;
				else menu.clear_replay_inputs();
			} else status_ready = false;
		} else {
			menu.clear_replay_inputs();
			status_ready = menu.set_notice(paused && game_ctx.race_replay_enabled ? "Paused" : "", false,
				paused && game_ctx.race_replay_enabled ? game_menu::notice_style::notification : game_menu::notice_style::banner);
		}
		if (!status_ready) {
			fprintf(stderr, "replay: session status notice unavailable\n");
			return 1;
		}
		menu.set_picture_aspect(shape_now);
		SDL_FRect replay_viewport{};
		const bool menu_pass = menu.ready() && menu.is_open();
		const bool fps_pass = menu.ready() && menu.fps_visible();
		if ((race_replay_active || menu_pass || fps_pass) && !SDL_GetRenderLogicalPresentationRect(ren, &replay_viewport)) {
			fprintf(stderr, "overlay: could not get the game picture bounds: %s\n", SDL_GetError());
			return 1;
		}
		const bool replay_hud_pass = race_replay_active && menu.ready() && !menu.is_open() && menu.replay_inputs_enabled();
		const bool effects_pass = replay_hud_pass || fps_pass || (menu.ready() && menu.toast_visible());
		crt_on = cfg.crt_colours || cfg.brightness != 100 || cfg.gamma != 100;
		const bool composite_replay = (effects_pass || menu_pass) && crt_on;
		display_trace.log("clear begin", win);
		SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
		SDL_RenderClear(ren);
		display_trace.log("clear returned; picture/filter draw begin", win);
		if (composite_replay && !screen_picture.begin(ren)) {
			fprintf(stderr, "replay: could not begin picture composition: %s\n", SDL_GetError());
			return 1;
		}
		// A game can suppress a transition without hiding the host menu.
		SDL_Texture *picture = show_target ? (aa_now() > 1 && gc.resolved() ? gc.resolved() : gc.target()) : tex;
		if (!(hide_early >= 0 ? hide_early != 0 : game_part.hide_frame()) &&
			!(composite_replay ? SDL_RenderTexture(ren, picture, nullptr, nullptr) :
				crt_paint.draw(ren, picture, nullptr, cfg.crt_colours, cfg.brightness, cfg.gamma))) {
			fprintf(stderr, "CRT colours: picture draw failed: %s\n", SDL_GetError());
			return 1;
		}
		if (effects_pass) menu.render(race_replay_active ? &replay_viewport : nullptr, game_menu::render_layer::effects);
		else if (menu_pass) menu.render(race_replay_active ? &replay_viewport : nullptr);
		if (composite_replay && !screen_picture.finish(ren, replay_viewport, crt_paint,
			cfg.crt_colours, cfg.brightness, cfg.gamma)) {
			fprintf(stderr, "replay: could not finish picture composition: %s\n", SDL_GetError());
			return 1;
		}
		draw_filter();
		display_trace.log("picture/filter draw returned; menu render begin", win);
		if (!menu_pass)
			menu.render(race_replay_active ? &replay_viewport : nullptr,
				effects_pass ? game_menu::render_layer::other : game_menu::render_layer::all);
		display_trace.log("menu render returned", win);
		for (uint64_t i = 0; i < record_frames_due && recorder.active(); i++) {
			if (!recorder.write_frame(ren)) {
				fprintf(stderr, "record: %s\n", recorder.error().c_str());
				record_failed = true;
				running = false;
				recorder.finish();
				break;
			}
			recorded_frames++;
			if (paused || menu.is_open()) recorded_stopped_frames++;
		}
		if (recorder.active() && (paused || menu.is_open())) {
			const uint64_t silence_to = recorded_stopped_frames * 44100 / record_fps;
			if (silence_to > recorded_silent_samples &&
				!recorder.write_silence(silence_to - recorded_silent_samples)) {
				fprintf(stderr, "record: %s\n", recorder.error().c_str());
				record_failed = true;
				running = false;
				recorder.finish();
			} else recorded_silent_samples = silence_to;
		}
		static const int shot_at = getenv("M1_SHOT_AT") ? atoi(getenv("M1_SHOT_AT")) : -1;   // testing: the window at that pass too
		if ((quit_after >= 0 && frames_run == quit_after) || (shot_at >= 0 && frames_run == shot_at)) {
			int lw, lh;
			SDL_RendererLogicalPresentation mode;
			SDL_GetRenderLogicalPresentation(ren, &lw, &lh, &mode);
			SDL_SetRenderLogicalPresentation(ren, 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED);
			if (SDL_Surface *shot = SDL_RenderReadPixels(ren, nullptr)) {
				if (SDL_Surface *x = SDL_ConvertSurface(shot, SDL_PIXELFORMAT_XRGB8888)) {
					std::vector<uint32_t> px(size_t(x->w) * x->h);
					for (int y = 0; y < x->h; y++) memcpy(&px[size_t(y) * x->w], (uint8_t *)x->pixels + y * x->pitch, x->w * 4);
					write_png(frames_run == shot_at ? "build/host_window_at.png" : "build/host_window.png", px.data(), x->w, x->h);
					SDL_DestroySurface(x);
				}
				SDL_DestroySurface(shot);
			}
			SDL_SetRenderLogicalPresentation(ren, lw, lh, mode);
		}
		// a pass whose picture stays on purpose (a held scene change, a camera cut's hold): not one
		// the governor counts as missed
		if (!paused && (!menu.is_open() || menu_plays_attract) && (sync.holding() || cut_hold)) perf.held++;
		// the next frame, if it'll be due by the next refresh, run while this present waits
		bool ahead = ahead_early;
		if (!ahead && inputs_early && running) {   // (read for a start mid-picture that didn't come: not read again)
			apply_frame_inputs();
			start_ahead(false);
			ahead = true;
		} else if (!ahead && !inputs_early && ahead_due() && frame_inputs()) {
			start_ahead(false);
			ahead = true;
		}
		display_trace.log("SDL_RenderPresent begin", win);
		const uint64_t present_begin = force_frame_timings ? SDL_GetTicksNS() : 0;
		const bool presented = [&] {
			android_frame_trace present(show_frame_was_new ? "M1 present new picture" : "M1 present without new picture");
			return SDL_RenderPresent(ren);
		}();
		if (force_frame_timings) {
			perf.render_present.add(SDL_GetTicksNS() - present_begin);
			perf.pre_present.add(present_begin - t1);
		}
		if (presented && show_frame_was_new) {
			android_frame_trace picture("M1 new picture submitted");
		}
		if (!presented)
			fprintf(stderr, "display: SDL_RenderPresent failed: %s\n", SDL_GetError());
		wait_for_gpu_when_unseen(ren, win);
		display_trace.log("SDL_RenderPresent returned", win);
		display_trace.presented();
		{   // (VF3's pace log: a pass over 1.5 refreshes, by what it ran)
			const double refresh = screen_hz_now > 0 ? 1e9 / screen_hz_now : 8333333.0;
			if (double(SDL_GetTicksNS() - pass_t) > 1.5 * refresh) {
				if (tp.due) perf.long_frame++; else if (tp.kind == 'N' || tp.kind == 'W') perf.long_picture++; else perf.long_other++;
			}
		}
		if (ahead) {
			perf.ahead++;
			if (ahead_early) perf.early++;
			const uint64_t wait_begin = force_frame_timings ? SDL_GetTicksNS() : 0;
			{
				android_frame_trace wait("M1 game-thread handoff");
				gt.wait();
			}
			const uint64_t wait_end = SDL_GetTicksNS();
			if (force_frame_timings) perf.game_wait.add(wait_end - wait_begin);
			perf.emu += ahead_ns;
			perf.emu_max = std::max(perf.emu_max, ahead_ns);
			m.finish_capture();
			curtain = false;
			curtain_on_gpu = false;
			after_frame(false);
			carried_curtain = curtain;
			carried_on_gpu = curtain_on_gpu;
		}
		if (trace) {
			const bool stopped = paused || (menu.is_open() && !menu_plays_attract);
			if (stopped) tp.kind = 'X';
			else if (sync.holding() && tp.kind == 'S') tp.kind = 'H';
			tp.present = SDL_GetTicksNS() - t1;
			model1::work_trace &w = m.m_work;
			unsigned gf[6] = {};
			game_part.trace_fields(gf);
			float sa, place[3]; int s0, s1;
			m.smooth_state(sa, s0, s1, place);
			fprintf(trace, "%lld %.3f %d %llu %.3f %.3f %.3f %.3f %.3f %c %.4f %d %d %.3f %d %.3f %d %.3f %d %.3f %d %d %llu %d %u %u %u %u %u %u %d %u %.4f %d %d %.3f %.3f %.3f %.3f %.1f\n",
					(long long)pass, (pass_t - trace_t0) / 1e6, tp.due, (unsigned long long)m.frame_number(), tp.emu / 1e6, tp.draw / 1e6,
					tp.compose / 1e6, tp.upload / 1e6, tp.present / 1e6, tp.kind, tp.now, int(sync.holding()), w.tiles_full, w.tiles_ns / 1e6,
					w.layers, w.layers_ns / 1e6, w.sky_build, w.sky_build_ns / 1e6, w.sky_scale, w.sky_scale_ns / 1e6, w.padded, gc.made,
					(unsigned long long)(gc.uploaded / 1000), int(stopped), gf[0], gf[1], gf[2], gf[3],
					gf[4], gf[5], int(m.frame_quads()), unsigned(m.game_mode()), sa, s0, s1, place[0], place[1], place[2], w.edge_ns / 1e6,
					audio ? SDL_GetAudioStreamQueued(audio.get()) * 1000.0 / (frame_bytes * FRAME_HZ) : 0.0);
			w = model1::work_trace{};
			gc.made = 0; gc.uploaded = 0;
		}
		// Without vsync (forced off, or a minimised window) present returns at once: don't spin a core.
		{ static uint64_t pass = SDL_GetTicksNS(); const uint64_t t = SDL_GetTicksNS();
		  if (!hidden && t - pass < 2000000) {
			  android_frame_trace pacing("M1 minimum pass delay");
			  SDL_DelayNS(2000000 - (t - pass));
		  }
		  pass = SDL_GetTicksNS(); }
		if (hidden) {                // tests: a hidden window may not wait for the screen; pace as 120 Hz (M1_HZ=n: n Hz)
			static uint64_t next = SDL_GetTicksNS();
			static const uint64_t period = uint64_t(1e9 / (getenv("M1_HZ") ? atof(getenv("M1_HZ")) : 120.0));
			next += period;
			const uint64_t t = SDL_GetTicksNS();
			if (next > t) {
				android_frame_trace pacing("M1 hidden pacing delay");
				SDL_DelayNS(next - t);
			} else next = t;
		}
		if (focus_checks > 0 && !hidden) {
			const bool ours = SDL_GetKeyboardFocus() == win;
			if (--focus_checks % 30 == 0 && !ours) SDL_RaiseWindow(win);
			if (focus_checks == 0 || ours) {
				static bool told = false;
				if (!told) { told = true; fprintf(stderr, "keyboard: %s\n", ours ? "ours" : "not ours (click the window)"); }
				if (ours) focus_checks = 0;
			}
		}
		perf.present += SDL_GetTicksNS() - t1;
		// The game's backup (rankings, operator settings) saved within a minute of changing, so a
		// crash, a force quit or the Deck's power button loses at most that (every 3 s before: the
		// arcade's bookkeeping changes it in play, so it was written that often; and at quit as ever)
		if (quit_after < 0 && !replay_mode && !hud_benchmark) {
			static uint64_t next_check = SDL_GetTicksNS() + 60000000000ull;
			if (SDL_GetTicksNS() >= next_check) {
				next_check = SDL_GetTicksNS() + 60000000000ull;
				const uint64_t h = backup_hash();
				if (h != saved_hash) {
					saver.put(nv_path, m.nvram().data(), m.nvram().size());
					saver.put(ee_path, m.eeprom(), model1::EEPROM_SIZE);
					saved_hash = h;
				}
				save_rank_names(false);
				for (const auto &extra : game_part.additional_saves())
					saver.put(dir + "/" + extra.name, extra.data.data(), extra.data.size());
			}
		}
		if (++perf.frames == 120) {
			if (perf.show) {
#if defined(__ANDROID__) && defined(M1_ALWAYS_FRAME_TIMINGS)
				timespec window_end{};
				const bool have_window_end = clock_gettime(CLOCK_BOOTTIME, &window_end) == 0;
#endif
				char t[200];
				const double secs = double(SDL_GetTicksNS() - perf.since) / 1e9;
				snprintf(t, sizeof t, "%s  %dx  %.0f passes/s  %.0f shown/s  load %.0f%%  game %.1f ms/frame (max %.1f)  picture %.1f ms  sound dropouts %d",
						 host_window_title(),
						 cfg.scale, 120 / secs, perf.shown / secs, perf.work / (secs * 1e7), perf.emu / (secs * FRAME_HZ) / 1e6, perf.emu_max / 1e6,
						 perf.present / 120e6, perf.starved);
				SDL_SetWindowTitle(win, t);
				fprintf(stderr, "%s\n", t);
				if (force_frame_timings) {
					const double ns_per_ms_window = perf.frames * 1e6;
					fprintf(stderr, "frame phases (avg/max ms per pass): picture prep %.2f/%.2f "
						"(scene %.2f/%.2f, composition %.2f/%.2f, other %.2f/%.2f), pre-present %.2f/%.2f, "
						"SDL_RenderPresent %.2f/%.2f, game-thread wait %.2f/%.2f (%d queued, %d mid-picture)\n",
						perf.prep.total / ns_per_ms_window, perf.prep.peak / 1e6,
						perf.scene.total / ns_per_ms_window, perf.scene.peak / 1e6,
						perf.compose.total / ns_per_ms_window, perf.compose.peak / 1e6,
						perf.prep_other.total / ns_per_ms_window, perf.prep_other.peak / 1e6,
						perf.pre_present.total / ns_per_ms_window, perf.pre_present.peak / 1e6,
						perf.render_present.total / ns_per_ms_window, perf.render_present.peak / 1e6,
						perf.game_wait.total / ns_per_ms_window, perf.game_wait.peak / 1e6, perf.ahead, perf.early);
					fprintf(stderr, "scene phases (avg/max ms per pass): 3D path %.2f/%.2f, "
						"other screen work %.2f/%.2f, outside screen update %.2f/%.2f\n",
						perf.scene_3d.total / ns_per_ms_window, perf.scene_3d.peak / 1e6,
						perf.scene_screen_other.total / ns_per_ms_window, perf.scene_screen_other.peak / 1e6,
						perf.scene_outside_screen.total / ns_per_ms_window, perf.scene_outside_screen.peak / 1e6);
#if defined(__ANDROID__) && defined(M1_ALWAYS_FRAME_TIMINGS)
					if (have_window_end) {
						const auto end_ns = static_cast<unsigned long long>(window_end.tv_sec) * 1000000000ull + window_end.tv_nsec;
						fprintf(stderr, "timing window: boot end %llu ns, duration %.3f ms\n", end_ns, secs * 1000.0);
					}
#endif
				}
			}
			if (trace) fprintf(trace, "# pass %lld long passes: %d with a frame, %d a picture only, %d neither; frames run during the present %d\n",
							   (long long)frames_run, perf.long_frame, perf.long_picture, perf.long_other, perf.ahead);
			perf = perf_stats{ perf.show };
			perf.since = SDL_GetTicksNS();
		}

	}

	replay_save.finish();
	if (recorder.active()) {
		if (!recorder.finish()) {
			fprintf(stderr, "record: %s\n", recorder.error().c_str());
			record_failed = true;
		} else {
			fprintf(stderr, "record: finished %llu video frames in %s\n",
				(unsigned long long)recorded_frames, record_dir.c_str());
		}
	}
	if (g3) fprintf(stderr, "the 3D at the end: %llu pictures drawn by the GPU, %llu checked against the CPU's, %llu differ; %llu drawn by the CPU instead, %llu GPU errors\n",
					(unsigned long long)m.m_g3.pictures, (unsigned long long)m.m_g3.checked, (unsigned long long)m.m_g3.differ,
					(unsigned long long)m.m_g3.cpu_fallback, (unsigned long long)m.m_g3.failed);
	if (m.m_g3.handed) fprintf(stderr, "the 3D at the end: %llu of the GPU's pictures straight into the renderer's texture\n", (unsigned long long)m.m_g3.handed);
	g3_unwrap();                         // (the renderer's wraps of its textures go first)
	m.set_gpu3d(nullptr);
	g3.reset();                          // (its device goes before SDL does)
	crt_paint.release();
	screen_picture.release();
	if (gpu_check) fprintf(stderr, "gpu check: %d pictures put together on the GPU checked, %d differ\n", gpu_checked, gpu_differ);
	gc.release();                          // (its textures go before the renderer)
	save_recording("quit");
	audio.reset();
#ifdef __ANDROID__
	android_touch_shutdown();
#endif
	if (link.failed()) { SDL_Quit(); return 1; }
	if (hud_benchmark || replay_mode || (quit_after >= 0 && !getenv("M1_SAVE"))) { SDL_Quit(); return 0; }   // replay and test runs leave saves and settings alone
	game_part.keep_arcade_settings();
	saver.finish();   // (an autosave still being written, done before the last save: the same files)
	save_blob(nv_path, m.nvram().data(), m.nvram().size());
	save_blob(ee_path, m.eeprom(), model1::EEPROM_SIZE);
	save_rank_names(true);
	bool extra_saves_ok = true;
	for (const auto &extra : game_part.additional_saves())
		if (!save_blob(dir + "/" + extra.name, extra.data.data(), extra.data.size())) {
			fprintf(stderr, "couldn't save %s/%s\n", dir.c_str(), extra.name.c_str());
			extra_saves_ok = false;
		}
	if (cfg_dirty) {
		cfg.scale = m.render_scale() / aa_now();
		cfg.aspect = aspect_i;
		save_settings();
	}
	SDL_Quit();
	return record_failed || !extra_saves_ok ? 1 : 0;
}
