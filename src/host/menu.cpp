#include "menu.h"
#include "cabinet_display.h"
#include <limits>
#include <RmlUi/Core.h>
#include "RmlUi_Platform_SDL.h"
#include "RmlUi_Renderer_SDL.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cmath>

namespace {

class menu_renderer final : public RenderInterface_SDL
{
public:
	menu_renderer(SDL_Renderer *renderer, menu_image image)
		: RenderInterface_SDL(renderer), image(std::move(image)) {}

	Rml::TextureHandle LoadTexture(Rml::Vector2i &dimensions, const Rml::String &source) override
	{
		if (source.ends_with("/replay-wheel.rom")) {
			dimensions = {image.width, image.height};
			const auto texture = GenerateTexture({image.rgba.data(), image.rgba.size()}, dimensions);
			if (!texture)
				fprintf(stderr, "menu: could not create replay input texture: %s\n", SDL_GetError());
			else {
				auto *sdl_texture = reinterpret_cast<SDL_Texture *>(texture);
				// ROM artwork uses straight alpha, including the wheel's softened edges.
				if (!SDL_SetTextureBlendMode(sdl_texture, SDL_BLENDMODE_BLEND))
					fprintf(stderr, "menu: could not set replay input texture blending: %s\n", SDL_GetError());
				if (!SDL_SetTextureScaleMode(sdl_texture, SDL_SCALEMODE_LINEAR))
					fprintf(stderr, "menu: could not set replay input texture scaling: %s\n", SDL_GetError());
			}
			return texture;
		}
		return RenderInterface_SDL::LoadTexture(dimensions, source);
	}

private:
	menu_image image;
};

std::string escape(const std::string &s)
{
	std::string o;
	for (char c : s) {
		if (c == '&') o += "&amp;";
		else if (c == '<') o += "&lt;";
		else if (c == '>') o += "&gt;";
		else o += c;
	}
	return o;
}

int first_selectable(const menu_page &p)
{
	for (size_t i = 0; i < p.items.size(); i++)
		if (!p.items[i].info) return int(i);
	return 0;
}

struct menu_render_area
{
	int width, height, left, top;
	int picture_left, picture_width;
};

bool get_menu_render_area(SDL_Renderer *renderer, float aspect, menu_render_area &area)
{
	int width = 0, height = 0;
	if (!SDL_GetRenderOutputSize(renderer, &width, &height)) {
		fprintf(stderr, "menu: render output size: %s\n", SDL_GetError());
		return false;
	}
	if (width <= 0 || height <= 0) {
		fprintf(stderr, "menu: invalid render output size %dx%d\n", width, height);
		return false;
	}
	int logical_width = 0, logical_height = 0;
	SDL_RendererLogicalPresentation presentation = SDL_LOGICAL_PRESENTATION_DISABLED;
	if (!SDL_GetRenderLogicalPresentation(renderer, &logical_width, &logical_height, &presentation)) {
		fprintf(stderr, "menu: get logical presentation: %s\n", SDL_GetError());
		return false;
	}
	const bool logical_picture = presentation == SDL_LOGICAL_PRESENTATION_LETTERBOX &&
		logical_width > 0 && logical_height > 0 &&
		(aspect <= 0 || std::fabs(float(logical_width) / logical_height - aspect) < 0.002f);
	if (aspect <= 0)
		aspect = logical_picture ? float(logical_width) / logical_height :
			std::clamp(float(width) / height, 4.0f / 3.0f, 48.0f / 9.0f);
	SDL_FRect picture;
	if (logical_picture) {
		if (!SDL_GetRenderLogicalPresentationRect(renderer, &picture)) {
			fprintf(stderr, "menu: get picture bounds: %s\n", SDL_GetError());
			return false;
		}
	} else {
		picture = cabinet_picture_rect({0, 0, width, height}, aspect);
	}
	const int left = int(std::lround(picture.x)), top = int(std::lround(picture.y));
	const int picture_width = int(std::lround(picture.w)), picture_height = int(std::lround(picture.h));
	if (picture_width <= 0 || picture_height <= 0) {
		fprintf(stderr, "menu: invalid picture size %dx%d\n", picture_width, picture_height);
		return false;
	}
	area = {picture_width, picture_height, left, top, left, picture_width};
	if (aspect >= 48.0f / 9.0f) {
		area.width = std::min(area.width, int(std::lround(area.height * 16.0f / 9.0f)));
		area.left = left + (area.picture_width - area.width) / 2;
	}
	return true;
}

} // namespace

// Mouse over a row selects it; a click selects and uses it. A row that comes under a pointer at rest (the page scrolled
// or was built again) selects itself only after the pointer moves: else a key, pad or wheel move that scrolled the page
// made the row under the pointer take the selection back: the cursor jumped, and did not wrap.
struct menu_listener : Rml::EventListener
{
	game_menu *menu = nullptr;
	void ProcessEvent(Rml::Event &ev) override
	{
		if (ev.GetId() == Rml::EventId::Mouseover && !menu->m_pointer_moved) return;
		Rml::Element *e = ev.GetTargetElement();
		while (e && !e->IsClassSet("row")) e = e->GetParentNode();
		if (!e || e->IsClassSet("info")) return;
		const int i = atoi(e->GetId().c_str() + 1);
		menu->select(i, false);
		if (ev.GetId() == Rml::EventId::Click) {
			const menu_item &it = menu->m_stack.back().items[i];
			Rml::Element *t = ev.GetTargetElement();
			if (it.activate) menu->activate();
			else if (it.change) menu->click_change(t && t->IsClassSet("back") ? -1 : +1);   // (the "<" steps back)
		}
	}
};

