// The in-game menu, drawn with RmlUi over the paused game (assets/ui/menu.rml and menu.rcss).
// The host builds the pages; the menu handles the keyboard, pads and mouse.
#pragma once
#include <SDL3/SDL.h>
#include <array>
#include <functional>
#include <memory>
#include <string>
#include <vector>

// One line of a page.
struct menu_action
{
	std::string label;
	std::string help;
	std::function<void()> activate;
};

struct menu_item
{
	std::string label;
	std::string help;                     // under the items while this one is selected
	std::function<std::string()> value;   // shown on the right (choices); none for buttons
	std::function<void(int)> change;      // Left / Right: -1 / +1 (choices)
	std::function<void()> activate;       // Enter / A / a click (buttons)
	bool info = false;                    // a line of text: not selectable
	std::function<void()> clear;          // Delete / Y: back to none (a key or button binding)
	bool heading = false;                 // a section's title (with info: not selectable)
	bool sub = false;                     // a row belonging to the one above it
	std::function<std::string()> below;   // a line under the row when not empty (a mistake to put right)
	bool separated = false;               // extra space before this row
	std::vector<menu_action> actions;     // separate actions to the right of the label
};

struct menu_page
{
	std::string name;
	std::string note;                     // under the items when the selected one has no help
	std::vector<menu_item> items;
};

struct menu_image
{
	int width = 0, height = 0;
	std::vector<uint8_t> rgba;             // Straight-alpha RGBA pixels.
};

struct menu_title_images
{
	menu_image paused, menu;
	std::array<menu_image, 95> options;   // ASCII 0x20-0x5f; unavailable glyphs are empty.
	std::array<menu_image, 95> descriptions; // ASCII 0x20-0x7e.
	std::array<menu_image, 95> replay_options; // Option glyphs retaining their original black pixels.
};

class game_menu
{
public:
	game_menu();
	~game_menu();
	// Loads the fonts and the document from assets_dir; false if they aren't there.
	bool init(SDL_Window *win, SDL_Renderer *ren, const std::string &assets_dir,
		menu_image replay_wheel = {}, menu_title_images titles = {});
	bool ready() const;
	void set_footer(const std::string &text);
	enum class toast_side { right, left };
	void toast(const std::string &text, double seconds = 4,
		toast_side side = toast_side::right);   // a temporary notice over the game ("": gone)
	bool toast_visible() const { return !m_open && (m_toast_until || m_toast_wait > 0); }
	void set_fps(const std::string &text);      // the small FPS beside the HUD; empty hides it
	bool fps_visible() const { return !m_open && !m_fps.empty(); }
	enum class notice_style { banner, notification, progress };
	bool set_notice(const std::string &text, bool over_menu = false,
		notice_style style = notice_style::banner);  // persistent status; empty hides it, false if its element is missing
	bool set_replay_progress(double fraction, const std::string &speed, const std::string &elapsed, const std::string &duration);
	void set_picture_aspect(float aspect) { m_picture_aspect = aspect; }
	bool set_replay_inputs(float steering, float accelerator, float brake);
	void clear_replay_inputs();
	void toggle_replay_inputs();
	bool replay_inputs_enabled() const { return m_replay_inputs_enabled; }

	bool is_open() const { return m_open; }
	bool page_visible(const std::string &name) const
	{
		return m_open && !m_capture && !m_stack.empty() && m_stack.back().name == name;
	}
	bool capturing() const { return bool(m_capture); }   // (a key or a seed being typed: every key its)
	void open(menu_page root, bool paused = true); // opens at this page
	void close();
	void push(menu_page p);               // a sub-page
	void pop();                           // back a page; closes at the top
	void refresh();                       // redraw the values (changed from outside)
	void replace(menu_page p, int sel);   // the page on top made again (rows come and go), this row selected
	bool update_page(menu_page p);       // update only this page if visible, retaining its selected row
	// Waits for a key or pad button: on_event sees each input event until it returns true. Esc
	// cancels. The prompt shows under the items meanwhile.
	void capture(std::string prompt, std::function<bool(const SDL_Event &)> on_event, std::function<void()> on_cancel = {});
	bool capture_text(std::string prompt, std::function<bool(const SDL_Event &)> on_event, std::function<void()> on_cancel = {});

	// Takes the event if the menu is open; true when it was used.
	bool handle_event(const SDL_Event &e);
	enum class render_layer { all, effects, other };
	// The menu uses picture pixels; an optional game-picture rectangle anchors and scales the HUD.
	void render(const SDL_FRect *game_viewport = nullptr, render_layer layer = render_layer::all,
		const SDL_FRect *fps_viewport = nullptr);

	struct impl;
private:
	std::unique_ptr<impl> m;
	bool m_open = false;
	float m_picture_aspect = 0;
	std::string m_fps;
	std::string m_notice;
	bool m_notice_over_menu = false;
	bool m_replay_inputs_visible = false;
	bool m_replay_inputs_enabled = true;
	std::array<float, 3> m_replay_input_values{};
	notice_style m_notice_style = notice_style::banner;
	uint64_t m_toast_until = 0;   // (SDL_GetTicks)
	double m_toast_wait = 0;      // (a notice's seconds, counted from the first picture drawn with the menu closed)
	void show_overlay();
	std::vector<menu_page> m_stack;
	std::vector<int> m_sel_stack;
	int m_sel = 0;
	int m_action = 0;
	int m_stick_x = 0, m_stick_y = 0;    // the left stick's last direction, for edges
	bool m_pointer_moved = false;        // a mouse motion since the last key, pad, wheel or page build: only then does a
	                                     // row under the pointer select itself
	std::function<bool(const SDL_Event &)> m_capture;
	std::function<void()> m_capture_cancel;   // (Esc while capturing)
	std::string m_capture_prompt;
	bool m_text_capture = false;

	void stop_text_capture();
	void build();                         // the current page into the document
	void show_help();                     // the selected item's help under the items
	bool update_rom_font_layout();
	bool update_replay_font_layout(float dp_ratio, float overlay_scale);
	void scroll_to_selected();
	void move(int d);
	void select(int i, bool scroll = true);   // (scroll false: the pointer's row, in view already)
	void select_action(int i);
	void change(int d);
	void click_change(int d);   // (a mouse click on a choice)
	void activate();
	void clear();
	friend struct menu_listener;
};
