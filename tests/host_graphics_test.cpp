#include <SDL3/SDL.h>
#include <cassert>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <vector>

static int colour_delta = 0;
static int changed_pixels = 0;

static SDL_Surface *read_pixels(SDL_Renderer *renderer, const SDL_Rect *rect)
{
	auto *surface = SDL_RenderReadPixels(renderer, rect);
	assert(surface);
	const int count = changed_pixels < 0 ? surface->w * surface->h : changed_pixels;
	for (int i = 0; i < count; i++) {
		Uint8 r, g, b, a;
		const int x = i % surface->w, y = i / surface->w;
		assert(SDL_ReadSurfacePixel(surface, x, y, &r, &g, &b, &a));
		r = r <= 255 - colour_delta ? r + colour_delta : r - colour_delta;
		assert(SDL_WriteSurfacePixel(surface, x, y, r, g, b, a));
	}
	return surface;
}

#define SDL_RenderReadPixels read_pixels
#include "../src/host/gpu_compose.h"
#undef SDL_RenderReadPixels
#include "../src/host/cabinet_display.h"
#include "../src/host/menu.h"
#include "../src/host/png.h"
#include "../src/host/crt_colours.h"
#include <RmlUi/Core.h>
#include <filesystem>

static void crt_checks(SDL_Renderer *renderer)
{
	assert(SDL_GetGPURendererDevice(renderer));
	auto *texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_XRGB8888, SDL_TEXTUREACCESS_STATIC, 1, 1);
	assert(texture);
	const uint32_t colour = 0x00808080;
	assert(SDL_UpdateTexture(texture, nullptr, &colour, sizeof colour));
	crt::Colours paint;
	auto sample = [&](int preset, int brightness, int gamma) {
		assert(SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255));
		assert(SDL_RenderClear(renderer));
		assert(paint.draw(renderer, texture, nullptr, preset, brightness, gamma));
		assert(!paint.failed());
		auto *pixels = SDL_RenderReadPixels(renderer, nullptr);
		assert(pixels);
		Uint8 r, g, b, a;
		assert(SDL_ReadSurfacePixel(pixels, 0, 0, &r, &g, &b, &a));
		SDL_DestroySurface(pixels);
		return std::array<int, 3>{r, g, b};
	};
	const auto plain = sample(0, 100, 100);
	assert(plain[0] == 128 && plain[1] == 128 && plain[2] == 128);
	const auto dimmed = sample(0, 50, 100);
	assert(dimmed[0] >= 60 && dimmed[0] <= 70);
	assert(dimmed[0] == dimmed[1] && dimmed[1] == dimmed[2]);
	const auto gamma = sample(0, 100, 200);
	assert(gamma[0] > plain[0] && gamma[0] < 255);
	const uint32_t tinted = 0x00806040;
	assert(SDL_UpdateTexture(texture, nullptr, &tinted, sizeof tinted));
	const auto original = sample(0, 100, 100);
	for (int preset = 1; preset < crt::N_PRESETS; preset++)
		assert(sample(preset, 100, 100) != original);
	assert(sample(0, 100, 100) == original);
	paint.release();
	SDL_DestroyTexture(texture);
}

static void compose_checks(SDL_Renderer *renderer)
{
	gpu_compose compose;
	assert(compose.init(renderer));
	std::string why;
	assert(compose.self_check(why));
	colour_delta = model1::GPU_ROUNDING_COLOUR;
	changed_pixels = -1;
	assert(compose.self_check(why));
	colour_delta++;
	changed_pixels = int(model1::GPU_ROUNDING_PX);
	assert(compose.self_check(why));
	changed_pixels++;
	assert(!compose.self_check(why));
	assert(why == "65 of 36288 pixels differ from the CPU's by more than rounding");
	colour_delta = changed_pixels = 0;
	assert(compose.self_check(why));
	compose.release();
}

