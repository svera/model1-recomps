#pragma once

#ifdef __ANDROID__

#include <SDL3/SDL.h>

#include <memory>
#include <string>
#include <functional>

#include <openxr/openxr.h>
#include <SDL3/SDL_openxr.h>

class openxr_android
{
public:
	~openxr_android();
	bool init(SDL_GPUDevice *device, XrInstance instance, XrSystemId system);
	bool frame(SDL_Renderer *renderer, SDL_Texture *source,
		const std::function<void(int, const XrPosef &)> &before_eye);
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
	bool begin_session();
	bool create_swapchains();
	void poll_events();
	void destroy_swapchains();
	void fail(const char *message);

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
	std::unique_ptr<swapchain[]> m_swapchains;
	std::unique_ptr<XrView[]> m_views;
	std::unique_ptr<XrViewConfigurationView[]> m_view_configs;
	uint32_t m_view_count = 0;
	bool m_session_running = false;
	bool m_frame_begun = false;
	bool m_should_quit = false;
	std::string m_error;
};

#endif