struct game_menu::impl
{
	SDL_Window *win = nullptr;
	SDL_Renderer *ren = nullptr;
	std::unique_ptr<SystemInterface_SDL> sys;
	std::unique_ptr<RenderInterface_SDL> gfx;
	Rml::Context *ctx = nullptr;
	Rml::ElementDocument *doc = nullptr;
	Rml::ElementDocument *overlay = nullptr;   // drawn over the game, menu or not (the FPS)
	SDL_FRect overlay_viewport{};
	float overlay_scale = 0;
	bool rows_dirty = true;
	menu_listener listener;
};

game_menu::game_menu() : m(std::make_unique<impl>()) {}

game_menu::~game_menu()
{
	stop_text_capture();
	if (m->ctx) {
		Rml::RemoveContext(m->ctx->GetName());
		Rml::Shutdown();
	}
}

bool game_menu::ready() const { return m->doc != nullptr; }

void game_menu::set_fps(const std::string &text)
{
	if (!m->overlay || text == m_fps) return;
	m_fps = text;
	if (Rml::Element *e = m->overlay->GetElementById("fps")) e->SetInnerRML(escape(text));
	show_overlay();
}

void game_menu::show_overlay()
{
	if (!m->overlay) return;
	const bool visible_inputs = !m_open && m_replay_inputs_visible && m_replay_inputs_enabled;
	const bool visible_notice = !m_notice.empty() && (!m_open || m_notice_over_menu) &&
		(m_notice_style != notice_style::progress || m_replay_inputs_enabled);
	if (Rml::Element *e = m->overlay->GetElementById("fps"))
		e->SetProperty("visibility", m_open || m_fps.empty() ? "hidden" : "visible");
	if (Rml::Element *e = m->overlay->GetElementById("toast"))
		e->SetProperty("visibility", m_open ? "hidden" : "visible");
	if (Rml::Element *e = m->overlay->GetElementById("notice"))
		e->SetProperty("visibility", visible_notice ? "visible" : "hidden");
	if (Rml::Element *e = m->overlay->GetElementById("replay-inputs"))
		e->SetProperty("visibility", visible_inputs ? "visible" : "hidden");
	if ((m_open && !visible_notice) ||
		(m_fps.empty() && !visible_notice && !m_toast_until && !visible_inputs))
		m->overlay->Hide();
	else m->overlay->Show();
}

bool game_menu::set_notice(const std::string &text, bool over_menu, notice_style style)
{
	if (!m->overlay) return false;
	auto *element = m->overlay->GetElementById("notice");
	if (!element) return false;
	if (text == m_notice && over_menu == m_notice_over_menu && style == m_notice_style) return true;
	m_notice = text;
	m_notice_over_menu = over_menu;
	m_notice_style = style;
	element->SetClass("notification", style == notice_style::notification);
	element->SetClass("progress", style == notice_style::progress);
	element->SetInnerRML(text.empty() ? "" : "<span>" + escape(text) + "</span>");
	show_overlay();
	return true;
}

bool game_menu::set_replay_progress(double fraction, const std::string &speed, const std::string &elapsed, const std::string &duration)
{
	if (!m->overlay || !std::isfinite(fraction) || fraction < 0 || fraction > 1 || speed.empty() || elapsed.empty() || duration.empty()) return false;
	auto *notice = m->overlay->GetElementById("notice");
	if (!notice) return false;
	if (m_notice_style != notice_style::progress) {
		notice->SetClass("notification", false);
		notice->SetClass("progress", true);
		notice->SetInnerRML("<div id=\"replay-elapsed\"></div><div id=\"replay-track\"><div id=\"replay-fill\"></div>"
			"<div id=\"replay-marker\"></div></div><div id=\"replay-duration\"></div>");
	}
	auto *fill = notice->GetElementById("replay-fill");
	auto *marker = notice->GetElementById("replay-marker");
	auto *total = notice->GetElementById("replay-duration");
	auto *current = notice->GetElementById("replay-elapsed");
	if (!fill || !marker || !total || !current) return false;
	const Rml::Property position(float(fraction * 100), Rml::Unit::PERCENT);
	fill->SetProperty(Rml::PropertyId::Width, position);
	marker->SetProperty(Rml::PropertyId::Left, position);
	const auto label = escape(speed), time = escape(duration);
	if (marker->GetInnerRML() != label) marker->SetInnerRML(label);
	if (total->GetInnerRML() != time) total->SetInnerRML(time);
	const auto elapsed_time = escape(elapsed);
	if (current->GetInnerRML() != elapsed_time) current->SetInnerRML(elapsed_time);
	m_notice = duration;
	m_notice_over_menu = false;
	m_notice_style = notice_style::progress;
	show_overlay();
	return true;
}