static void split_screen_checks()
{
	for (float aspect : {4.0f / 3, 16.0f / 9, 64.0f / 27, 32.0f / 9, 48.0f / 9}) {
		const int width = 1920, height = 1440;
		const int picture_height = int(std::lround(width / aspect));
		const int top = int(std::lround((height - width / aspect) / 2));
		for (auto layout : {cabinet_layout::side_by_side, cabinet_layout::top_bottom}) {
			for (bool above : {false, true}) {
				const auto first = cabinet_composition_viewport(layout, width, height, 0, aspect, true, above);
				const auto second = cabinet_composition_viewport(layout, width, height, 1, aspect, true, above);
				if (above) {
					const auto monitor = cabinet_composition_viewport(layout, width, height, 2, aspect, true, true);
					assert(monitor.x == 0 && monitor.y == top && monitor.w == width && monitor.h == picture_height / 2);
					assert(first.x == 0 && first.y == top + monitor.h && first.w == width / 2);
					assert(first.h == picture_height - monitor.h);
					assert(second.x == first.w && second.y == first.y && second.w == first.w && second.h == first.h);
				} else if (layout == cabinet_layout::side_by_side) {
					assert(first.x == 0 && first.y == top && first.w == width / 2 && first.h == picture_height);
					assert(second.x == first.w && second.y == top && second.w == first.w && second.h == first.h);
				} else {
					assert(first.x == 0 && first.y == top && first.w == width && first.h == picture_height / 2);
					assert(second.x == 0 && second.y == top + first.h && second.w == width && second.h == picture_height - first.h);
				}
			}
		}
		for (auto layout : {cabinet_layout::windows, cabinet_layout::side_by_side, cabinet_layout::top_bottom}) {
			const auto solo = cabinet_composition_viewport(layout, width, height, 0, aspect, false);
			assert(solo.x == 0 && solo.y == top && solo.w == width && solo.h == picture_height);
		}
	}
	const auto fitted = cabinet_composition_viewport(cabinet_layout::side_by_side, 1600, 1200, 0, 0);
	assert(fitted.x == 0 && fitted.y == 0 && fitted.w == 800 && fitted.h == 1200);
	const auto triple_display = cabinet_composition_viewport(cabinet_layout::windows, 5760, 1080, 0, 0);
	assert(triple_display.x == 0 && triple_display.y == 0 && triple_display.w == 5760 && triple_display.h == 1080);
	const auto narrow_picture = cabinet_picture_rect(fitted, 4.0f / 3);
	assert(narrow_picture.x == 0 && narrow_picture.y == 300 && narrow_picture.w == 800 && narrow_picture.h == 600);
	const auto empty = cabinet_composition_viewport(cabinet_layout::side_by_side, 0, 0, 0, 0);
	assert(empty.w == 0 && empty.h == 0);
	const auto pillarboxed = cabinet_composition_viewport(cabinet_layout::side_by_side, 1600, 900, 1, 4.0f / 3);
	assert(pillarboxed.x == 800 && pillarboxed.y == 0 && pillarboxed.w == 600 && pillarboxed.h == 900);
	const auto spectator = cabinet_composition_viewport(cabinet_layout::windows, 1600, 900, 0, 4.0f / 3);
	assert(spectator.x == 200 && spectator.y == 0 && spectator.w == 1200 && spectator.h == 900);
	for (int fps : {30, 60, 120}) {
		const Uint64 period = 1000000000ull / fps;
		const Uint64 start = 1000000000ull;
		Uint64 deadline = next_cabinet_picture(0, start, fps);
		assert(deadline == start + period);
		assert(next_cabinet_picture(deadline, start + 1, fps) == deadline);
		for (int frame = 1; frame <= fps * 10; frame++) {
			deadline = next_cabinet_picture(deadline, deadline + 700000, fps);
			assert(deadline == start + Uint64(frame + 1) * period);
		}
		const Uint64 late = deadline + 5 * period + period / 2;
		const Uint64 next = next_cabinet_picture(deadline, late, fps);
		assert(next == deadline + 6 * period);
		assert(next > late && next - late <= period);
	}
	for (double refresh_hz : {60.0, 120.0, 144.0, 165.0, 240.0}) {
		double pass_avg = 0, even_real = 0, even_shown = 0;
		double total = 0;
		for (int i = 1; i <= 600; i++) {
			const int64_t jitter = (i * 7919 % 7 - 3) * 1000000;
			const double elapsed = 1.0 / refresh_hz + jitter / 1e9;
			total += refresh_paced_elapsed(elapsed, refresh_hz, pass_avg, even_real, even_shown);
		}
		assert(std::fabs(total - 600.0 / refresh_hz) < 0.02);
		assert(std::fabs(measured_refresh_hz(pass_avg, refresh_hz) - refresh_hz) < 0.5);
		const Uint64 refresh = Uint64(std::llround(1e9 / refresh_hz));
		const Uint64 start = 1000000000ull;
		Uint64 deadline = next_cabinet_picture(0, start, 120, refresh_hz);
		assert(deadline > start);
		const long long deadline_diff = static_cast<long long>(deadline - start);
		const Uint64 picture_period = refresh_hz > 120 ? refresh : 1000000000ull / 120;
		const long long deadline_expected = static_cast<long long>(picture_period);
		assert(std::llabs(deadline_diff - deadline_expected) <= static_cast<long long>(refresh));
		const Uint64 picture = next_cabinet_picture(deadline, deadline + 1, 120, refresh_hz);
		assert(picture > deadline);
		assert(picture - deadline == picture_period);
	}
	double gsync_pass_avg = 0, gsync_even_real = 0, gsync_even_shown = 0;
	for (int i = 0; i < 600; i++) {
		const double elapsed = i % 2 ? 1.0 / 120.0 : 1.0 / 119.88;
		refresh_paced_elapsed(elapsed, 120.0, gsync_pass_avg, gsync_even_real, gsync_even_shown);
	}
	assert(std::fabs(measured_refresh_hz(gsync_pass_avg, 120.0) - 119.94) < 0.5);
	assert(std::fabs(measured_refresh_hz(1.0 / 60.0, 120.0) - 60.0) < 0.001);
	assert(measured_refresh_hz(0.25, 120.0) == 0);
	struct refresh_case { double nominal_hz, actual_hz; int fps; };
	for (const auto scenario : {
		refresh_case{60, 60, 60}, refresh_case{60, 59.94, 60},
		refresh_case{120, 120, 120}, refresh_case{120, 119.88, 120},
		refresh_case{120, 120, 60}, refresh_case{120, 60, 60},
		refresh_case{120, 60, 120}, refresh_case{144, 144, 120},
		refresh_case{144, 143.85, 120}, refresh_case{165, 165, 120},
		refresh_case{240, 240, 120}
	}) {
		double pass_avg = 0, even_real = 0, even_shown = 0;
		for (int i = 0; i < 600; i++) {
			const int jitter_ns = (i * 7919 % 7 - 3) * 100000;
			refresh_paced_elapsed(1 / scenario.actual_hz + jitter_ns / 1e9,
				scenario.nominal_hz, pass_avg, even_real, even_shown);
		}
		const double observed_hz = measured_refresh_hz(pass_avg, scenario.nominal_hz);
		assert(observed_hz > 0);
		assert(std::fabs(observed_hz - scenario.actual_hz) < 0.5);
		const int passes = int(std::lround(observed_hz * 10));
		const Uint64 start = 1000000000ull;
		Uint64 deadline = 0;
		int pictures = 0;
		for (int pass = 0; pass < passes; pass++) {
			const Uint64 now = start + Uint64(std::llround(pass * 1e9 / observed_hz));
			if (deadline && now < deadline) continue;
			pictures++;
			deadline = next_cabinet_picture(deadline, now, scenario.fps, observed_hz);
		}
		assert(std::abs(pictures - passes) <= 1);
	}
	for (const auto size : {SDL_Point{120, 80}, SDL_Point{101, 81}, SDL_Point{1, 1}}) {
		auto *surface = SDL_CreateSurface(size.x, size.y, SDL_PIXELFORMAT_XRGB8888);
		assert(surface);
		auto *renderer = SDL_CreateSoftwareRenderer(surface);
		assert(renderer);
		for (auto layout : {cabinet_layout::side_by_side, cabinet_layout::top_bottom, cabinet_layout::windows}) {
			const auto first = cabinet_viewport(layout, size.x, size.y, 0, false);
			const auto second = cabinet_viewport(layout, size.x, size.y, 1, false);
			assert(first.x == 0 && first.y == 0 && first.w == size.x && first.h == size.y);
			assert(layout == cabinet_layout::windows ? second.w == size.x && second.h == size.y : second.w == 0 && second.h == 0);
		}
		for (auto layout : {cabinet_layout::side_by_side, cabinet_layout::top_bottom}) {
			const auto monitor = cabinet_viewport(layout, size.x, size.y, 2, true, true);
			const auto first = cabinet_viewport(layout, size.x, size.y, 0, true, true);
			const auto second = cabinet_viewport(layout, size.x, size.y, 1, true, true);
			assert(monitor.x == 0 && monitor.y == 0 && monitor.w == size.x && monitor.h == size.y / 2);
			assert(first.x == 0 && first.y == monitor.h && first.w == size.x / 2 && first.h == size.y - monitor.h);
			assert(second.x == first.w && second.y == first.y &&
				second.w == size.x - first.w && second.h == first.h);
			const auto solo = cabinet_viewport(layout, size.x, size.y, 0, false, true);
			assert(solo.x == 0 && solo.y == monitor.h && solo.w == size.x && solo.h == size.y - monitor.h);
			const auto absent = cabinet_viewport(layout, size.x, size.y, 1, false, true);
			assert(absent.w == 0 && absent.h == 0);
		}
		SDL_Texture *textures[2]{};
		uint32_t colours[2] = {0x00ff0000, 0x000000ff};
		for (int p = 0; p < 2; p++) {
			textures[p] = create_cabinet_texture(renderer, 1, 1);
			assert(textures[p]);
			assert(SDL_SetTextureScaleMode(textures[p], SDL_SCALEMODE_NEAREST));
			assert(SDL_UpdateTexture(textures[p], nullptr, &colours[p], 4));
		}
		for (auto layout : {cabinet_layout::side_by_side, cabinet_layout::top_bottom}) {
			assert(SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255));
			assert(SDL_RenderClear(renderer));
			assert(draw_cabinet(renderer, textures[0], cabinet_viewport(layout, size.x, size.y, 0, false), float(size.x) / size.y));
			assert(draw_cabinet(renderer, nullptr, cabinet_viewport(layout, size.x, size.y, 1, false), 4.0f / 3));
			auto *pixels = SDL_RenderReadPixels(renderer, nullptr);
			assert(pixels);
			for (int y = 0; y < size.y; y++)
				for (int x = 0; x < size.x; x++) {
					Uint8 r, g, b, a;
					assert(SDL_ReadSurfacePixel(pixels, x, y, &r, &g, &b, &a));
					assert(r == 255 && g == 0 && b == 0);
				}
			SDL_DestroySurface(pixels);
		}
		// Redraw both cached textures when either cabinet updates, including after a layout change.
		for (auto layout : {cabinet_layout::side_by_side, cabinet_layout::top_bottom, cabinet_layout::side_by_side}) {
			assert(SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255));
			assert(SDL_RenderClear(renderer));
			for (int p = 0; p < 2; p++) {
				const auto viewport = cabinet_viewport(layout, size.x, size.y, p);
				const float aspect = viewport.w && viewport.h ? float(viewport.w) / viewport.h : 4.0f / 3;
				assert(draw_cabinet(renderer, textures[p], viewport, aspect));
			}
			auto *pixels = SDL_RenderReadPixels(renderer, nullptr);
			assert(pixels);
			for (int y = 0; y < size.y; y++)
				for (int x = 0; x < size.x; x++) {
					const int p = layout == cabinet_layout::side_by_side ? x >= size.x / 2 : y >= size.y / 2;
					Uint8 r, g, b, a;
					assert(SDL_ReadSurfacePixel(pixels, x, y, &r, &g, &b, &a));
					assert(r == ((colours[p] >> 16) & 255) && g == ((colours[p] >> 8) & 255) && b == (colours[p] & 255));
				}
			SDL_DestroySurface(pixels);
			colours[0] = 0x0000ff00;
			assert(SDL_UpdateTexture(textures[0], nullptr, &colours[0], 4));
		}
		if (size.x == 120) {
			for (float wide_aspect : {16.0f / 9, 32.0f / 9})
			for (auto layout : {cabinet_layout::side_by_side, cabinet_layout::top_bottom, cabinet_layout::windows}) {
				assert(SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255));
				assert(SDL_RenderClear(renderer));
				const int views = layout == cabinet_layout::windows ? 1 : 2;
				for (int p = 0; p < views; p++)
					assert(draw_cabinet(renderer, textures[p], cabinet_viewport(layout, size.x, size.y, p), p ? wide_aspect : 4.0f / 3));
				auto *pixels = SDL_RenderReadPixels(renderer, nullptr);
				assert(pixels);
				for (int p = 0; p < views; p++) {
					const auto view = cabinet_viewport(layout, size.x, size.y, p);
					Uint8 r, g, b, a;
					assert(SDL_ReadSurfacePixel(pixels, view.x + view.w / 2, view.y + view.h / 2, &r, &g, &b, &a));
					assert(p ? b == 255 : g == 255);
					assert(SDL_ReadSurfacePixel(pixels, view.x, view.y, &r, &g, &b, &a));
					assert(r == 0 && g == 0 && b == 0);
					int min_x = view.w, min_y = view.h, max_x = -1, max_y = -1;
					for (int y = 0; y < view.h; y++)
						for (int x = 0; x < view.w; x++) {
							assert(SDL_ReadSurfacePixel(pixels, view.x + x, view.y + y, &r, &g, &b, &a));
							assert(r == 0 && (p ? g == 0 && (b == 0 || b == 255) : b == 0 && (g == 0 || g == 255)));
							if (!g && !b) continue;
							min_x = std::min(min_x, x); max_x = std::max(max_x, x);
							min_y = std::min(min_y, y); max_y = std::max(max_y, y);
						}
					const float aspect = p ? wide_aspect : 4.0f / 3;
					const float width = std::min(float(view.w), view.h * aspect);
					const float height = width / aspect;
					assert(std::fabs((max_x - min_x + 1) - width) <= 1);
					assert(std::fabs((max_y - min_y + 1) - height) <= 1);
					assert(std::fabs(min_x - (view.w - width) / 2) <= 1);
					assert(std::fabs(min_y - (view.h - height) / 2) <= 1);
				}
				SDL_DestroySurface(pixels);
			}
		}
		for (auto *texture : textures) SDL_DestroyTexture(texture);
		SDL_DestroyRenderer(renderer);
		SDL_DestroySurface(surface);
	}
}

