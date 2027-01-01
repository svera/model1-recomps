#include "menu.h"
#include "cabinet_display.h"
#include "menu_pixel_font.h"
#include <limits>
#include <RmlUi/Core.h>
#include "RmlUi_Platform_SDL.h"
#include "RmlUi_Renderer_SDL.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <charconv>
#include <unordered_set>
#include <utility>

namespace {

class menu_renderer final : public RenderInterface_SDL
{
public:
	menu_renderer(SDL_Renderer *renderer, menu_image image, menu_title_images titles)
		: RenderInterface_SDL(renderer), image(std::move(image)), titles(std::move(titles)) {}

	Rml::TextureHandle LoadTexture(Rml::Vector2i &dimensions, const Rml::String &source) override
	{
		const menu_image *title = nullptr;
		if (source.ends_with("/menu-title-paused.rom")) title = &titles.paused;
		else if (source.ends_with("/menu-title-menu.rom")) title = &titles.menu;
		else {
			const size_t slash = source.find_last_of("/\\");
			const std::string_view name(source.data() + (slash == std::string::npos ? 0 : slash + 1),
				source.size() - (slash == std::string::npos ? 0 : slash + 1));
			const std::string_view prefix = name.starts_with("menu-replay-glyph-") ? "menu-replay-glyph-" :
				name.starts_with("menu-small-glyph-") ? "menu-small-glyph-" :
				name.starts_with("menu-glyph-") ? "menu-glyph-" : "";
			if (!prefix.empty() && name.ends_with(".rom")) {
				const auto number = name.substr(prefix.size(), name.size() - prefix.size() - 4);
				int code = 0;
				const auto parsed = std::from_chars(number.data(), number.data() + number.size(), code);
				const auto &glyphs = prefix == "menu-small-glyph-" ? titles.descriptions :
					prefix == "menu-replay-glyph-" ? titles.replay_options : titles.options;
				if (parsed.ec == std::errc{} && parsed.ptr == number.data() + number.size() &&
					code >= 0x20 && code <= 0x7e && !glyphs[code - 0x20].rgba.empty())
					title = &glyphs[code - 0x20];
			}
		}
		if (title) {
			dimensions = {title->width, title->height};
			const auto texture = GenerateTexture({title->rgba.data(), title->rgba.size()}, dimensions);
			if (!texture)
				fprintf(stderr, "menu: could not create title texture: %s\n", SDL_GetError());
			else {
				pixel_font_textures.insert(texture);
				if (!SDL_SetTextureScaleMode(reinterpret_cast<SDL_Texture *>(texture), SDL_SCALEMODE_NEAREST))
					fprintf(stderr, "menu: could not set title texture scaling: %s\n", SDL_GetError());
			}
			return texture;
		}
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

	void RenderGeometry(Rml::CompiledGeometryHandle geometry, Rml::Vector2f translation, Rml::TextureHandle texture) override
	{
		if (pixel_font_textures.contains(texture)) {
			if (transform_active) {
				if (!transform_invertible) {
					fprintf(stderr, "menu: non-invertible pixel font transform\n");
					return;
				}
				const auto point = pixel_transform * Rml::Vector4f(translation.x, translation.y, 0, 1);
				if (point.w == 0) {
					fprintf(stderr, "menu: invalid pixel font transform\n");
					return;
				}
				const auto snapped = pixel_inverse * Rml::Vector4f(
					std::round(point.x / point.w) * point.w, std::round(point.y / point.w) * point.w, point.z, point.w);
				if (snapped.w == 0) {
					fprintf(stderr, "menu: invalid inverse pixel font transform\n");
					return;
				}
				translation = {snapped.x / snapped.w, snapped.y / snapped.w};
			} else {
				translation = {std::round(translation.x), std::round(translation.y)};
			}
		}
		RenderInterface_SDL::RenderGeometry(geometry, translation, texture);
	}

	void SetTransform(const Rml::Matrix4f *transform) override
	{
		RenderInterface_SDL::SetTransform(transform);
		transform_active = transform != nullptr;
		if (transform) {
			pixel_transform = *transform;
			pixel_inverse = *transform;
			transform_invertible = pixel_inverse.Invert();
		}
	}

	void ReleaseTexture(Rml::TextureHandle texture) override
	{
		pixel_font_textures.erase(texture);
		RenderInterface_SDL::ReleaseTexture(texture);
	}

private:
	menu_image image;
	menu_title_images titles;
	std::unordered_set<Rml::TextureHandle> pixel_font_textures;
	Rml::Matrix4f pixel_transform;
	Rml::Matrix4f pixel_inverse;
	bool transform_active = false;
	bool transform_invertible = false;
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

enum class rom_font { option, replay_option, description, hint };
constexpr size_t hint_glyph_advance_dp = 9;

float game_font_width_scale(float dp_ratio)
{
	// The arcade's 496-pixel-wide picture fills a 512-by-384 display.
	return dp_ratio * (720.0f / 384.0f) * (512.0f / 496.0f);
}

std::string rom_text(const std::string &text, bool enabled, rom_font font, bool *used_rom = nullptr)
{
	const bool description = font == rom_font::description || font == rom_font::hint;
	if (used_rom) *used_rom = false;
	if (!enabled) return escape(text);
	for (unsigned char c : text) {
		if (c < 0x20 || c == '\\' || c == '`' ||
			(description ? c > 0x7e : (c > 0x5f && (c < 'a' || c > 'z')))) {
			fprintf(stderr, "menu: text contains unsupported ROM font character 0x%02x; using standard font\n", c);
			return escape(text);
		}
	}
	if (used_rom) *used_rom = true;
	std::string rml;
	const std::string_view glyph_class = font == rom_font::hint ? "rom-hint-glyph" :
		description ? "rom-description-glyph" : "rom-option-glyph";
	const std::string_view glyph_prefix = description ? "menu-small-glyph-" :
		font == rom_font::replay_option ? "menu-replay-glyph-" : "menu-glyph-";
	for (size_t i = 0; i < text.size();) {
		if (text[i] == ' ') {
			rml += "<img class=\"" + std::string(glyph_class) + "\" src=\"" +
				std::string(glyph_prefix) + "32.rom\" alt=\" \" />";
			++i;
			continue;
		}
		const size_t end = text.find(' ', i);
		const size_t word_end = end == std::string::npos ? text.size() : end;
		// Match the glyph width and margin in menu.rcss so words wrap as units.
		const size_t glyph_advance_dp = font == rom_font::hint ? hint_glyph_advance_dp : description ? 13 : 14;
		const std::string_view word_class = font == rom_font::hint ? "rom-hint-word" :
			description ? "rom-description-word" : "rom-option-text-word";
		rml += "<span class=\"rom-option-word " + std::string(word_class) + "\" style=\"width: " +
			std::to_string((word_end - i) * glyph_advance_dp) + "dp;\">";
		for (; i < word_end; ++i) {
			const unsigned char c = static_cast<unsigned char>(text[i]);
			const unsigned char glyph = !description && c >= 'a' && c <= 'z' ? c - ('a' - 'A') : c;
			rml += "<img class=\"" + std::string(glyph_class) +
				std::string(!description && c == ',' ? " comma" : "") +
				"\" src=\"" + std::string(glyph_prefix) + std::to_string(glyph) +
				".rom\" alt=\"&#" + std::to_string(c) + ";\" />";
		}
		rml += "</span>";
	}
	return rml;
}

void set_option_border(Rml::Element *row, bool bordered)
{
	if (!row) return;
	Rml::ElementList glyphs;
	row->GetElementsByClassName(glyphs, "rom-option-glyph");
	const std::string_view from = bordered ? "menu-glyph-" : "menu-replay-glyph-";
	const std::string_view to = bordered ? "menu-replay-glyph-" : "menu-glyph-";
	for (auto *glyph : glyphs) {
		const auto source = glyph->GetAttribute<Rml::String>("src", "");
		if (source.starts_with(from))
			glyph->SetAttribute("src", std::string(to) + source.substr(from.size()));
	}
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
		Rml::Element *target = ev.GetTargetElement();
		Rml::Element *action = target;
		while (action && action != e && !action->IsClassSet("row-action")) action = action->GetParentNode();
		if (action && action != e)
			menu->select_action(action->GetAttribute<int>("data-action", 0));
		if (ev.GetId() == Rml::EventId::Click) {
			const menu_item &it = menu->m_stack.back().items[i];
			if (!it.actions.empty()) {
				if (action && action != e) menu->activate();
				return;
			}
			Rml::Element *t = target;
			bool back = false;
			for (; t && t != e; t = t->GetParentNode()) back |= t->IsClassSet("back");
			if (it.activate) menu->activate();
			else if (it.change) menu->click_change(back ? -1 : +1);   // (the "<" steps back)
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
	bool rom_titles = false;
	bool rom_options = false;
	bool rom_replay_options = false;
	bool rom_descriptions = false;
	SDL_FRect overlay_viewport{};
	float overlay_scale = 0;
	SDL_FRect fps_viewport{};
	float fps_scale = 0;
	bool rows_dirty = true;
	bool rom_layout_dirty = true;
	float rom_layout_ratio = 0;
	bool replay_layout_dirty = true;
	float replay_layout_ratio = 0;
	float replay_layout_scale = 0;
	std::string replay_speed, replay_elapsed, replay_duration;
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
	if (Rml::Element *e = m->overlay->GetElementById("fps"))
		e->SetInnerRML(rom_text(text, m->rom_options,
			m->rom_replay_options ? rom_font::replay_option : rom_font::option));
	m->replay_layout_dirty = true;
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
	if (m_notice_style == notice_style::progress && style != notice_style::progress) {
		element->RemoveProperty(Rml::PropertyId::Height);
		element->RemoveProperty(Rml::PropertyId::Left);
		element->RemoveProperty(Rml::PropertyId::Right);
	}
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
		m->replay_speed.clear();
		m->replay_elapsed.clear();
		m->replay_duration.clear();
	}
	auto *fill = notice->GetElementById("replay-fill");
	auto *marker = notice->GetElementById("replay-marker");
	auto *total = notice->GetElementById("replay-duration");
	auto *current = notice->GetElementById("replay-elapsed");
	if (!fill || !marker || !total || !current) return false;
	const Rml::Property position(float(fraction * 100), Rml::Unit::PERCENT);
	fill->SetProperty(Rml::PropertyId::Width, position);
	marker->SetProperty(Rml::PropertyId::Left, position);
	if (m->replay_speed != speed) {
		marker->SetInnerRML(rom_text(speed, m->rom_options, rom_font::option));
		m->replay_speed = speed;
		m->replay_layout_dirty = true;
	}
	if (m->replay_duration != duration) {
		total->SetInnerRML(rom_text(duration, m->rom_options,
			m->rom_replay_options ? rom_font::replay_option : rom_font::option));
		m->replay_duration = duration;
		m->replay_layout_dirty = true;
	}
	if (m->replay_elapsed != elapsed) {
		current->SetInnerRML(rom_text(elapsed, m->rom_options,
			m->rom_replay_options ? rom_font::replay_option : rom_font::option));
		m->replay_elapsed = elapsed;
		m->replay_layout_dirty = true;
	}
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
		e->SetInnerRML(text.empty() ? "" : "<span>" + rom_text(text, m->rom_options, rom_font::option) + "</span>");
	}
	m->replay_layout_dirty = true;
	m_toast_until = 0;
	m_toast_wait = text.empty() ? 0 : seconds;   // (counted from when it can be seen: render)
	show_overlay();
}

void game_menu::set_footer(const std::string &text)
{
	if (m->doc)
		if (Rml::Element *e = m->doc->GetElementById("ver")) {
			if (!m->rom_descriptions) {
				e->SetInnerRML(escape(text));
				return;
			}
			std::string rml;
			size_t start = 0;
			const std::string_view separator = "\xc2\xb7";
			for (size_t pos; (pos = text.find(separator, start)) != std::string::npos;) {
				rml += rom_text(text.substr(start, pos - start), true, rom_font::hint);
				rml += "<span class=\"rom-version-separator\">&#183;</span>";
				start = pos + separator.size();
			}
			rml += rom_text(text.substr(start), true, rom_font::hint);
			e->SetInnerRML(rml);
			m->rom_layout_dirty = true;
		}
}

bool game_menu::init(SDL_Window *win, SDL_Renderer *ren, const std::string &assets,
	menu_image replay_wheel, menu_title_images titles)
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
	const auto valid_image = [](const menu_image &image) {
		return image.width > 0 && image.height > 0 && image.rgba.size() % 4 == 0 &&
			size_t(image.width) * size_t(image.height) == image.rgba.size() / 4;
	};
	m->rom_titles = !titles.paused.rgba.empty() || !titles.menu.rgba.empty();
	if (m->rom_titles && (!valid_image(titles.paused) || !valid_image(titles.menu))) {
		fprintf(stderr, "menu: invalid ROM title artwork\n");
		return false;
	}
	m->rom_options = std::any_of(titles.options.begin(), titles.options.end(),
		[](const menu_image &image) { return !image.rgba.empty(); });
	if (m->rom_options)
		for (int c = 0x20; c <= 0x5f; c++)
			if (!valid_image(titles.options[c - 0x20]) ||
				titles.options[c - 0x20].width != 8 || titles.options[c - 0x20].height != 16) {
				fprintf(stderr, "menu: invalid ROM option glyph 0x%02x\n", c);
				return false;
			}
	m->rom_replay_options = std::any_of(titles.replay_options.begin(), titles.replay_options.end(),
		[](const menu_image &image) { return !image.rgba.empty(); });
	if (m->rom_replay_options) {
		if (!m->rom_options) {
			fprintf(stderr, "menu: replay glyphs require ROM option glyphs\n");
			return false;
		}
		for (int c = 0x20; c <= 0x5f; c++)
			if (!valid_image(titles.replay_options[c - 0x20]) ||
				titles.replay_options[c - 0x20].width != 8 || titles.replay_options[c - 0x20].height != 16) {
				fprintf(stderr, "menu: invalid ROM replay glyph 0x%02x\n", c);
				return false;
			}
	}
	m->rom_descriptions = std::any_of(titles.descriptions.begin(), titles.descriptions.end(),
		[](const menu_image &image) { return !image.rgba.empty(); });
	if (m->rom_descriptions)
		for (int c = 0x20; c <= 0x7e; c++)
			if (!valid_image(titles.descriptions[c - 0x20]) ||
				titles.descriptions[c - 0x20].width != 8 || titles.descriptions[c - 0x20].height != 8) {
				fprintf(stderr, "menu: invalid ROM description glyph 0x%02x\n", c);
				return false;
			}
	m->gfx = std::make_unique<menu_renderer>(ren, std::move(replay_wheel), std::move(titles));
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
	m->doc->SetClass("rom-titles", m->rom_titles);
	m->doc->SetClass("rom-options", m->rom_options);
	m->overlay = m->ctx->LoadDocument(assets + "/ui/overlay.rml");   // optional
	if (m->overlay && (!m->overlay->GetElementById("game-overlay") ||
		!m->overlay->GetElementById("fps-anchor"))) {
		fprintf(stderr, "menu: missing game overlay viewport element\n");
		return false;
	}
	if (m->overlay && (m->rom_options || m->rom_descriptions)) {
		m->overlay->SetClass("rom-replay", true);
		if (m->rom_descriptions) {
			for (const auto &[id, text] : {
				std::pair{"replay-accelerator", "ACC"}, std::pair{"replay-brake", "BRK"}
			}) {
				auto *pedal = m->overlay->GetElementById(id);
				auto *label = pedal ? pedal->QuerySelector(".replay-pedal-label") : nullptr;
				if (!label) {
					fprintf(stderr, "menu: missing replay pedal label for %s\n", id);
					return false;
				}
				label->SetInnerRML(rom_text(text, true, rom_font::hint));
			}
		}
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
	m->doc->GetElementById("title")->SetInnerRML(m->rom_titles ?
		(paused ? "<img class=\"rom-title paused-title\" src=\"menu-title-paused.rom\" alt=\"PAUSED\" />" :
			"<img class=\"rom-title menu-title\" src=\"menu-title-menu.rom\" alt=\"MENU\" />") :
		(paused ? "PAUSED" : "MENU"));
	m_stack = { std::move(root) };
	m_sel_stack.clear();
	m_sel = first_selectable(m_stack.back());
	m_action = 0;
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
	m_action = 0;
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
	m_action = 0;
	build();
}

void game_menu::replace(menu_page p, int sel)
{
	if (m_stack.empty()) return;
	m_stack.back() = std::move(p);
	const menu_page &q = m_stack.back();
	m_sel = sel >= 0 && sel < int(q.items.size()) && !q.items[sel].info ? sel : first_selectable(q);
	m_action = 0;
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
	m->doc->GetElementById("crumb")->SetInnerRML(rom_text(crumb, m->rom_descriptions, rom_font::description));
	std::string rml;
	for (size_t i = 0; i < p.items.size(); i++) {
		const menu_item &it = p.items[i];
		const auto font = m->rom_replay_options && int(i) != m_sel ? rom_font::replay_option : rom_font::option;
		rml += "<div class=\"row" + std::string(it.info ? " info" : "") + (it.heading ? " heading" : "") + (it.sub ? " sub" : "") +
			   (it.separated ? " separated" : "") + (it.value ? " with-value" : "") +
			   (!it.actions.empty() ? " with-actions" : "") + (int(i) == m_sel ? " selected" : "") +
			   "\" id=\"r" + std::to_string(i) + "\"><span class=\"label\">" +
			   rom_text(it.label, m->rom_options && !it.info && it.actions.empty(), font) + "</span>";
		if (!it.actions.empty()) {
			rml += "<span class=\"row-actions\">";
			for (size_t a = 0; a < it.actions.size(); ++a)
				rml += "<span class=\"row-action" + std::string(int(a) == (int(i) == m_sel ? m_action : 0) ? " action-active" : "") +
					"\" data-action=\"" + std::to_string(a) + "\" id=\"r" + std::to_string(i) + "a" +
					std::to_string(a) + "\">" + rom_text(it.actions[a].label, m->rom_options, font) + "</span>";
			rml += "</span>";
		}
		if (it.value) {
			rml += "<span class=\"value\">";
			const bool arrows = it.change && !(m_capture && int(i) == m_sel);   // (not while it's being typed into)
			const bool rom_arrows = m->rom_options && !it.info;
			if (arrows) rml += "<span class=\"arrow back\">" +
				(rom_arrows ? rom_text("<", true, font) : "&lt;") + "&nbsp;&nbsp;</span>";
			rml += rom_text(it.value(), m->rom_options && !it.info, font);
			if (arrows) rml += "<span class=\"arrow\">&nbsp;&nbsp;" +
				(rom_arrows ? rom_text(">", true, font) : "&gt;") + "</span>";
			rml += "</span>";
		}
		rml += "</div>";
		if (it.below)
			if (const std::string b = it.below(); !b.empty()) rml += "<div class=\"row info error\"><span class=\"label\">" + escape(b) + "</span></div>";
	}
	m->doc->GetElementById("rows")->SetInnerRML(rml);
	m->rows_dirty = true;
	m_pointer_moved = false;   // (new rows under a pointer at rest)
	show_help();
	scroll_to_selected();
}

// Long pages scroll inside #rows: keep the selected row in view.
void game_menu::scroll_to_selected()
{
	if (auto *e = m->doc->GetElementById("r" + std::to_string(m_sel))) {
		if (!update_rom_font_layout()) return;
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
	scroll_to_selected();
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
	auto *note = m->doc->GetElementById("note");
	m->rom_layout_dirty = true;
	bool used_rom = false;
	if (m_capture) {
		const std::string text = rom_text(m_capture_prompt, m->rom_descriptions, rom_font::description, &used_rom);
		note->SetClass("rom-description", used_rom);
		note->SetInnerRML("<span class=\"key\">" + text + "</span>");
		return;
	}
	const menu_page &p = m_stack.back();
	const std::string *help = &p.note;
	if (m_sel >= 0 && size_t(m_sel) < p.items.size()) {
		const auto &item = p.items[m_sel];
		if (!item.help.empty()) help = &item.help;
		if (m_action >= 0 && size_t(m_action) < item.actions.size() && !item.actions[m_action].help.empty())
			help = &item.actions[m_action].help;
	}
	const std::string &h = *help;
	const std::string text = rom_text(h, m->rom_descriptions, rom_font::description, &used_rom);
	note->SetClass("rom-description", used_rom);
	note->SetInnerRML(text);
}

bool game_menu::update_rom_font_layout()
{
	if (!m->rom_titles && !m->rom_options && !m->rom_descriptions) return true;
	const float ratio = m->ctx->GetDensityIndependentPixelRatio();
	if (!m->rom_layout_dirty && m->rom_layout_ratio == ratio) return true;
	const auto metrics = menu_pixel_font_gaps(ratio);
	const float game_scale = ratio * (720.0f / 384.0f);
	const float game_width_scale = game_font_width_scale(ratio);
	const auto set_length = [](Rml::Element *element, const char *name, float value) {
		return element->SetProperty(name, std::to_string(value) + "px");
	};
	if (m->rom_layout_ratio != ratio &&
		(!set_length(m->doc, "--rom-title-height", 24 * game_scale) ||
		 !set_length(m->doc, "--rom-option-width", 8 * game_width_scale) ||
		 !set_length(m->doc, "--rom-option-height", 16 * game_scale) ||
		 !set_length(m->doc, "--rom-option-gap", metrics.option_gap) ||
		 !set_length(m->doc, "--rom-description-width", 8 * game_width_scale) ||
		 !set_length(m->doc, "--rom-description-height", 8 * game_scale) ||
		 !set_length(m->doc, "--rom-description-gap", metrics.description_gap) ||
		 !set_length(m->doc, "--rom-hint-width", 8 * game_width_scale) ||
		 !set_length(m->doc, "--rom-hint-height", 8 * game_scale))) {
		fprintf(stderr, "menu: could not set pixel font dimensions\n");
		return false;
	}
	if (m_open && m->rom_titles) {
		auto *title = m->doc->GetElementById("title")->GetFirstChild();
		Rml::Vector2f dimensions;
		float intrinsic_ratio = 0;
		if (!title || !title->GetIntrinsicDimensions(dimensions, intrinsic_ratio) ||
			!set_length(title, "width", intrinsic_ratio * 24 * game_width_scale)) {
			fprintf(stderr, "menu: could not size ROM title\n");
			return false;
		}
	}
	Rml::ElementList words;
	m->doc->GetElementsByClassName(words, "rom-option-word");
	for (auto *word : words) {
		const float advance = 8 * game_width_scale +
			(word->IsClassSet("rom-hint-word") ? 0 :
			 word->IsClassSet("rom-description-word") ? metrics.description_gap : metrics.option_gap);
		if (!set_length(word, "width", word->GetNumChildren() * advance)) {
			fprintf(stderr, "menu: could not set pixel font word width\n");
			return false;
		}
	}
	m->rom_layout_ratio = ratio;
	m->rom_layout_dirty = false;
	return true;
}

bool game_menu::update_replay_font_layout(float dp_ratio, float overlay_scale)
{
	if (!m->overlay || (!m->rom_options && !m->rom_descriptions)) return true;
	if (!m->replay_layout_dirty && m->replay_layout_ratio == dp_ratio && m->replay_layout_scale == overlay_scale)
		return true;
	const auto metrics = menu_pixel_font_gaps(dp_ratio * overlay_scale);
	const float viewport_width = m->overlay_viewport.w / overlay_scale;
	const float max_progress_width = std::max(0.0f, viewport_width - 48 * dp_ratio);
	const float option_width = 8 * game_font_width_scale(dp_ratio);
	const float option_height = 16 * dp_ratio * (720.0f / 384.0f);
	const float option_gap = metrics.option_gap / overlay_scale;
	const float small_width = 8 * game_font_width_scale(dp_ratio);
	const float small_height = 8 * dp_ratio * (720.0f / 384.0f);
	const auto progress_widths = [&] {
		const float advance = option_width + option_gap;
		const float time = std::max(80 * dp_ratio,
			float(std::max(m->replay_elapsed.size(), m->replay_duration.size())) * advance + 4 * dp_ratio);
		const float marker = std::max(64 * dp_ratio, float(m->replay_speed.size()) * advance + 4 * dp_ratio);
		return std::pair{time, marker};
	};
	const auto set_length = [](Rml::Element *element, const char *name, float value) {
		return element && element->SetProperty(name, std::to_string(value) + "px");
	};
	if (!set_length(m->overlay, "--replay-option-width", option_width) ||
		!set_length(m->overlay, "--replay-option-height", option_height) ||
		!set_length(m->overlay, "--replay-option-gap", option_gap) ||
		!set_length(m->overlay, "--replay-small-width", small_width) ||
		!set_length(m->overlay, "--replay-small-height", small_height)) {
		fprintf(stderr, "menu: could not set replay pixel font dimensions\n");
		return false;
	}
	Rml::ElementList words;
	m->overlay->GetElementsByClassName(words, "rom-option-word");
	for (auto *word : words) {
		const float advance = word->IsClassSet("rom-hint-word") ? small_width : option_width + option_gap;
		if (!set_length(word, "width", word->GetNumChildren() * advance)) {
			fprintf(stderr, "menu: could not set replay pixel font word width\n");
			return false;
		}
	}
	if (m->rom_descriptions) {
		auto *inputs = m->overlay->GetElementById("replay-inputs");
		auto *accelerator = m->overlay->GetElementById("replay-accelerator");
		auto *brake = m->overlay->GetElementById("replay-brake");
		const float label_width = 3 * small_width;
		const float accelerator_left = 116 * dp_ratio + std::max(34 * dp_ratio, label_width + 4 * dp_ratio);
		if (!set_length(inputs, "width", accelerator_left + 30 * dp_ratio) ||
			!set_length(accelerator, "left", accelerator_left)) {
			fprintf(stderr, "menu: could not position replay pedals\n");
			return false;
		}
		for (auto *pedal : {accelerator, brake}) {
			auto *label = pedal ? pedal->QuerySelector(".replay-pedal-label") : nullptr;
			if (!set_length(label, "width", label_width) ||
				!set_length(label, "margin-left", (30 * dp_ratio - label_width) / 2)) {
				fprintf(stderr, "menu: could not position replay pedal labels\n");
				return false;
			}
		}
	}
	if (m->rom_options && m_notice_style == notice_style::progress) {
		auto *notice = m->overlay->GetElementById("notice");
		auto *track = notice ? notice->GetElementById("replay-track") : nullptr;
		auto *marker = notice ? notice->GetElementById("replay-marker") : nullptr;
		auto *elapsed = notice ? notice->GetElementById("replay-elapsed") : nullptr;
		auto *duration = notice ? notice->GetElementById("replay-duration") : nullptr;
		const auto [time_width, marker_width] = progress_widths();
		const float height = std::max(26 * dp_ratio, option_height + 2 * dp_ratio);
		const float desired_inset = time_width + std::max(40 * dp_ratio, marker_width / 2 + 4 * dp_ratio);
		const float minimum_width = 2 * desired_inset + 16 * dp_ratio;
		const float progress_width = std::min(max_progress_width, std::max(viewport_width * 0.7f, minimum_width));
		const bool stacked = progress_width < minimum_width;
		const float margin = (viewport_width - progress_width) / 2;
		const float marker_offset = height / 2 - 2 * dp_ratio;
		const float track_top = (stacked ? 2 * height : 0) + marker_offset;
		const float max_inset = std::max(0.0f, (progress_width - 1 / overlay_scale) / 2);
		const float inset = std::min(max_inset, stacked ? marker_width / 2 + 4 * dp_ratio : desired_inset);
		if (!set_length(notice, "height", stacked ? 3 * height : height) ||
			!set_length(notice, "left", margin) || !set_length(notice, "right", margin) ||
			!set_length(track, "left", inset) || !set_length(track, "right", inset) ||
			!set_length(track, "top", track_top) ||
			!set_length(marker, "top", -marker_offset) || !set_length(marker, "width", marker_width) ||
			!set_length(marker, "height", height) || !set_length(marker, "line-height", height) ||
			!set_length(marker, "margin-left", -marker_width / 2) ||
			!set_length(elapsed, "top", 0) || !set_length(elapsed, "width", time_width) || !set_length(elapsed, "height", height) ||
			!set_length(elapsed, "line-height", height) ||
			!set_length(duration, "top", stacked ? height : 0) ||
			!set_length(duration, "width", time_width) || !set_length(duration, "height", height) ||
			!set_length(duration, "line-height", height)) {
			fprintf(stderr, "menu: could not position replay progress text\n");
			return false;
		}
	}
	m->replay_layout_ratio = dp_ratio;
	m->replay_layout_scale = overlay_scale;
	m->replay_layout_dirty = false;
	return true;
}

void game_menu::select(int i, bool scroll)
{
	const menu_page &p = m_stack.back();
	if (i < 0 || i >= int(p.items.size()) || p.items[i].info || i == m_sel) return;
	if (auto *old = m->doc->GetElementById("r" + std::to_string(m_sel))) {
		old->SetClass("selected", false);
		if (m->rom_replay_options) set_option_border(old, true);
	}
	m_sel = i;
	m_action = 0;
	if (auto *e = m->doc->GetElementById("r" + std::to_string(m_sel))) {
		e->SetClass("selected", true);
		if (m->rom_replay_options) set_option_border(e, false);
	}
	select_action(0);
	show_help();
	if (scroll) scroll_to_selected();
}

void game_menu::select_action(int i)
{
	if (m_stack.empty() || m_sel < 0 || size_t(m_sel) >= m_stack.back().items.size()) return;
	const auto &actions = m_stack.back().items[m_sel].actions;
	if (i < 0 || size_t(i) >= actions.size()) return;
	m_action = i;
	for (size_t a = 0; a < actions.size(); ++a)
		if (auto *e = m->doc->GetElementById("r" + std::to_string(m_sel) + "a" + std::to_string(a)))
			e->SetClass("action-active", int(a) == m_action);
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
	const auto &actions = m_stack.back().items[m_sel].actions;
	if (!actions.empty()) {
		select_action(std::clamp(m_action + d, 0, int(actions.size()) - 1));
		return;
	}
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
	if (!it.actions.empty()) {
		auto f = it.actions[m_action].activate;
		if (f) f();
		if (m_open) refresh();
	} else if (it.activate) {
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

void game_menu::render(const SDL_FRect *game_viewport, render_layer layer, const SDL_FRect *fps_viewport)
{
	if (!m->ctx) return;   // (no menu: its files weren't found)
	if (layer == render_layer::effects && (m_open || (m_fps.empty() && !toast_visible() &&
		(!m_replay_inputs_enabled || (m_notice_style != notice_style::progress && !m_replay_inputs_visible))))) return;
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
		char scale_text[32];
		std::snprintf(scale_text, sizeof(scale_text), "%.9g", double(overlay_scale));
		if (!overlay->SetProperty(Rml::PropertyId::Left, px(overlay_viewport.x)) ||
			!overlay->SetProperty(Rml::PropertyId::Top, px(overlay_viewport.y)) ||
			!overlay->SetProperty(Rml::PropertyId::Width, px(overlay_viewport.w / overlay_scale)) ||
			!overlay->SetProperty(Rml::PropertyId::Height, px(overlay_viewport.h / overlay_scale)) ||
			!overlay->SetProperty("transform", "scale(" + std::string(scale_text) + ")")) {
			fprintf(stderr, "menu: could not position the game overlay\n");
			restore_presentation();
			return;
		}
		m->overlay_viewport = overlay_viewport;
		m->overlay_scale = overlay_scale;
		m->replay_layout_dirty = true;
	}
	SDL_FRect fps_area = overlay_viewport;
	float fps_scale = overlay_scale;
	if (fps_viewport) {
		fps_area = {fps_viewport->x - area.left, fps_viewport->y - area.top, fps_viewport->w, fps_viewport->h};
		fps_scale = fps_area.h / float(area.height);
		if (!std::isfinite(fps_area.x) || !std::isfinite(fps_area.y) ||
			!std::isfinite(fps_area.w) || !std::isfinite(fps_area.h) ||
			fps_area.w <= 0 || fps_area.h <= 0 || !std::isfinite(fps_scale) || fps_scale <= 0) {
			fprintf(stderr, "menu: invalid FPS viewport\n");
			restore_presentation();
			return;
		}
		const float right = std::min(float(area.width), fps_area.x + fps_area.w);
		const float bottom = std::min(float(area.height), fps_area.y + fps_area.h);
		fps_area.x = std::max(0.0f, fps_area.x);
		fps_area.y = std::max(0.0f, fps_area.y);
		fps_area.w = right - fps_area.x;
		fps_area.h = bottom - fps_area.y;
		if (fps_area.w <= 0 || fps_area.h <= 0) {
			fprintf(stderr, "menu: FPS viewport outside menu bounds\n");
			restore_presentation();
			return;
		}
	}
	if (m->overlay && (m->fps_viewport.x != fps_area.x || m->fps_viewport.y != fps_area.y ||
		m->fps_viewport.w != fps_area.w || m->fps_viewport.h != fps_area.h || m->fps_scale != fps_scale)) {
		auto *anchor = m->overlay->GetElementById("fps-anchor");
		auto *fps = m->overlay->GetElementById("fps");
		const auto px = [](float value) { return Rml::Property(value, Rml::Unit::PX); };
		char scale_text[32];
		std::snprintf(scale_text, sizeof(scale_text), "%.9g", double(fps_scale));
		// Preserve the original 4:3 inset beside the lap times as the HUD widens.
		if (!anchor || !fps ||
			!anchor->SetProperty(Rml::PropertyId::Left, px(fps_area.x)) ||
			!anchor->SetProperty(Rml::PropertyId::Top, px(fps_area.y)) ||
			!anchor->SetProperty(Rml::PropertyId::Width, px(fps_area.w / fps_scale)) ||
			!anchor->SetProperty(Rml::PropertyId::Height, px(fps_area.h / fps_scale)) ||
			!anchor->SetProperty("transform", "scale(" + std::string(scale_text) + ")") ||
			!fps->SetProperty(Rml::PropertyId::Right, px(fps_area.h / fps_scale * (4.0f / 15)))) {
			fprintf(stderr, "menu: could not position the FPS overlay\n");
			restore_presentation();
			return;
		}
		m->fps_viewport = fps_area;
		m->fps_scale = fps_scale;
	}
	const Rml::Vector2i size(area.width, area.height);
	const float dp_ratio = float(area.height) / 720.0f;
	const bool resized = m->ctx->GetDimensions() != size || m->ctx->GetDensityIndependentPixelRatio() != dp_ratio;
	m->ctx->SetDimensions(size);
	m->ctx->SetDensityIndependentPixelRatio(dp_ratio);
	if (!update_rom_font_layout() || !update_replay_font_layout(dp_ratio, overlay_scale)) {
		restore_presentation();
		return;
	}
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
			const auto metrics = menu_pixel_font_gaps(dp_ratio);
			const float game_width_scale = game_font_width_scale(dp_ratio);
			auto text_width = [&metrics, game_width_scale](auto &&self, Rml::Element *element) -> float {
				if (element->GetTagName() == "#text") {
					auto *text = static_cast<Rml::ElementText *>(element);
					Rml::String line;
					int length = 0;
					float width = 0;
					text->GenerateLine(line, length, width, 0, std::numeric_limits<float>::max(), 0, false, true, false);
					return width;
				}
				if (element->IsClassSet("rom-option-glyph"))
					return 8 * game_width_scale + metrics.option_gap;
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
				: overlay_viewport.h / overlay_scale * (16.0f / 384.0f);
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
		// Continue the starting colour of menu.rcss's shade beyond the center display.
		const bool drawn = SDL_SetRenderDrawBlendMode(m->ren, SDL_BLENDMODE_BLEND) &&
			SDL_SetRenderDrawColor(m->ren, 0x04, 0x08, 0x18, 0xc0) && SDL_RenderFillRect(m->ren, &left);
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
	if (m->overlay && layer != render_layer::all) {
		const auto hide = [&](const char *id) {
			auto *element = m->overlay->GetElementById(id);
			return element && element->SetProperty("visibility", "hidden");
		};
		const bool hidden = layer == render_layer::effects
			? (m_notice_style == notice_style::progress || hide("notice"))
			: hide("fps") && hide("toast") && hide("replay-inputs") &&
				(m_notice_style != notice_style::progress || hide("notice"));
		if (!hidden) {
			fprintf(stderr, "menu: could not separate replay overlay\n");
			show_overlay();
			if (!SDL_SetRenderViewport(m->ren, viewport_set ? &previous_viewport : nullptr))
				fprintf(stderr, "menu: restore viewport: %s\n", SDL_GetError());
			restore_presentation();
			return;
		}
		m->ctx->Update();
	}
	m->ctx->Render();
	m->gfx->EndFrame();
	if (m->overlay && layer != render_layer::all) show_overlay();
	if (!SDL_SetRenderViewport(m->ren, viewport_set ? &previous_viewport : nullptr))
		fprintf(stderr, "menu: restore viewport: %s\n", SDL_GetError());
	restore_presentation();
}