bool game_menu::set_replay_inputs(float steering, float accelerator, float brake)
{
	if (!m->overlay || !std::isfinite(steering) || !std::isfinite(accelerator) || !std::isfinite(brake))
		return false;
	auto *panel = m->overlay->GetElementById("replay-inputs");
	auto *spokes = m->overlay->GetElementById("replay-wheel-spokes");
	auto *accelerator_fill = m->overlay->GetElementById("replay-accelerator-fill");
	auto *brake_fill = m->overlay->GetElementById("replay-brake-fill");
	if (!panel || !spokes || !accelerator_fill || !brake_fill) return false;

	steering = std::clamp(steering, -1.0f, 1.0f);
	accelerator = std::clamp(accelerator, 0.0f, 1.0f);
	brake = std::clamp(brake, 0.0f, 1.0f);
	const bool was_visible = m_replay_inputs_visible;
	if (!was_visible || steering != m_replay_input_values[0] ||
		accelerator != m_replay_input_values[1] || brake != m_replay_input_values[2]) {
		const auto percent = [](float value) {
			return Rml::Property(value * 100.0f, Rml::Unit::PERCENT);
		};
		const float degrees = steering * 120.0f;
		const Rml::String rotation = "rotate(" + std::to_string(degrees) + "deg)";
		if (!spokes->SetProperty("transform", rotation) ||
			!accelerator_fill->SetProperty(Rml::PropertyId::Height, percent(accelerator)) ||
			!brake_fill->SetProperty(Rml::PropertyId::Height, percent(brake))) return false;
		m_replay_input_values = {steering, accelerator, brake};
	}
	if (!was_visible && !panel->SetProperty("visibility", !m_open && m_replay_inputs_enabled ? "visible" : "hidden")) return false;
	m_replay_inputs_visible = true;
	if (!was_visible) show_overlay();
	return true;
}

void game_menu::clear_replay_inputs()
{
	if (!m_replay_inputs_visible) return;
	m_replay_inputs_visible = false;
	if (auto *panel = m->overlay ? m->overlay->GetElementById("replay-inputs") : nullptr)
		panel->SetProperty("visibility", "hidden");
	show_overlay();
}

void game_menu::toggle_replay_inputs()
{
	m_replay_inputs_enabled = !m_replay_inputs_enabled;
	show_overlay();
}

void game_menu::toast(const std::string &text, double seconds, toast_side side)
{
	if (!m->overlay) return;
	if (Rml::Element *e = m->overlay->GetElementById("toast")) {
		e->SetClass("left", side == toast_side::left);
		e->SetInnerRML(text.empty() ? "" : "<span>" + escape(text) + "</span>");
	}
	m_toast_until = 0;
	m_toast_wait = text.empty() ? 0 : seconds;   // (counted from when it can be seen: render)
	show_overlay();
}

void game_menu::set_footer(const std::string &text)
{
	if (m->doc)
		if (Rml::Element *e = m->doc->GetElementById("ver")) e->SetInnerRML(escape(text));
}

bool game_menu::init(SDL_Window *win, SDL_Renderer *ren, const std::string &assets,
	menu_image replay_wheel)
{
	m->win = win;
	m->ren = ren;
	m->sys = std::make_unique<SystemInterface_SDL>(win);
	const bool rom_inputs = !replay_wheel.rgba.empty();
	if (rom_inputs && (replay_wheel.width <= 0 || replay_wheel.height <= 0 ||
		size_t(replay_wheel.width) * size_t(replay_wheel.height) != replay_wheel.rgba.size() / 4 ||
		replay_wheel.rgba.size() % 4)) {
		fprintf(stderr, "menu: invalid replay wheel artwork\n");
		return false;
	}
	m->gfx = std::make_unique<menu_renderer>(ren, std::move(replay_wheel));
	Rml::SetSystemInterface(m->sys.get());
	Rml::SetRenderInterface(m->gfx.get());
	if (!Rml::Initialise()) return false;
	for (const char *f : { "BarlowCondensed-Medium.ttf", "BarlowCondensed-SemiBold.ttf", "BarlowCondensed-BoldItalic.ttf" })
		if (!Rml::LoadFontFace(assets + "/fonts/" + f)) return false;
	int w = 0, h = 0;
	SDL_GetWindowSizeInPixels(win, &w, &h);
	m->ctx = Rml::CreateContext("menu", Rml::Vector2i(w, h));
	if (!m->ctx) return false;
	m->doc = m->ctx->LoadDocument(assets + "/ui/menu.rml");
	if (!m->doc) return false;
	m->overlay = m->ctx->LoadDocument(assets + "/ui/overlay.rml");   // optional
	if (m->overlay && !m->overlay->GetElementById("game-overlay")) {
		fprintf(stderr, "menu: missing game overlay viewport element\n");
		return false;
	}
	if (m->overlay && rom_inputs) {
		auto *panel = m->overlay->GetElementById("replay-inputs");
		auto *wheel = m->overlay->GetElementById("replay-wheel");
		if (!panel || !wheel) {
			fprintf(stderr, "menu: missing replay wheel artwork elements\n");
			return false;
		}
		panel->SetClass("rom-inputs", true);
		wheel->SetInnerRML("<img id=\"replay-wheel-spokes\" src=\"replay-wheel.rom\" />");
	}
#ifdef __ANDROID__
	if (m->overlay) m->overlay->SetClass("android", true);
#endif
	m->listener.menu = this;
	m->doc->AddEventListener(Rml::EventId::Mouseover, &m->listener);
	m->doc->AddEventListener(Rml::EventId::Click, &m->listener);
	return true;
}