static void menu_scroll_checks(SDL_Window *window, game_menu &menu, Rml::ElementDocument *doc)
{
	menu_page page{"Bindings", "Select an action to change its binding.", {}};
	for (int i = 0; i < 14; ++i)
		page.items.push_back({"Action " + std::to_string(i + 1), "", [] { return "Right trigger"; }});
	menu.open(std::move(page));
	menu.render();
	auto *rows = doc->GetElementById("rows");
	auto *last = doc->GetElementById("r13");
	assert(rows && last);

	SDL_Event key{};
	key.type = SDL_EVENT_KEY_DOWN;
	key.key.scancode = SDL_SCANCODE_UP;
	assert(menu.handle_event(key));   // wrapping from the first row reveals the last
	auto check_last_visible = [&] {
		assert(rows->GetScrollTop() > 0 && last->IsClassSet("selected"));
		const float top = last->GetAbsoluteOffset(Rml::BoxArea::Border).y - rows->GetAbsoluteOffset(Rml::BoxArea::Content).y;
		assert(top >= -1 && top + last->GetOffsetHeight() <= rows->GetClientHeight() + 1);
	};
	check_last_visible();
	int w = 0, h = 0;
	assert(SDL_GetWindowSize(window, &w, &h));
	assert(SDL_SetWindowSize(window, 360, 720));
	assert(SDL_SyncWindow(window));
	menu.render();
	check_last_visible();

	key.key.scancode = SDL_SCANCODE_DOWN;
	assert(menu.handle_event(key));
	assert(rows->GetScrollTop() == 0);

	// A pointer at rest over the rows. A key, pad or wheel move that scrolls the page brings other
	// rows under it, and they must not take the selection; a motion of the pointer selects its row with no scroll.
	auto selected = [&] {
		int n = -1;
		for (int i = 0; i < 14; ++i)
			if (doc->GetElementById("r" + std::to_string(i))->IsClassSet("selected")) { assert(n < 0); n = i; }
		return n;
	};
	auto point_at = [&](int i) {
		auto *r = doc->GetElementById("r" + std::to_string(i));
		const Rml::Vector2f o = r->GetAbsoluteOffset(Rml::BoxArea::Border);
		const float d = SDL_GetWindowPixelDensity(window);
		int output_width = 0, output_height = 0;
		assert(SDL_GetRenderOutputSize(SDL_GetRenderer(window), &output_width, &output_height));
		const auto picture = cabinet_picture_rect({0, 0, output_width, output_height}, 4.0f / 3.0f);
		SDL_Event motion{};
		motion.type = SDL_EVENT_MOUSE_MOTION;
		motion.motion.x = (std::lround(picture.x) + o.x + 20) / d;
		motion.motion.y = (std::lround(picture.y) + o.y + r->GetOffsetHeight() / 2) / d;
		assert(menu.handle_event(motion));
		menu.render();
	};
	point_at(2);
	assert(selected() == 2);
	key.key.scancode = SDL_SCANCODE_DOWN;
	for (int i = 3; i < 14; ++i) {   // down to the last row: the page scrolls under the pointer
		assert(menu.handle_event(key));
		menu.render();
		assert(selected() == i);
	}
	assert(rows->GetScrollTop() > 0);
	assert(menu.handle_event(key));   // wrap to the first row: the page scrolls back under the pointer
	menu.render();
	menu.render();
	assert(selected() == 0 && rows->GetScrollTop() == 0);
	key.key.scancode = SDL_SCANCODE_UP;
	assert(menu.handle_event(key));   // and wrap to the last again
	menu.render();
	menu.render();
	assert(selected() == 13 && rows->GetScrollTop() > 0);
	SDL_Event wheel{};
	wheel.type = SDL_EVENT_MOUSE_WHEEL;
	wheel.wheel.y = 1;
	for (int i = 12; i >= 0; --i) {   // the wheel up to the top: each notch moves one row, whatever is under the pointer
		assert(menu.handle_event(wheel));
		menu.render();
		assert(selected() == i);
	}
	const float scroll = rows->GetScrollTop();
	point_at(4);   // the pointer moves: its row takes the selection, and the page does not scroll
	assert(selected() == 4 && rows->GetScrollTop() == scroll);
	menu.close();
	assert(SDL_SetWindowSize(window, w, h));
	assert(SDL_SyncWindow(window));
}

