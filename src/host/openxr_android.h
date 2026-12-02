#pragma once

#ifdef __ANDROID__

#include "xr_math.h"
#include "xr_timing.h"
#include <SDL3/SDL.h>

#include <memory>
#include <string>
#include <functional>
#include <vector>

#include <openxr/openxr.h>
#include <SDL3/SDL_openxr.h>

class openxr_android
{
public:
	struct hud_image {
		const uint32_t *pixels = nullptr;
		int width = 0, height = 0;
		size_t stride = 0;
		uint64_t generation = 0;
	};
	~openxr_android();
	bool init(SDL_GPUDevice *device, XrInstance instance, XrSystemId system, bool quest_controls);
	bool frame(SDL_Renderer *renderer, SDL_Texture *source,
		bool menu_open, const std::function<bool(int, const XrView &, const xr_math::cockpit_anchor &)> &before_eye,
		const std::function<hud_image()> &hud, const std::function<void()> &draw_menu);
	bool active() const { return m_session_running; }
	const char *error() const { return m_error.c_str(); }

private:
	struct swapchain
	{
		XrSwapchain handle = XR_NULL_HANDLE;
		SDL_GPUTexture **images = nullptr;
		XrExtent2Di size = {};
	};

	bool load_functions();
	bool create_input();
	bool update_input(bool menu_open);
	bool create_swapchains();
	void poll_events();
	void destroy_swapchains();
	void fail(const char *message);
	void fail_sdl(const char *message);
	void fail_xr(const char *message, XrResult result);

	SDL_GPUDevice *m_device = nullptr;
	XrInstance m_instance = XR_NULL_HANDLE;
	XrSystemId m_system = XR_NULL_SYSTEM_ID;
	XrSession m_session = XR_NULL_HANDLE;
	XrSpace m_space = XR_NULL_HANDLE;
	PFN_xrGetInstanceProcAddr m_get_proc = nullptr;
	PFN_xrEnumerateViewConfigurationViews m_enumerate_views = nullptr;
	PFN_xrEnumerateSwapchainImages m_enumerate_images = nullptr;
	PFN_xrCreateReferenceSpace m_create_space = nullptr;
	PFN_xrDestroySpace m_destroy_space = nullptr;
	PFN_xrDestroySession m_destroy_session = nullptr;
	PFN_xrPollEvent m_poll_event = nullptr;
	PFN_xrBeginSession m_begin_session = nullptr;
	PFN_xrEndSession m_end_session = nullptr;
	PFN_xrWaitFrame m_wait_frame = nullptr;
	PFN_xrBeginFrame m_begin_frame = nullptr;
	PFN_xrEndFrame m_end_frame = nullptr;
	PFN_xrLocateViews m_locate_views = nullptr;
	PFN_xrAcquireSwapchainImage m_acquire_image = nullptr;
	PFN_xrWaitSwapchainImage m_wait_image = nullptr;
	PFN_xrReleaseSwapchainImage m_release_image = nullptr;
	PFN_xrStringToPath m_string_to_path = nullptr;
	PFN_xrCreateActionSet m_create_action_set = nullptr;
	PFN_xrDestroyActionSet m_destroy_action_set = nullptr;
	PFN_xrCreateAction m_create_action = nullptr;
	PFN_xrSuggestInteractionProfileBindings m_suggest_bindings = nullptr;
	PFN_xrAttachSessionActionSets m_attach_action_sets = nullptr;
	PFN_xrSyncActions m_sync_actions = nullptr;
	PFN_xrGetActionStateBoolean m_get_boolean = nullptr;
	PFN_xrGetActionStateFloat m_get_float = nullptr;
	PFN_xrGetActionStateVector2f m_get_vector = nullptr;
	XrActionSet m_action_set = XR_NULL_HANDLE;
	XrAction m_steer = XR_NULL_HANDLE;
	XrAction m_accelerate = XR_NULL_HANDLE;
	XrAction m_brake = XR_NULL_HANDLE;
	XrAction m_start = XR_NULL_HANDLE;
	XrAction m_menu = XR_NULL_HANDLE;
	SDL_JoystickID m_controller_id = 0;
	SDL_Joystick *m_controller = nullptr;
	std::unique_ptr<swapchain[]> m_swapchains;
	swapchain m_hud_swapchain;
	SDL_Texture *m_hud_texture = nullptr;
	std::vector<uint32_t> m_hud_pixels;
	int m_hud_width = 0, m_hud_height = 0;
	uint64_t m_hud_generation = 0;
	bool m_hud_uploaded = false;
	std::unique_ptr<XrView[]> m_views;
	std::unique_ptr<XrViewConfigurationView[]> m_view_configs;
	SDL_PixelFormat m_pixel_format = SDL_PIXELFORMAT_UNKNOWN;
	SDL_Colorspace m_colorspace = SDL_COLORSPACE_UNKNOWN;
	uint32_t m_view_count = 0;
	bool m_session_running = false;
	bool m_session_focused = false;
	bool m_have_origin = false;
	bool m_heading_warning = false;
	xr_math::cockpit_anchor m_origin = {};
	XrTime m_reference_change_time = 0;
	bool m_frame_begun = false;
	bool m_should_quit = false;
	std::string m_error;
	xr_frame_timings m_timings;
};

#endif