void game_menu::open(menu_page root, bool paused)
{
	// (a notice up: hidden with the overlay while the menu is open, the rest of its time counted from when it closes)
	if (m_toast_until) {
		const uint64_t now = SDL_GetTicks();
		if (m_toast_until > now) { m_toast_wait = double(m_toast_until - now) / 1000.0; m_toast_until = 0; }
		else toast("");
	}
	if (!ready()) return;
	m->doc->GetElementById("title")->SetInnerRML(paused ? "PAUSED" : "MENU");
	m_stack = { std::move(root) };
	m_sel_stack.clear();
	m_sel = first_selectable(m_stack.back());
	build();
	m->doc->Show();
	m_open = true;
	show_overlay();   // (the FPS and a notice: not over the menu)
	SDL_ShowCursor();
}

void game_menu::close()
{
	if (!ready()) return;
	stop_text_capture();
	m_capture = nullptr;
	if (auto c = std::exchange(m_capture_cancel, nullptr)) c();
	m->doc->Hide();
	m_open = false;
	show_overlay();
	m_stack.clear();
	SDL_HideCursor();
}

void game_menu::push(menu_page p)
{
	m_sel_stack.push_back(m_sel);
	m_stack.push_back(std::move(p));
	m_sel = first_selectable(m_stack.back());
	build();
}

void game_menu::pop()
{
	stop_text_capture();
	m_capture = nullptr;
	if (auto c = std::exchange(m_capture_cancel, nullptr)) c();
	if (m_stack.size() <= 1) { close(); return; }
	m_stack.pop_back();
	m_sel = m_sel_stack.back();
	m_sel_stack.pop_back();
	build();
}

void game_menu::replace(menu_page p, int sel)
{
	if (m_stack.empty()) return;
	m_stack.back() = std::move(p);
	const menu_page &q = m_stack.back();
	m_sel = sel >= 0 && sel < int(q.items.size()) && !q.items[sel].info ? sel : first_selectable(q);
	if (m_open) build();
}

void game_menu::refresh()
{
	if (m_open) build();
}

void game_menu::build()
{
	const menu_page &p = m_stack.back();
	std::string crumb;
	for (size_t i = 1; i < m_stack.size(); i++) crumb += (i > 1 ? "  /  " : "") + m_stack[i].name;
	m->doc->GetElementById("crumb")->SetInnerRML(escape(crumb));
	std::string rml;
	for (size_t i = 0; i < p.items.size(); i++) {
		const menu_item &it = p.items[i];
		rml += "<div class=\"row" + std::string(it.info ? " info" : "") + (it.heading ? " heading" : "") + (it.sub ? " sub" : "") +
			   (it.separated ? " separated" : "") + (it.value ? " with-value" : "") + (int(i) == m_sel ? " selected" : "") +
			   "\" id=\"r" + std::to_string(i) + "\"><span class=\"label\">" + escape(it.label) + "</span>";
		if (it.value) {
			rml += "<span class=\"value\">";
			const bool arrows = it.change && !(m_capture && int(i) == m_sel);   // (not while it's being typed into)
			if (arrows) rml += "<span class=\"arrow back\">&lt;&nbsp;&nbsp;</span>";
			rml += escape(it.value());
			if (arrows) rml += "<span class=\"arrow\">&nbsp;&nbsp;&gt;</span>";
			rml += "</span>";
		}
		rml += "</div>";
		if (it.below)
			if (const std::string b = it.below(); !b.empty()) rml += "<div class=\"row info error\"><span class=\"label\">" + escape(b) + "</span></div>";
	}
	m->doc->GetElementById("rows")->SetInnerRML(rml);
	m->rows_dirty = true;
	m_pointer_moved = false;   // (new rows under a pointer at rest)
	scroll_to_selected();
	show_help();
}

// Long pages scroll inside #rows: keep the selected row in view.
void game_menu::scroll_to_selected()
{
	if (auto *e = m->doc->GetElementById("r" + std::to_string(m_sel))) {
		m->doc->UpdateDocument();
		e->ScrollIntoView({Rml::ScrollAlignment::Nearest});
	}
}

void game_menu::capture(std::string prompt, std::function<bool(const SDL_Event &)> on_event, std::function<void()> on_cancel)
{
	m_capture_prompt = std::move(prompt);
	m_capture = std::move(on_event);
	m_capture_cancel = std::move(on_cancel);
	show_help();
}

bool game_menu::capture_text(std::string prompt, std::function<bool(const SDL_Event &)> on_event, std::function<void()> on_cancel)
{
	if (!SDL_StartTextInput(m->win)) {
		fprintf(stderr, "menu: cannot start text input: %s\n", SDL_GetError());
		return false;
	}
	m_text_capture = true;
	capture(std::move(prompt), std::move(on_event), std::move(on_cancel));
	return true;
}

void game_menu::stop_text_capture()
{
	if (m_text_capture && !SDL_StopTextInput(m->win))
		fprintf(stderr, "menu: cannot stop text input: %s\n", SDL_GetError());
	m_text_capture = false;
}