static void menu_checks(SDL_Window *window, SDL_Renderer *renderer)
{
	int original_w = 0, original_h = 0;
	assert(SDL_GetWindowSize(window, &original_w, &original_h));
	game_menu menu;
	menu.render();
	menu.toast("No overlay yet");
	assert(menu.init(window, renderer, "assets"));
	auto *ctx = Rml::GetContext("menu");
	assert(ctx && ctx->GetNumDocuments() == 2);
	auto *doc = ctx->GetDocument(0);
	auto *overlay = ctx->GetDocument(1);
	auto *toast = overlay->GetElementById("toast");
	auto *fps = overlay->GetElementById("fps");
	assert(toast && fps);
	menu_scroll_checks(window, menu, doc);

	menu.toast("GPU < CPU & driver", 0.2);
	SDL_Delay(250);
	menu.render();
	assert(overlay->IsVisible());
	assert(toast->GetNumChildren() == 1);
	assert(toast->GetFirstChild()->GetNumChildren() == 1);
	menu.open({ "Test", "", { { "Resume", "", {}, {}, [&] { menu.close(); } } } });
	menu.render();
	assert(!overlay->IsVisible());
	SDL_Delay(250);
	menu.render();
	menu.close();
	menu.render();
	assert(overlay->IsVisible());
	SDL_Delay(250);
	menu.render();
	assert(!overlay->IsVisible());
	assert(toast->GetNumChildren() == 0);

	menu.set_fps("60 FPS");
	menu.render();
	assert(overlay->IsVisible() && fps->IsVisible());
	menu.toast("GPU fallback", 0.02);
	menu.render();
	SDL_Delay(40);
	menu.render();
	assert(overlay->IsVisible() && fps->IsVisible());
	assert(toast->GetNumChildren() == 0);
	menu.set_fps("");
	menu.render();
	assert(!overlay->IsVisible());

	menu.toast("Retry from the menu");
	menu.render();
	menu.toast("");
	menu.render();
	assert(!overlay->IsVisible());

	auto *notice = overlay->GetElementById("notice");
	assert(notice);
	for (const char *text : {
		"Persistent gameplay notice",
		"Layout-aware notice with symbols < & >",
	}) {
		assert(menu.set_notice(text));
		assert(SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255));
		assert(SDL_RenderClear(renderer));
		menu.render();
		assert(overlay->IsVisible());
		assert(notice->GetNumChildren() == 1);
		assert(notice->GetFirstChild()->GetNumChildren() == 1);
		int width = 0, height = 0;
		assert(SDL_GetRenderOutputSize(renderer, &width, &height));
		const auto bounds = notice->GetBox().GetSize();
		assert(bounds.x > width * 0.8f && bounds.x <= width);
		assert(bounds.y < height * 0.2f);
		auto *pixels = SDL_RenderReadPixels(renderer, nullptr);
		assert(pixels);
		int gold = 0;
		for (int y = height * 3 / 4; y < height; y++)
			for (int x = 0; x < width; x++) {
				Uint8 r, g, b, a;
				assert(SDL_ReadSurfacePixel(pixels, x, y, &r, &g, &b, &a));
				if (r > 180 && g > 120 && b < 100) ++gold;
			}
		assert(gold > 100);
		SDL_DestroySurface(pixels);
		menu.toast("Temporary notice", 0.001);
		menu.render();
		SDL_Delay(5);
		menu.render();
		assert(overlay->IsVisible() && notice->GetNumChildren() == 1);
		menu.open({"Pause", "", {}});
		menu.render();
		assert(!overlay->IsVisible());
		menu.close();
		menu.render();
		assert(overlay->IsVisible());
	}
	for (const auto size : {SDL_Point{480, 720}, SDL_Point{1920, 540}}) {
		assert(SDL_SetWindowSize(window, size.x, size.y));
		assert(SDL_SyncWindow(window));
		assert(menu.set_notice("Persistent gameplay notice"));
		menu.render();
		int width = 0, height = 0;
		assert(SDL_GetRenderOutputSize(renderer, &width, &height));
		const float aspect = std::clamp(float(width) / height, 4.0f / 3.0f, 48.0f / 9.0f);
		const auto picture = cabinet_picture_rect({0, 0, width, height}, aspect);
		const int menu_width = int(std::lround(picture.w));
		const int menu_height = int(std::lround(picture.h));
		assert(ctx->GetDimensions() == Rml::Vector2i(menu_width, menu_height));
		const auto bounds = notice->GetBox().GetSize();
		assert(bounds.x > menu_width * 0.8f && bounds.x <= menu_width);
		assert(bounds.y < menu_height * 0.2f);
	}
	assert(menu.set_notice(""));
	menu.render();
	assert(!overlay->IsVisible() && notice->GetNumChildren() == 0);
	assert(SDL_SetWindowSize(window, original_w, original_h));
	assert(SDL_SyncWindow(window));
}

static void triple_display_menu_case(SDL_Window *window, int width, int height, float aspect)
{
	const int center_height = std::min(height, int(std::lround(width / (48.0f / 9.0f))));
	const int center_width = int(std::lround(center_height * 16.0f / 9.0f));
	const int top = (height - center_height) / 2;
	auto *surface = SDL_CreateSurface(width, height, SDL_PIXELFORMAT_XRGB8888);
	assert(surface);
	auto *renderer = SDL_CreateSoftwareRenderer(surface);
	assert(renderer);
	assert(SDL_SetRenderLogicalPresentation(renderer, width, height, SDL_LOGICAL_PRESENTATION_LETTERBOX));
	const SDL_Rect original_viewport{ 10, 10, width - 20, height - 20 };
	assert(SDL_SetRenderViewport(renderer, &original_viewport));
	{
		game_menu menu;
		assert(menu.init(window, renderer, "assets"));
		menu.set_picture_aspect(aspect);
		menu.set_fps("60 FPS");
		assert(menu.set_notice("Triple display notice", true));
		menu.open({ "Triple display", "", { { "First", "", {}, {}, [] {} }, { "Second", "", {}, {}, [] {} } } });
		assert(SDL_SetRenderDrawColor(renderer, 20, 80, 180, 255));
		assert(SDL_RenderClear(renderer));
		menu.render();
		auto *ctx = Rml::GetContext("menu");
		auto *doc = ctx->GetDocument(0);
		auto *overlay = ctx->GetDocument(1);
		auto *panel = doc->GetElementById("panel");
		auto *notice = overlay->GetElementById("notice");
		auto *second = doc->GetElementById("r1");
		assert(ctx->GetDimensions() == Rml::Vector2i(center_width, center_height));
		assert(panel && notice && second && notice->IsVisible());
		const auto panel_size = panel->GetBox().GetSize();
		assert(panel->GetAbsoluteLeft() >= 0);
		assert(panel->GetAbsoluteLeft() + panel_size.x <= center_width);
		int logical_w = 0, logical_h = 0;
		SDL_RendererLogicalPresentation presentation = SDL_LOGICAL_PRESENTATION_DISABLED;
		assert(SDL_GetRenderLogicalPresentation(renderer, &logical_w, &logical_h, &presentation));
		assert(logical_w == width && logical_h == height && presentation == SDL_LOGICAL_PRESENTATION_LETTERBOX);
		SDL_Rect restored_viewport;
		assert(SDL_RenderViewportSet(renderer));
		assert(SDL_GetRenderViewport(renderer, &restored_viewport));
		assert(restored_viewport.x == original_viewport.x && restored_viewport.y == original_viewport.y &&
			restored_viewport.w == original_viewport.w && restored_viewport.h == original_viewport.h);

		const float density = SDL_GetWindowPixelDensity(window);
		SDL_Event motion{};
		motion.type = SDL_EVENT_MOUSE_MOTION;
		motion.motion.x = ((width - center_width) / 2.0f +
			second->GetAbsoluteLeft() + second->GetBox().GetSize().x / 2) / density;
		motion.motion.y = (top + second->GetAbsoluteTop() + second->GetOffsetHeight() / 2) / density;
		assert(menu.handle_event(motion));
		assert(second->IsClassSet("selected"));

		if (const char *preview = std::getenv("M1_MENU_PREVIEW")) {
			assert(SDL_RenderPresent(renderer));
			assert(SDL_SetRenderViewport(renderer, nullptr));
			auto *pixels = SDL_RenderReadPixels(renderer, nullptr);
			assert(pixels);
			auto *rgb = SDL_ConvertSurface(pixels, SDL_PIXELFORMAT_XRGB8888);
			SDL_DestroySurface(pixels);
			assert(rgb);
			std::vector<uint32_t> image(size_t(width) * height);
			for (int y = 0; y < height; y++)
				memcpy(&image[size_t(y) * width], (uint8_t *)rgb->pixels + y * rgb->pitch, size_t(width) * 4);
			assert(write_png(preview, image.data(), width, height));
			SDL_DestroySurface(rgb);
			assert(SDL_SetRenderViewport(renderer, &original_viewport));
		}
		menu.set_picture_aspect(32.0f / 9.0f);
		menu.render();
		const auto picture = cabinet_picture_rect({0, 0, width, height}, 32.0f / 9.0f);
		assert(ctx->GetDimensions() == Rml::Vector2i(int(std::lround(picture.w)), int(std::lround(picture.h))));
		menu.close();
		menu.render();
	}
	SDL_DestroyRenderer(renderer);
	SDL_DestroySurface(surface);
}

static void triple_display_menu_checks(SDL_Window *window)
{
	triple_display_menu_case(window, 5760, 1080, 0);
	triple_display_menu_case(window, 2000, 730, 48.0f / 9.0f);
}

static void menu_viewport_checks(SDL_Window *window, SDL_Renderer *renderer)
{
	game_menu menu;
	assert(menu.init(window, renderer, "assets"));
	auto *ctx = Rml::GetContext("menu");
	auto *doc = ctx->GetDocument(0);
	int activated = 0;
	menu.open({"Viewport", "", {{"First", "", {}, {}, [] {}},
		{"Second", "", {}, {}, [&] { ++activated; }}}});
	auto *panel = doc->GetElementById("panel");
	assert(panel && doc->GetElementById("r1"));
	struct test_case { int width, height; float aspect; bool logical; };
	for (const test_case test : {
		test_case{1280, 900, 16.0f / 9.0f, true},
		test_case{1600, 720, 4.0f / 3.0f, false},
		test_case{480, 720, 0, false},
		test_case{2000, 730, 48.0f / 9.0f, false},
		test_case{1600, 900, 32.0f / 9.0f, false}}) {
		assert(SDL_SetWindowSize(window, test.width, test.height));
		assert(SDL_SyncWindow(window));
		assert(SDL_SetRenderLogicalPresentation(renderer, test.logical ? 683 : 0,
			test.logical ? 384 : 0, test.logical ? SDL_LOGICAL_PRESENTATION_LETTERBOX : SDL_LOGICAL_PRESENTATION_DISABLED));
		menu.set_picture_aspect(test.aspect);
		int width = 0, height = 0;
		assert(SDL_GetRenderOutputSize(renderer, &width, &height));
		SDL_FRect picture;
		if (test.logical) {
			assert(SDL_GetRenderLogicalPresentationRect(renderer, &picture));
		} else {
			const float aspect = test.aspect > 0 ? test.aspect :
				std::clamp(float(width) / height, 4.0f / 3.0f, 48.0f / 9.0f);
			const float picture_width = std::min(float(width), height * aspect);
			const float picture_height = picture_width / aspect;
			picture = {(width - picture_width) / 2, (height - picture_height) / 2, picture_width, picture_height};
		}
		const int picture_left = int(std::lround(picture.x)), top = int(std::lround(picture.y));
		const int picture_width = int(std::lround(picture.w));
		const int menu_height = int(std::lround(picture.h));
		const int menu_width = test.aspect >= 48.0f / 9.0f
			? int(std::lround(menu_height * 16.0f / 9.0f)) : picture_width;
		const int left = picture_left + (picture_width - menu_width) / 2;
		menu.render();
		assert(ctx->GetDimensions() == Rml::Vector2i(menu_width, menu_height));
		const auto panel_position = panel->GetAbsoluteOffset();
		const SDL_FRect replay_viewport{picture.x, picture.y, picture.w / 2, picture.h};
		menu.render(&replay_viewport);
		assert(panel->GetAbsoluteOffset() == panel_position);
		auto *second = doc->GetElementById("r1");
		assert(second);
		SDL_Event key{};
		key.type = SDL_EVENT_KEY_DOWN;
		key.key.scancode = SDL_SCANCODE_UP;
		if (second->IsClassSet("selected")) assert(menu.handle_event(key));
		const float density = SDL_GetWindowPixelDensity(window);
		SDL_Event motion{};
		motion.type = SDL_EVENT_MOUSE_MOTION;
		motion.motion.x = (left + 2) / density;
		motion.motion.y = (top + second->GetAbsoluteTop() + second->GetOffsetHeight() / 2) / density;
		assert(menu.handle_event(motion));
		assert(second->IsClassSet("selected"));
		const int previous_activations = activated;
		SDL_Event button{};
		button.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
		button.button.button = SDL_BUTTON_LEFT;
		assert(menu.handle_event(button));
		button.type = SDL_EVENT_MOUSE_BUTTON_UP;
		assert(menu.handle_event(button));
		assert(activated == previous_activations + 1);
	}
	assert(SDL_SetWindowSize(window, 1280, 720));
	assert(SDL_SyncWindow(window));
	menu.set_picture_aspect(16.0f / 9.0f);
	int changes = 0;
	std::string value = "Short";
	menu.open({"Choices", "", {{"Option & more", "", [&] { return value; }, [&](int direction) {
		assert(direction == -1);
		value = std::string(40 + ++changes, 'W');
	}}}});
	for (int i = 0; i < 2; ++i) {
		menu.render();
		auto *arrow = doc->QuerySelector(".arrow.back");
		assert(arrow);
		const float density = SDL_GetWindowPixelDensity(window);
		SDL_Event motion{};
		motion.type = SDL_EVENT_MOUSE_MOTION;
		motion.motion.x = (arrow->GetAbsoluteLeft() + arrow->GetOffsetWidth() / 2) / density;
		motion.motion.y = (arrow->GetAbsoluteTop() + arrow->GetOffsetHeight() / 2) / density;
		assert(menu.handle_event(motion));
		SDL_Event button{};
		button.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
		button.button.button = SDL_BUTTON_LEFT;
		assert(menu.handle_event(button));
		button.type = SDL_EVENT_MOUSE_BUTTON_UP;
		assert(menu.handle_event(button));
		assert(changes == i + 1);
	}
}