void game_menu::show_help()
{
	if (m_capture) {
		m->doc->GetElementById("note")->SetInnerRML("<span class=\"key\">" + escape(m_capture_prompt) + "</span>");
		return;
	}
	const menu_page &p = m_stack.back();
	const std::string &h = m_sel < int(p.items.size()) && !p.items[m_sel].help.empty() ? p.items[m_sel].help : p.note;
	m->doc->GetElementById("note")->SetInnerRML(escape(h));
}

void game_menu::select(int i, bool scroll)
{
	const menu_page &p = m_stack.back();
	if (i < 0 || i >= int(p.items.size()) || p.items[i].info || i == m_sel) return;
	if (auto *old = m->doc->GetElementById("r" + std::to_string(m_sel))) old->SetClass("selected", false);
	m_sel = i;
	if (auto *e = m->doc->GetElementById("r" + std::to_string(m_sel))) e->SetClass("selected", true);
	if (scroll) scroll_to_selected();
	show_help();
}

void game_menu::move(int d)
{
	const menu_page &p = m_stack.back();
	const int n = int(p.items.size());
	int i = m_sel;
	for (int k = 0; k < n; k++) {
		i = (i + d + n) % n;
		if (!p.items[i].info) { select(i); return; }
	}

}

bool game_menu::update_page(menu_page page)
{
	if (!m_open || m_capture || m_stack.empty() || m_stack.back().name != page.name) return false;
	const auto &old = m_stack.back().items;
	const std::string label = m_sel >= 0 && size_t(m_sel) < old.size() ? old[m_sel].label : "";
	int selected = 0;
	for (size_t i = 0; i < page.items.size(); i++)
		if (!page.items[i].info && page.items[i].label == label) { selected = int(i); break; }
	replace(std::move(page), selected);
	return true;
}

// A click on a choice: "<" steps back, the rest of the row forward; at either end a click goes round
// to the other (choices that stop at their ends, a render scale at 6x or the hardest difficulty, were
// stuck there for a mouse: every click stepped forward, even on "<". vf3-recomp #3)
void game_menu::click_change(int d)
{
	// (a change that restarts the game closes the menu, a rebuilt page can be shorter: then it's done,
	// not read from a page that's gone. Play style crashed the game on a click)
	auto value = [&] {
		if (m_stack.empty() || size_t(m_sel) >= m_stack.back().items.size()) return std::string("\x01gone");
		const menu_item &it = m_stack.back().items[m_sel];
		return it.value ? it.value() : std::string();
	};
	const std::string was = value();
	change(d);
	if (value() != was) return;
	for (int n = 0; n < 64; n++) { const std::string at = value(); if (at == "\x01gone") break; change(-d); if (value() == at) break; }
}

void game_menu::change(int d)
{
	if (m_stack.empty() || size_t(m_sel) >= m_stack.back().items.size()) return;   // (no page open: nothing to change)
	auto f = m_stack.back().items[m_sel].change;   // a copy: it may rebuild the pages
	if (!f) return;
	f(d);
	refresh();
}

// A binding back to none: Delete on a keyboard, Y on a pad, with its row selected (not Esc or
// Backspace, which go back a page, nor B)
void game_menu::clear()
{
	if (m_stack.empty() || size_t(m_sel) >= m_stack.back().items.size()) return;   // (no page open: nothing to change)
	auto f = m_stack.back().items[m_sel].clear;
	if (!f) return;
	f();
	refresh();
}

void game_menu::activate()
{
	const menu_item &it = m_stack.back().items[m_sel];
	if (it.activate) {
		auto f = it.activate;                     // a copy: it may push, pop or close
		f();
		if (m_open) refresh();
	} else if (it.change)
		change(+1);
}