static void triple_display_geometry_checks()
{
	constexpr float triple = 48.0f / 9;
	const SDL_Rect rounded{0, 0, 1999, 375};
	assert(cabinet_picture_aspect(rounded, triple, true) == triple);
	assert(cabinet_picture_aspect(rounded, triple, false) != triple);
	const auto composition = cabinet_picture_rect({0, 0, 5760, 1080}, triple);
	const auto viewport = cabinet_composition_viewport(cabinet_layout::side_by_side,
		5760, 1080, 1, triple, 1, true);
	const float monitor_aspect = cabinet_picture_aspect(viewport, 64.0f / 9, true);
	const auto picture = cabinet_picture_rect(viewport, monitor_aspect);
	assert(monitor_aspect == 64.0f / 9);
	assert(std::fabs(cabinet_center_display_aspect(composition, picture, monitor_aspect) - 32.0f / 9) < 0.0001f);
	const auto monitor3 = cabinet_composition_viewport(cabinet_layout::side_by_side, 5760, 1080, 3, triple, 3, true);
	const auto first3 = cabinet_composition_viewport(cabinet_layout::side_by_side, 5760, 1080, 0, triple, 3, true);
	const auto second3 = cabinet_composition_viewport(cabinet_layout::side_by_side, 5760, 1080, 1, triple, 3, true);
	assert(monitor3.x == 1920 && monitor3.w == 1920 && monitor3.y == 0 && monitor3.h == 540);
	assert(first3.x == 3840 && first3.w == 1920 && first3.y == 0 && first3.h == 540);
	assert(second3.x == 0 && second3.w == 2880 && second3.y == 540 && second3.h == 540);
	const auto original3 = cabinet_composition_viewport(cabinet_layout::side_by_side, 5760, 1080, 3, 32.0f / 9, 3, true);
	assert(original3.x == 960 && original3.w == 1920);
}

static void replay_hud_state_checks(SDL_Window *window, SDL_Renderer *renderer)
{
	game_menu menu;
	assert(menu.init(window, renderer, "assets"));
	auto *ctx = Rml::GetContext("menu");
	assert(ctx);
	auto *overlay = ctx->GetDocument(1);
	auto *notice = overlay->GetElementById("notice");
	auto *inputs = overlay->GetElementById("replay-inputs");
	assert(notice && inputs);
	assert(menu.set_replay_progress(0.25, "1x", "0:15", "1:00"));
	assert(menu.set_replay_inputs(0, 0.5f, 0));
	ctx->Update();
	assert(overlay->IsVisible() && notice->IsVisible() && inputs->IsVisible());
	menu.toggle_replay_inputs();
	assert(menu.set_replay_progress(0.5, "2x", "0:30", "1:00"));
	ctx->Update();
	assert(!overlay->IsVisible() && !notice->IsVisible() && !inputs->IsVisible());
	assert(menu.set_notice("Paused", false, game_menu::notice_style::notification));
	ctx->Update();
	assert(overlay->IsVisible() && notice->IsVisible() && !inputs->IsVisible());
	assert(menu.set_replay_progress(0.75, "4x", "0:45", "1:00"));
	menu.set_fps("60 FPS");
	ctx->Update();
	assert(overlay->IsVisible() && !notice->IsVisible() && !inputs->IsVisible());
	menu.toggle_replay_inputs();
	ctx->Update();
	assert(notice->IsVisible() && inputs->IsVisible());
	assert(notice->GetElementById("replay-elapsed")->GetInnerRML() == "0:45");
	menu.open({"Settings", "", {}});
	ctx->Update();
	assert(!notice->IsVisible() && !inputs->IsVisible());
	menu.close();
	ctx->Update();
	assert(notice->IsVisible() && inputs->IsVisible());
}

static bool replay_notice_checks(SDL_Window *window, SDL_Renderer *renderer)
{
	game_menu menu;
	if (!menu.init(window, renderer, "assets")) {
		fprintf(stderr, "Replay notice test: menu initialization failed\n");
		return false;
	}
	auto *ctx = Rml::GetContext("menu");
	assert(ctx);
	auto *menu_document = ctx->GetDocument(0);
	auto *overlay = ctx->GetDocument(1);
	auto *notice = overlay->GetElementById("notice");
	auto *toast = overlay->GetElementById("toast");
	auto *inputs = overlay->GetElementById("replay-inputs");
	assert(notice && toast && inputs);
	assert(menu.set_notice("Paused", false, game_menu::notice_style::notification));
	menu.render();
	assert(notice->IsVisible() && notice->IsClassSet("notification"));
	assert(notice->GetFirstChild()->GetInnerRML() == "Paused");
	menu.open({"Settings", "", {}});
	menu.render();
	assert(!notice->IsVisible());
	menu.close();
	menu.render();
	assert(notice->IsVisible());
	assert(menu.set_replay_progress(0, "0.25x", "0:00", "2:01"));
	assert(menu.set_replay_inputs(0, 0.75f, 0.2f));
	menu.render();
	assert(overlay->IsVisible() && notice->IsVisible() && inputs->IsVisible());
	auto *marker = notice->GetElementById("replay-marker");
	auto *fill = notice->GetElementById("replay-fill");
	auto *duration = notice->GetElementById("replay-duration");
	auto *elapsed = notice->GetElementById("replay-elapsed");
	assert(marker && fill && duration && elapsed);
	assert(elapsed->GetInnerRML() == "0:00");
	assert(notice->IsClassSet("progress") && !notice->IsClassSet("notification"));
	assert(marker->GetInnerRML() == "0.25x" && duration->GetInnerRML() == "2:01");
	assert(marker->GetLocalProperty(Rml::PropertyId::Left)->value.Get<float>() == 0);
	SDL_Delay(4100);
	menu.render();
	assert(overlay->IsVisible() && notice->IsVisible());
	assert(menu.set_replay_progress(0.5, "2x", "1:00", "2:01"));
	assert(notice->GetElementById("replay-elapsed") == elapsed && elapsed->GetInnerRML() == "1:00");
	assert(marker->GetInnerRML() == "2x");
	assert(marker->GetLocalProperty(Rml::PropertyId::Left)->value.Get<float>() == 50);
	assert(fill->GetLocalProperty(Rml::PropertyId::Width)->value.Get<float>() == 50);
	menu.toast("Replay seek failed", 0.05);
	menu.render();
	assert(!toast->IsClassSet("left"));
	SDL_Delay(60);
	menu.render();
	menu.open({"Settings", "", {}});
	menu.render();
	assert(!overlay->IsVisible() && !notice->IsVisible() && !inputs->IsVisible());
	assert(menu.set_notice("Status over the menu", true));
	menu.render();
	assert(overlay->IsVisible() && notice->IsVisible() && !inputs->IsVisible());
	menu.clear_replay_inputs();
	assert(menu.set_replay_inputs(0.5f, 0.5f, 0.25f));
	assert(menu.set_replay_progress(1, "4x", "1:02:03", "1:02:03"));
	menu.render();
	assert(!overlay->IsVisible() && !notice->IsVisible() && !inputs->IsVisible());
	marker = notice->GetElementById("replay-marker");
	fill = notice->GetElementById("replay-fill");
	duration = notice->GetElementById("replay-duration");
	elapsed = notice->GetElementById("replay-elapsed");
	assert(elapsed->GetInnerRML() == "1:02:03");
	assert(marker->GetInnerRML() == "4x" && duration->GetInnerRML() == "1:02:03");
	assert(marker->GetLocalProperty(Rml::PropertyId::Left)->value.Get<float>() == 100);
	assert(fill->GetLocalProperty(Rml::PropertyId::Width)->value.Get<float>() == 100);
	assert(!menu.set_replay_progress(-0.1, "1x", "0:00", "2:01"));
	assert(!menu.set_replay_progress(1.1, "1x", "2:01", "2:01"));
	menu.close();
	menu.render();
	assert(overlay->IsVisible() && notice->IsVisible() && inputs->IsVisible());
	menu.toggle_replay_inputs();
	menu.render();
	assert(!overlay->IsVisible() && !notice->IsVisible() && !inputs->IsVisible());
	assert(menu.set_replay_inputs(-0.5f, 0.25f, 0.75f));
	menu.render();
	assert(!inputs->IsVisible() && !notice->IsVisible());
	menu.clear_replay_inputs();
	assert(menu.set_replay_inputs(0.25f, 0.5f, 0));
	menu.render();
	assert(!inputs->IsVisible());
	menu.open({"Replay", "", {}});
	menu.toggle_replay_inputs();
	menu.render();
	assert(!inputs->IsVisible() && !notice->IsVisible());
	menu.close();
	menu.render();
	assert(inputs->IsVisible() && notice->IsVisible());
	assert(inputs->GetElementById("replay-accelerator-fill")->GetLocalProperty(Rml::PropertyId::Height)->value.Get<float>() == 50);
	assert(menu.set_notice("Paused", false, game_menu::notice_style::notification));
	assert(notice->IsClassSet("notification") && !notice->IsClassSet("progress"));
	assert(!notice->GetElementById("replay-marker") && notice->GetFirstChild()->GetInnerRML() == "Paused");
	assert(menu.set_replay_progress(0, "1x", "0:00", "2:01"));
	assert(notice->GetElementById("replay-marker") && notice->IsClassSet("progress"));
	assert(menu.set_replay_inputs(0, 0.75f, 0.2f));
	menu.open({"Settings", "", {}});
	menu.render();
	auto *panel = menu_document->GetElementById("panel");
	assert(panel);
	const auto menu_position = panel->GetAbsoluteOffset();
	const float menu_width = panel->GetBox().GetSize().x;
	menu.close();
	for (const SDL_FRect viewport : {
		SDL_FRect{160, 0, 960, 720}, SDL_FRect{0, 120, 1280, 480},
		SDL_FRect{640, 180, 640, 360}, SDL_FRect{10.5f, 92.25f, 1000, 375}}) {
		menu.render(&viewport);
		const float dp = viewport.h / 720.f;
		Rml::Vector2f input_position{viewport.x + 24 * dp, viewport.y + 0.48f * viewport.h};
		Rml::Vector2f progress_position{viewport.x + 24 * dp, viewport.y + viewport.h - 28 * dp};
		assert(inputs->Project(input_position) && notice->Project(progress_position));
		const auto input_offset = inputs->GetAbsoluteOffset(), progress_offset = notice->GetAbsoluteOffset();
		assert(std::abs(input_position.x - input_offset.x) < 1.5f && std::abs(input_position.y - input_offset.y) < 1.5f);
		assert(std::abs(progress_position.x - progress_offset.x) < 1.5f && std::abs(progress_position.y - progress_offset.y) < 1.5f);
		menu.open({"Settings", "", {}});
		menu.render(&viewport);
		assert(panel->GetAbsoluteOffset().x == menu_position.x && panel->GetBox().GetSize().x == menu_width);
		menu.close();
	}
	int window_width = 0, window_height = 0;
	assert(SDL_GetWindowSize(window, &window_width, &window_height));
	assert(SDL_SetWindowSize(window, 960, 960));
	const SDL_FRect resized_viewport{0, 210, 960, 540};
	menu.render(&resized_viewport);
	Rml::Vector2f resized_input_position{18, 349.2f};
	assert(inputs->Project(resized_input_position));
	assert(std::abs(resized_input_position.x - inputs->GetAbsoluteOffset().x) < 1.5f);
	assert(std::abs(resized_input_position.y - inputs->GetAbsoluteOffset().y) < 1.5f);
	assert(SDL_SetWindowSize(window, window_width, window_height));
	menu.render();
	int width = 0, height = 0;
	assert(SDL_GetCurrentRenderOutputSize(renderer, &width, &height));
	assert(std::abs(inputs->GetAbsoluteOffset().x - 24 * height / 720.f) < 1.5f);
	assert(std::abs(inputs->GetAbsoluteOffset().y - 0.48f * height) < 1.5f);
	assert(SDL_SetWindowSize(window, 2000, 730));
	menu.set_picture_aspect(48.0f / 9.0f);
	assert(menu.set_replay_inputs(0.5f, 0.75f, 0.25f));
	const SDL_FRect wide_viewport{0, 0, 2000, 730};
	menu.render(&wide_viewport);
	auto *wheel = inputs->GetElementById("replay-wheel");
	assert(wheel && inputs->IsVisible());
	const int center_height = std::min(730, int(std::lround(2000 / (48.0f / 9.0f))));
	const int center_width = int(std::lround(center_height * 16.0f / 9.0f));
	assert(ctx->GetDimensions() == Rml::Vector2i(center_width, center_height));
	const auto wheel_offset = wheel->GetAbsoluteOffset();
	assert(wheel_offset.x >= 0 && wheel_offset.x <= center_width);
	assert(SDL_SetWindowSize(window, window_width, window_height));
	menu.set_picture_aspect(0);
	menu.render();
	menu.clear_replay_inputs();
	assert(menu.set_notice(""));
	menu.render();
	assert(!overlay->IsVisible() && !notice->IsClassSet("progress"));
	return true;
}