bool game_menu::handle_event(const SDL_Event &e)
{
	if (!m_open) return false;
	if (m_capture) {
		switch (e.type) {
		case SDL_EVENT_KEY_DOWN:
			if (e.key.repeat && !m_text_capture) return true;
			if (e.key.scancode == SDL_SCANCODE_ESCAPE) { stop_text_capture(); m_capture = nullptr; if (auto c = std::exchange(m_capture_cancel, nullptr)) c(); build(); return true; }
			[[fallthrough]];
		case SDL_EVENT_TEXT_INPUT:
		case SDL_EVENT_GAMEPAD_BUTTON_DOWN: case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
			auto f = m_capture;
			if (f(e)) { stop_text_capture(); m_capture = nullptr; m_capture_cancel = nullptr; build(); }
			return true;
		}
		case SDL_EVENT_KEY_UP: case SDL_EVENT_GAMEPAD_BUTTON_UP:
		case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_BUTTON_UP: case SDL_EVENT_MOUSE_WHEEL:
			return true;
		default:
			break;
		}
	}
	switch (e.type) {
	case SDL_EVENT_KEY_DOWN: case SDL_EVENT_GAMEPAD_BUTTON_DOWN: case SDL_EVENT_GAMEPAD_AXIS_MOTION: case SDL_EVENT_MOUSE_WHEEL:
		m_pointer_moved = false;   // (the keys, the pad and the wheel move the selection; the pointer's row does not)
		break;
	default:
		break;
	}
	switch (e.type) {
	case SDL_EVENT_KEY_DOWN:
		switch (e.key.scancode) {
		case SDL_SCANCODE_UP: move(-1); break;
		case SDL_SCANCODE_DOWN: move(+1); break;
		case SDL_SCANCODE_LEFT: change(-1); break;
		case SDL_SCANCODE_RIGHT: change(+1); break;
		case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: case SDL_SCANCODE_SPACE:
			if (!e.key.repeat) activate();
			break;
		case SDL_SCANCODE_ESCAPE: case SDL_SCANCODE_BACKSPACE:
			if (!e.key.repeat) pop();
			break;
		case SDL_SCANCODE_DELETE:
			if (!e.key.repeat) clear();
			break;
		default: break;
		}
		return true;
	case SDL_EVENT_KEY_UP:
		return true;
	case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
		switch (e.gbutton.button) {
		case SDL_GAMEPAD_BUTTON_DPAD_UP: move(-1); break;
		case SDL_GAMEPAD_BUTTON_DPAD_DOWN: move(+1); break;
		case SDL_GAMEPAD_BUTTON_DPAD_LEFT: change(-1); break;
		case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: change(+1); break;
		case SDL_GAMEPAD_BUTTON_SOUTH: activate(); break;
		case SDL_GAMEPAD_BUTTON_EAST: pop(); break;
		case SDL_GAMEPAD_BUTTON_NORTH: clear(); break;
		case SDL_GAMEPAD_BUTTON_START: case SDL_GAMEPAD_BUTTON_BACK: case SDL_GAMEPAD_BUTTON_GUIDE: case SDL_GAMEPAD_BUTTON_TOUCHPAD: close(); break;
		default: break;
		}
		return true;
	case SDL_EVENT_GAMEPAD_BUTTON_UP:
		return true;
	case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
		// the left stick moves like the d-pad, once per push
		const int dir = e.gaxis.value < -16000 ? -1 : e.gaxis.value > 16000 ? 1 : 0;
		if (e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTY) {
			if (dir && dir != m_stick_y) move(dir);
			m_stick_y = dir;
		} else if (e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX) {
			if (dir && dir != m_stick_x) change(dir);
			m_stick_x = dir;
		}
		return true;
	}
	case SDL_EVENT_MOUSE_MOTION: {
		if (m_capture) return true;   // (typing into a row: the pointer doesn't move the selection off it)
		menu_render_area area;
		if (!get_menu_render_area(m->ren, m_picture_aspect, area)) return true;
		const float d = SDL_GetWindowPixelDensity(m->win);
		m_pointer_moved = true;
		m->ctx->ProcessMouseMove(int(e.motion.x * d) - area.left, int(e.motion.y * d) - area.top, 0);
		// (the pointer moved inside the row that came under it at rest: no Mouseover, so select that row here)
		for (Rml::Element *h = m->ctx->GetHoverElement(); h; h = h->GetParentNode())
			if (h->IsClassSet("row")) { if (!h->IsClassSet("info")) select(atoi(h->GetId().c_str() + 1), false); break; }
		return true;
	}
	case SDL_EVENT_MOUSE_BUTTON_DOWN:
		if (e.button.button == SDL_BUTTON_LEFT) m->ctx->ProcessMouseButtonDown(0, 0);
		else if (e.button.button == SDL_BUTTON_RIGHT) pop();
		return true;
	case SDL_EVENT_MOUSE_BUTTON_UP:
		if (e.button.button == SDL_BUTTON_LEFT) m->ctx->ProcessMouseButtonUp(0, 0);
		return true;
	case SDL_EVENT_MOUSE_WHEEL:
		if (e.wheel.y) move(e.wheel.y > 0 ? -1 : +1);
		return true;
	default:
		return false;
	}
}