static bool replay_notice_pictures(SDL_Window *window, SDL_Renderer *renderer, const char *directory)
{
	game_menu menu;
	if (!menu.init(window, renderer, "assets")) {
		fprintf(stderr, "Replay notice export: menu initialization failed\n");
		return false;
	}
	for (const auto &size : {SDL_Point{496, 384}, SDL_Point{1280, 720}, SDL_Point{2560, 1080}})
		for (int state = 0; state < 5; ++state) {
			const bool paused = state == 4;
			const auto path = std::filesystem::path(directory) /
				("replay-notice-" + std::to_string(size.x) + "-" + std::to_string(state) + ".png");
			if (std::filesystem::exists(path) || !SDL_SetWindowSize(window, size.x, size.y) ||
				!SDL_SetRenderDrawColor(renderer, 40, 40, 40, 255) || !SDL_RenderClear(renderer) ||
				!(paused ? menu.set_notice("Paused", false, game_menu::notice_style::notification)
					: menu.set_replay_progress(std::array<double, 4>{0, 0.5, 0.8, 1}[state],
						std::array<const char *, 4>{"0.25x", "1x", "2x", "4x"}[state],
						std::array<const char *, 4>{"0:00", "1:00", "1:36", "1:02:03"}[state],
						state == 3 ? "1:02:03" : "2:01"))) {
				fprintf(stderr, "Replay notice export: could not prepare %s\n", path.string().c_str());
				return false;
			}
			if (state == 2) menu.open({"Settings", "", {{"Resume", "", {}, {}, [&] { menu.close(); }}}});
			else menu.close();
			if (paused) menu.clear_replay_inputs();
			else if (!menu.set_replay_inputs(0.5f, 0.75f, 0.25f)) {
				fprintf(stderr, "Replay notice export: could not set replay inputs\n");
				return false;
			}
			menu.toast("");
			menu.render();
			auto surface = std::unique_ptr<SDL_Surface, decltype(&SDL_DestroySurface)>(
				SDL_RenderReadPixels(renderer, nullptr), SDL_DestroySurface);
			auto rgb = std::unique_ptr<SDL_Surface, decltype(&SDL_DestroySurface)>(
				surface ? SDL_ConvertSurface(surface.get(), SDL_PIXELFORMAT_XRGB8888) : nullptr, SDL_DestroySurface);
			if (!rgb) {
				fprintf(stderr, "Replay notice export: readback failed: %s\n", SDL_GetError());
				return false;
			}
			std::vector<uint32_t> pixels(size_t(rgb->w) * rgb->h);
			for (int row = 0; row < rgb->h; ++row)
				std::memcpy(pixels.data() + size_t(row) * rgb->w,
					static_cast<const uint8_t *>(rgb->pixels) + row * rgb->pitch, size_t(rgb->w) * sizeof(uint32_t));
			if (!write_png(path.string().c_str(), pixels.data(), rgb->w, rgb->h)) {
				fprintf(stderr, "Replay notice export: could not write %s\n", path.string().c_str());
				return false;
			}
		}
	return true;
}

static bool replay_wheel_artwork_check(SDL_Window *window, SDL_Renderer *renderer)
{
	game_menu menu;
	menu_image wheel{2, 2, std::vector<uint8_t>(16, 255)};
	if (!menu.init(window, renderer, "assets", std::move(wheel))) return false;
	assert(menu.set_replay_inputs(0.5f, 0.75f, 0.25f));
	menu.render();
	auto *overlay = Rml::GetContext("menu")->GetDocument(1);
	auto *wheel_element = overlay->GetElementById("replay-wheel");
	auto *accelerator = overlay->GetElementById("replay-accelerator");
	auto *brake = overlay->GetElementById("replay-brake");
	assert(wheel_element && wheel_element->GetFirstChild()->GetTagName() == "img");
	assert(accelerator && brake && accelerator->GetNumChildren() == 2 && brake->GetNumChildren() == 2);
	return true;
}

int main(int argc, char **argv)
{
	if (argc == 2 && !std::strcmp(argv[1], "--menu-viewport")) {
		SDL_SetHint(SDL_HINT_MAC_BACKGROUND_APP, "1");
		assert(SDL_Init(SDL_INIT_VIDEO));
		auto *window = SDL_CreateWindow("Menu viewport", 1280, 720, SDL_WINDOW_HIDDEN);
		assert(window);
		auto *renderer = SDL_CreateRenderer(window, "software");
		assert(renderer);
		menu_viewport_checks(window, renderer);
		assert(SDL_SetWindowSize(window, 1280, 720));
		assert(SDL_SyncWindow(window));
		{
			game_menu menu;
			assert(menu.init(window, renderer, "assets"));
			menu_scroll_checks(window, menu, Rml::GetContext("menu")->GetDocument(0));
		}
		SDL_DestroyRenderer(renderer);
		SDL_DestroyWindow(window);
		SDL_Quit();
		puts("Menu viewport: layout, pointer routing, clicks and replay overlay passed");
		return 0;
	}
	if (argc == 2 && !std::strcmp(argv[1], "--replay-hud-state")) {
		SDL_SetHint(SDL_HINT_MAC_BACKGROUND_APP, "1");
		assert(SDL_Init(SDL_INIT_VIDEO));
		auto *window = SDL_CreateWindow("Replay HUD state", 1280, 720, SDL_WINDOW_HIDDEN);
		assert(window);
		auto *renderer = SDL_CreateRenderer(window, "software");
		assert(renderer);
		replay_hud_state_checks(window, renderer);
		SDL_DestroyRenderer(renderer);
		SDL_DestroyWindow(window);
		SDL_Quit();
		puts("Replay HUD state: progress visibility and unrelated notices passed");
		return 0;
	}
	if (argc == 2 && !std::strcmp(argv[1], "--triple-display-layout")) {
		triple_display_geometry_checks();
		assert(SDL_Init(SDL_INIT_VIDEO));
		auto *window = SDL_CreateWindow("Triple display menu", 1280, 720, SDL_WINDOW_HIDDEN);
		assert(window);
		triple_display_menu_checks(window);
		SDL_DestroyWindow(window);
		SDL_Quit();
		puts("Triple display: monitor geometry and menu layout passed");
		return 0;
	}
	const bool notice_test = argc == 2 && !std::strcmp(argv[1], "--replay-notice-test");
	if (argc > 1 && !notice_test && (argc != 3 || std::strcmp(argv[1], "--replay-notice-pictures"))) {
		fprintf(stderr, "usage: host_graphics_test [--menu-viewport | --replay-hud-state | --replay-notice-test | --replay-notice-pictures output-directory]\n");
		return 2;
	}
	SDL_SetHint(SDL_HINT_MAC_BACKGROUND_APP, "1");
	assert(SDL_Init(SDL_INIT_VIDEO));
	if (argc == 3 || notice_test) {
		auto *window = SDL_CreateWindow("Replay notice manual inspection", 1280, 720, SDL_WINDOW_HIDDEN);
		auto *renderer = window ? SDL_CreateRenderer(window, "software") : nullptr;
		const bool saved = renderer && (notice_test ? replay_notice_checks(window, renderer) &&
			replay_wheel_artwork_check(window, renderer)
			: replay_notice_pictures(window, renderer, argv[2]));
		if (!renderer) fprintf(stderr, "Replay notice export: %s\n", SDL_GetError());
		SDL_DestroyRenderer(renderer);
		SDL_DestroyWindow(window);
		SDL_Quit();
		if (saved && notice_test) puts("Replay progress: updates, persistence, menu visibility, toast coexistence and game-viewport anchoring passed");
		return saved ? 0 : 1;
	}
	split_screen_checks();
	auto *window = SDL_CreateWindow("Graphics regression tests", 1280, 720, SDL_WINDOW_HIDDEN);
	assert(window);
	auto *renderer = SDL_CreateRenderer(window, nullptr);
	assert(renderer);
	compose_checks(renderer);
	menu_checks(window, renderer);
	triple_display_menu_checks(window);
	SDL_DestroyRenderer(renderer);
	renderer = SDL_CreateRenderer(window, "gpu");
	if (!renderer) fprintf(stderr, "GPU graphics tests: %s\n", SDL_GetError());
	assert(renderer);
	compose_checks(renderer);
	crt_checks(renderer);
	SDL_DestroyRenderer(renderer);
	SDL_DestroyWindow(window);
	SDL_Quit();
	printf("Host graphics: split-screen pixels/layouts/letterboxing, persistent notice overlay, compose rounding boundaries, notice timing, menu pause, FPS coexistence and GPU CRT colours/brightness/gamma passed\n");
}