void game_menu::render(const SDL_FRect *game_viewport)
{
	if (!m->ctx) return;   // (no menu: its files weren't found)
	if (m_toast_wait > 0 && !m_open) { m_toast_until = SDL_GetTicks() + uint64_t(m_toast_wait * 1000); m_toast_wait = 0; show_overlay(); }
	if (m_toast_until && SDL_GetTicks() >= m_toast_until) toast("");
	const bool visible_notice = !m_notice.empty() &&
		(m_notice_style != notice_style::progress || m_replay_inputs_enabled);
	if (!m_open && m_fps.empty() && !visible_notice && !m_toast_until &&
		!(m_replay_inputs_visible && m_replay_inputs_enabled)) return;
	// The menu uses the picture, with triple displays bound to their center panel.
	int lw = 0, lh = 0;
	SDL_RendererLogicalPresentation mode = SDL_LOGICAL_PRESENTATION_DISABLED;
	if (!SDL_GetRenderLogicalPresentation(m->ren, &lw, &lh, &mode)) {
		fprintf(stderr, "menu: get logical presentation: %s\n", SDL_GetError());
		return;
	}
	auto restore_presentation = [&] {
		if (!SDL_SetRenderLogicalPresentation(m->ren, lw, lh, mode))
			fprintf(stderr, "menu: restore logical presentation: %s\n", SDL_GetError());
	};
	menu_render_area area;
	if (!get_menu_render_area(m->ren, m_picture_aspect, area)) {
		return;
	}
	if (!SDL_SetRenderLogicalPresentation(m->ren, 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED)) {
		fprintf(stderr, "menu: disable logical presentation: %s\n", SDL_GetError());
		return;
	}
	SDL_Rect previous_viewport;
	const bool viewport_set = SDL_RenderViewportSet(m->ren);
	if (!SDL_GetRenderViewport(m->ren, &previous_viewport)) {
		fprintf(stderr, "menu: get viewport: %s\n", SDL_GetError());
		restore_presentation();
		return;
	}
	SDL_FRect requested_overlay_viewport{0, 0, float(area.width), float(area.height)};
	if (game_viewport)
		requested_overlay_viewport = SDL_FRect{
			game_viewport->x - area.left, game_viewport->y - area.top, game_viewport->w, game_viewport->h
		};
	if (!std::isfinite(requested_overlay_viewport.x) || !std::isfinite(requested_overlay_viewport.y) ||
		!std::isfinite(requested_overlay_viewport.w) || !std::isfinite(requested_overlay_viewport.h) ||
		requested_overlay_viewport.w <= 0 || requested_overlay_viewport.h <= 0) {
		fprintf(stderr, "menu: invalid game overlay viewport\n");
		restore_presentation();
		return;
	}
	SDL_FRect overlay_viewport{
		std::max(0.0f, requested_overlay_viewport.x),
		std::max(0.0f, requested_overlay_viewport.y),
		0.0f,
		0.0f
	};
	const float overlay_right = std::min(float(area.width), requested_overlay_viewport.x + requested_overlay_viewport.w);
	const float overlay_bottom = std::min(float(area.height), requested_overlay_viewport.y + requested_overlay_viewport.h);
	overlay_viewport.w = overlay_right - overlay_viewport.x;
	overlay_viewport.h = overlay_bottom - overlay_viewport.y;
	if (overlay_viewport.w <= 0 || overlay_viewport.h <= 0) {
		fprintf(stderr, "menu: game overlay viewport outside menu bounds\n");
		restore_presentation();
		return;
	}
	const float overlay_scale = requested_overlay_viewport.h / float(area.height);
	if (!std::isfinite(overlay_scale) || overlay_scale <= 0) {
		fprintf(stderr, "menu: invalid game overlay scale\n");
		restore_presentation();
		return;
	}
	// Keep layout in menu dp units, then scale only the overlay into the game picture.
	if (m->overlay && (m->overlay_viewport.x != overlay_viewport.x || m->overlay_viewport.y != overlay_viewport.y ||
		m->overlay_viewport.w != overlay_viewport.w || m->overlay_viewport.h != overlay_viewport.h ||
		m->overlay_scale != overlay_scale)) {
		auto *overlay = m->overlay->GetElementById("game-overlay");
		if (!overlay) {
			fprintf(stderr, "menu: missing game overlay viewport element\n");
			restore_presentation();
			return;
		}
		const auto px = [](float value) { return Rml::Property(value, Rml::Unit::PX); };
		if (!overlay->SetProperty(Rml::PropertyId::Left, px(overlay_viewport.x)) ||
			!overlay->SetProperty(Rml::PropertyId::Top, px(overlay_viewport.y)) ||
			!overlay->SetProperty(Rml::PropertyId::Width, px(overlay_viewport.w / overlay_scale)) ||
			!overlay->SetProperty(Rml::PropertyId::Height, px(overlay_viewport.h / overlay_scale)) ||
			!overlay->SetProperty("transform", "scale(" + std::to_string(overlay_scale) + ")")) {
			fprintf(stderr, "menu: could not position the game overlay\n");
			restore_presentation();
			return;
		}
		m->overlay_viewport = overlay_viewport;
		m->overlay_scale = overlay_scale;
	}
	const Rml::Vector2i size(area.width, area.height);
	const float dp_ratio = float(area.height) / 720.0f;
	const bool resized = m->ctx->GetDimensions() != size || m->ctx->GetDensityIndependentPixelRatio() != dp_ratio;
	m->ctx->SetDimensions(size);
	m->ctx->SetDensityIndependentPixelRatio(dp_ratio);
	m->ctx->Update();
	if (m_open) {
		auto *panel = m->doc->GetElementById("panel");
		auto *rows = m->doc->GetElementById("rows");
		auto *title = m->doc->GetElementById("title");
		if (!panel || !rows || !title) {
			fprintf(stderr, "menu: could not position menu rows\n");
			restore_presentation();
			return;
		}
		if (m->rows_dirty || resized) {
			auto text_width = [](auto &&self, Rml::Element *element) -> float {
				if (element->GetTagName() == "#text") {
					auto *text = static_cast<Rml::ElementText *>(element);
					Rml::String line;
					int length = 0;
					float width = 0;
					text->GenerateLine(line, length, width, 0, std::numeric_limits<float>::max(), 0, false, true, false);
					return width;
				}
				float width = 0;
				for (int i = 0; i < element->GetNumChildren(); ++i)
					width += self(self, element->GetChild(i));
				return width;
			};
			const float left = panel->GetAbsoluteLeft();
			const float width = left + panel->GetOffsetWidth();
			if (!rows->SetProperty(Rml::PropertyId::MarginLeft, Rml::Property(-left, Rml::Unit::PX)) ||
				!rows->SetProperty(Rml::PropertyId::Width, Rml::Property(width, Rml::Unit::PX)) ||
				!title->SetProperty(Rml::PropertyId::MarginLeft, Rml::Property(-left, Rml::Unit::PX)) ||
				!title->SetProperty(Rml::PropertyId::PaddingLeft, Rml::Property(left, Rml::Unit::PX)) ||
				!title->SetProperty(Rml::PropertyId::Width,
					Rml::Property(std::max(0.0f, area.width / 3.0f - left), Rml::Unit::PX))) {
				fprintf(stderr, "menu: could not position menu rows\n");
				restore_presentation();
				return;
			}
			for (int i = 0; i < rows->GetNumChildren(); ++i) {
				auto *row = rows->GetChild(i);
				if (!row->IsClassSet("row")) continue;
				const float indent = row->IsClassSet("error") ? 36 : row->IsClassSet("sub") ? 24 : 0;
				const float padding = left + (16 + indent) * dp_ratio;
				const bool short_row = !row->IsClassSet("with-value") && !row->IsClassSet("info");
				if (!row->SetProperty(Rml::PropertyId::PaddingLeft, Rml::Property(padding, Rml::Unit::PX)) ||
					(short_row && !row->SetProperty(Rml::PropertyId::Width,
						Rml::Property(std::min(width, padding + text_width(text_width, row) + 20 * dp_ratio), Rml::Unit::PX)))) {
					fprintf(stderr, "menu: could not position menu row\n");
					restore_presentation();
					return;
				}
			}
			m->rows_dirty = false;
			m->ctx->Update();
		}
	}
	if (!m_open && m_toast_until)
		if (auto *toast = m->overlay->GetElementById("toast")) {
			auto *notice = m->overlay->GetElementById("notice");
			const float bottom = notice && !m_notice.empty() && m_notice_style == notice_style::notification
				? overlay_viewport.y + overlay_viewport.h / overlay_scale - notice->GetAbsoluteOffset().y + 8 * dp_ratio
				: 40 * dp_ratio;
			toast->SetProperty(Rml::PropertyId::Bottom, Rml::Property(bottom, Rml::Unit::PX));
			m->ctx->Update();
		}
	if (m_open)
		if (auto *panel = m->doc->GetElementById("panel")) {
			auto *notice = m->overlay ? m->overlay->GetElementById("notice") : nullptr;
			const float notice_space = notice && m_notice_over_menu && !m_notice.empty()
				? float(area.height) - (overlay_viewport.y +
					(notice->GetAbsoluteOffset().y - overlay_viewport.y) * overlay_scale) : 0;
			panel->SetProperty(Rml::PropertyId::Bottom, Rml::Property(notice_space + 20 * dp_ratio, Rml::Unit::PX));
			m->ctx->Update();
		}
	if (m_open && resized) scroll_to_selected();
	m->gfx->BeginOverlay();
	if (m_open && area.picture_width > area.width) {
		Uint8 r, g, b, a;
		SDL_BlendMode blend;
		if (!SDL_GetRenderDrawColor(m->ren, &r, &g, &b, &a) || !SDL_GetRenderDrawBlendMode(m->ren, &blend)) {
			fprintf(stderr, "menu: get background draw state: %s\n", SDL_GetError());
			if (!SDL_SetRenderViewport(m->ren, viewport_set ? &previous_viewport : nullptr))
				fprintf(stderr, "menu: restore viewport: %s\n", SDL_GetError());
			restore_presentation();
			return;
		}
		const SDL_FRect left{float(area.picture_left), float(area.top),
			float(area.left - area.picture_left), float(area.height)};
		const SDL_FRect right{float(area.left + area.width), float(area.top),
			float(area.picture_left + area.picture_width - area.left - area.width), float(area.height)};
		// Continue the two endpoints of menu.rcss's shade gradient beyond the center display.
		const bool drawn = SDL_SetRenderDrawBlendMode(m->ren, SDL_BLENDMODE_BLEND) &&
			SDL_SetRenderDrawColor(m->ren, 0x04, 0x08, 0x18, 0xf2) && SDL_RenderFillRect(m->ren, &left) &&
			SDL_SetRenderDrawColor(m->ren, 0x04, 0x08, 0x18, 0x50) && SDL_RenderFillRect(m->ren, &right);
		if (!drawn) fprintf(stderr, "menu: draw background: %s\n", SDL_GetError());
		const bool color_restored = SDL_SetRenderDrawColor(m->ren, r, g, b, a);
		const bool blend_restored = SDL_SetRenderDrawBlendMode(m->ren, blend);
		if (!color_restored || !blend_restored)
			fprintf(stderr, "menu: restore background draw state: %s\n", SDL_GetError());
		if (!drawn) {
			if (!SDL_SetRenderViewport(m->ren, viewport_set ? &previous_viewport : nullptr))
				fprintf(stderr, "menu: restore viewport: %s\n", SDL_GetError());
			restore_presentation();
			return;
		}
	}
	const SDL_Rect viewport{area.left, area.top, area.width, area.height};
	if (!SDL_SetRenderViewport(m->ren, &viewport)) {
		fprintf(stderr, "menu: set viewport: %s\n", SDL_GetError());
		if (!SDL_SetRenderViewport(m->ren, viewport_set ? &previous_viewport : nullptr))
			fprintf(stderr, "menu: restore viewport: %s\n", SDL_GetError());
		restore_presentation();
		return;
	}
	m->ctx->Render();
	m->gfx->EndFrame();
	if (!SDL_SetRenderViewport(m->ren, viewport_set ? &previous_viewport : nullptr))
		fprintf(stderr, "menu: restore viewport: %s\n", SDL_GetError());
	restore_presentation();
}
