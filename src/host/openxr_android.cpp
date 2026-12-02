#ifdef __ANDROID__

#include "openxr_android.h"
#include "quest_input.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace {

bool xr_ok(XrResult result)
{
	return result >= XR_SUCCESS;
}

}

openxr_android::~openxr_android()
{
	if (m_controller) SDL_CloseJoystick(m_controller);
	if (m_controller_id && !SDL_DetachVirtualJoystick(m_controller_id))
		fprintf(stderr, "OpenXR: could not detach controller: %s\n", SDL_GetError());
	destroy_swapchains();
	if (m_space && m_destroy_space) m_destroy_space(m_space);
	if (m_session && m_destroy_session) m_destroy_session(m_session);
	if (m_action_set && m_destroy_action_set) m_destroy_action_set(m_action_set);
}

void openxr_android::fail(const char *message)
{
	m_error = message;
	fprintf(stderr, "OpenXR: %s\n", message);
}

void openxr_android::fail_sdl(const char *message)
{
	m_error = std::string(message) + ": " + SDL_GetError();
	fprintf(stderr, "OpenXR: %s\n", m_error.c_str());
}

void openxr_android::fail_xr(const char *message, XrResult result)
{
	m_error = std::string(message) + " (XrResult " + std::to_string(int(result)) + ")";
	fprintf(stderr, "OpenXR: %s\n", m_error.c_str());
}

bool openxr_android::load_functions()
{
	m_get_proc = SDL_OpenXR_GetXrGetInstanceProcAddr();
	if (!m_get_proc) {
		fail("xrGetInstanceProcAddr is unavailable");
		return false;
	}
#define LOAD(member, api) \
	if (!xr_ok(m_get_proc(m_instance, api, reinterpret_cast<PFN_xrVoidFunction *>(&m_##member)))) { \
		fail("required OpenXR function is unavailable: " api); \
		return false; \
	}
	LOAD(enumerate_views, "xrEnumerateViewConfigurationViews");
	LOAD(enumerate_images, "xrEnumerateSwapchainImages");
	LOAD(create_space, "xrCreateReferenceSpace");
	LOAD(destroy_space, "xrDestroySpace");
	LOAD(destroy_session, "xrDestroySession");
	LOAD(poll_event, "xrPollEvent");
	LOAD(begin_session, "xrBeginSession");
	LOAD(end_session, "xrEndSession");
	LOAD(wait_frame, "xrWaitFrame");
	LOAD(begin_frame, "xrBeginFrame");
	LOAD(end_frame, "xrEndFrame");
	LOAD(locate_views, "xrLocateViews");
	LOAD(acquire_image, "xrAcquireSwapchainImage");
	LOAD(wait_image, "xrWaitSwapchainImage");
	LOAD(release_image, "xrReleaseSwapchainImage");
	LOAD(string_to_path, "xrStringToPath");
	LOAD(create_action_set, "xrCreateActionSet");
	LOAD(destroy_action_set, "xrDestroyActionSet");
	LOAD(create_action, "xrCreateAction");
	LOAD(suggest_bindings, "xrSuggestInteractionProfileBindings");
	LOAD(attach_action_sets, "xrAttachSessionActionSets");
	LOAD(sync_actions, "xrSyncActions");
	LOAD(get_boolean, "xrGetActionStateBoolean");
	LOAD(get_float, "xrGetActionStateFloat");
	LOAD(get_vector, "xrGetActionStateVector2f");
#undef LOAD
	return true;
}

bool openxr_android::init(SDL_GPUDevice *device, XrInstance instance, XrSystemId system, bool quest_controls)
{
	m_device = device;
	m_instance = instance;
	m_system = system;
	if (!m_device || m_instance == XR_NULL_HANDLE || m_system == XR_NULL_SYSTEM_ID) {
		fail("SDL did not create an OpenXR instance and system");
		return false;
	}
	if (!load_functions()) return false;
	XrSessionCreateInfo session_info{XR_TYPE_SESSION_CREATE_INFO};
	const XrResult session_result = SDL_CreateGPUXRSession(m_device, &session_info, &m_session);
	if (!xr_ok(session_result)) {
		fail_xr("could not create the OpenXR session", session_result);
		return false;
	}
	XrReferenceSpaceCreateInfo space_info{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
	space_info.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
	space_info.poseInReferenceSpace.orientation.w = 1.0f;
	if (!xr_ok(m_create_space(m_session, &space_info, &m_space))) {
		fail("could not create the OpenXR local space");
		return false;
	}
	return !quest_controls || create_input();
}

bool openxr_android::create_input()
{
	XrActionSetCreateInfo set_info{XR_TYPE_ACTION_SET_CREATE_INFO};
	snprintf(set_info.actionSetName, sizeof set_info.actionSetName, "gameplay");
	snprintf(set_info.localizedActionSetName, sizeof set_info.localizedActionSetName, "Gameplay");
	if (!xr_ok(m_create_action_set(m_instance, &set_info, &m_action_set))) {
		fail("could not create controller action set");
		return false;
	}
	auto action = [&](XrAction &handle, XrActionType type, const char *name, const char *label) {
		XrActionCreateInfo info{XR_TYPE_ACTION_CREATE_INFO};
		info.actionType = type;
		snprintf(info.actionName, sizeof info.actionName, "%s", name);
		snprintf(info.localizedActionName, sizeof info.localizedActionName, "%s", label);
		return xr_ok(m_create_action(m_action_set, &info, &handle));
	};
	if (!action(m_steer, XR_ACTION_TYPE_VECTOR2F_INPUT, "steer", "Steering") ||
		!action(m_accelerate, XR_ACTION_TYPE_FLOAT_INPUT, "accelerate", "Accelerate") ||
		!action(m_brake, XR_ACTION_TYPE_FLOAT_INPUT, "brake", "Brake") ||
		!action(m_start, XR_ACTION_TYPE_BOOLEAN_INPUT, "start", "Start") ||
		!action(m_menu, XR_ACTION_TYPE_BOOLEAN_INPUT, "menu", "Menu")) {
		fail("could not create controller actions");
		return false;
	}
	const char *paths[] = {
		"/user/hand/left/input/thumbstick", "/user/hand/right/input/trigger/value",
		"/user/hand/left/input/trigger/value", "/user/hand/right/input/a/click",
		"/user/hand/right/input/b/click"
	};
	XrAction actions[] = {m_steer, m_accelerate, m_brake, m_start, m_menu};
	XrActionSuggestedBinding bindings[5]{};
	for (int i = 0; i < 5; i++) {
		bindings[i].action = actions[i];
		if (!xr_ok(m_string_to_path(m_instance, paths[i], &bindings[i].binding))) {
			fail("could not resolve controller binding");
			return false;
		}
	}
	XrInteractionProfileSuggestedBinding suggested{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
	if (!xr_ok(m_string_to_path(m_instance, "/interaction_profiles/oculus/touch_controller", &suggested.interactionProfile))) {
		fail("could not resolve Quest controller profile");
		return false;
	}
	suggested.countSuggestedBindings = 5;
	suggested.suggestedBindings = bindings;
	if (!xr_ok(m_suggest_bindings(m_instance, &suggested))) {
		fail("could not suggest Quest controller bindings");
		return false;
	}
	XrSessionActionSetsAttachInfo attach{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
	attach.countActionSets = 1;
	attach.actionSets = &m_action_set;
	if (!xr_ok(m_attach_action_sets(m_session, &attach))) {
		fail("could not attach controller actions");
		return false;
	}
	SDL_VirtualJoystickDesc desc;
	SDL_INIT_INTERFACE(&desc);
	desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
	desc.name = "Quest Touch controllers";
	desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
	desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
	desc.axis_mask = (1u << SDL_GAMEPAD_AXIS_COUNT) - 1;
	desc.button_mask = (1u << SDL_GAMEPAD_BUTTON_COUNT) - 1;
	m_controller_id = SDL_AttachVirtualJoystick(&desc);
	if (!m_controller_id || !(m_controller = SDL_OpenJoystick(m_controller_id))) {
		fail_sdl("could not create Quest virtual gamepad");
		return false;
	}
	if (!reset_quest_gamepad(m_controller)) {
		fail_sdl("could not initialize Quest virtual gamepad");
		return false;
	}
	return true;
}

bool openxr_android::update_input(bool menu_open)
{
	XrActiveActionSet active{m_action_set, XR_NULL_PATH};
	XrActionsSyncInfo sync{XR_TYPE_ACTIONS_SYNC_INFO};
	sync.countActiveActionSets = 1;
	sync.activeActionSets = &active;
	XrResult result = m_sync_actions(m_session, &sync);
	if (result == XR_SESSION_NOT_FOCUSED) {
		if (!reset_quest_gamepad(m_controller)) {
			fail_sdl("could not release Quest virtual gamepad controls");
			return false;
		}
		return true;
	}
	if (!xr_ok(result)) {
		fail_xr("could not synchronize controller actions", result);
		return false;
	}
	auto query = [&](XrAction action, auto &state, auto get) {
		XrActionStateGetInfo info{XR_TYPE_ACTION_STATE_GET_INFO};
		info.action = action;
		return xr_ok(get(m_session, &info, &state));
	};
	XrActionStateVector2f steer{XR_TYPE_ACTION_STATE_VECTOR2F};
	XrActionStateFloat accel{XR_TYPE_ACTION_STATE_FLOAT}, brake{XR_TYPE_ACTION_STATE_FLOAT};
	XrActionStateBoolean start{XR_TYPE_ACTION_STATE_BOOLEAN}, menu{XR_TYPE_ACTION_STATE_BOOLEAN};
	if (!query(m_steer, steer, m_get_vector) || !query(m_accelerate, accel, m_get_float) ||
		!query(m_brake, brake, m_get_float) || !query(m_start, start, m_get_boolean) ||
		!query(m_menu, menu, m_get_boolean)) {
		fail("could not read controller actions");
		return false;
	}
	const float x = steer.isActive ? steer.currentState.x : 0;
	const float y = steer.isActive ? -steer.currentState.y : 0;
	const float gas = accel.isActive ? accel.currentState : 0;
	const float stop = brake.isActive ? brake.currentState : 0;
	if (!update_quest_gamepad(m_controller, x, y, gas, stop, start.isActive && start.currentState,
			menu.isActive && menu.currentState, menu_open)) {
		fail_sdl("could not update Quest virtual gamepad");
		return false;
	}
	return true;
}

bool openxr_android::create_swapchains()
{
	uint32_t count = 0;
	if (!xr_ok(m_enumerate_views(m_instance, m_system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
			0, &count, nullptr)) || count == 0) {
		fail("could not enumerate OpenXR views");
		return false;
	}
	m_view_count = count;
	m_view_configs = std::make_unique<XrViewConfigurationView[]>(count);
	for (uint32_t i = 0; i < count; i++) m_view_configs[i].type = XR_TYPE_VIEW_CONFIGURATION_VIEW;
	if (!xr_ok(m_enumerate_views(m_instance, m_system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
			count, &count, m_view_configs.get()))) {
		fail("could not query OpenXR view configuration");
		return false;
	}
	int format_count = 0;
	SDL_ClearError();
	SDL_GPUTextureFormat *formats = SDL_GetGPUXRSwapchainFormats(m_device, m_session, &format_count);
	if (!formats || format_count == 0) {
		fail_sdl("OpenXR provided no compatible swapchain formats");
		SDL_free(formats);
		return false;
	}
	SDL_GPUTextureFormat format = SDL_GPU_TEXTUREFORMAT_INVALID;
	for (int i = 0; i < format_count; i++) {
		switch (formats[i]) {
		case SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM_SRGB:
		case SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM_SRGB:
		case SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM:
		case SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM:
			format = formats[i];
			break;
		default:
			continue;
		}
		break;
	}
	SDL_free(formats);
	if (format == SDL_GPU_TEXTUREFORMAT_INVALID) {
		fail("OpenXR provided no renderer-compatible swapchain format");
		return false;
	}
	m_pixel_format = format == SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM ||
		format == SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM_SRGB ? SDL_PIXELFORMAT_RGBA32 : SDL_PIXELFORMAT_BGRA32;
	m_colorspace = format == SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM_SRGB ||
		format == SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM_SRGB ? SDL_COLORSPACE_SRGB_LINEAR : SDL_COLORSPACE_SRGB;
	m_swapchains = std::make_unique<swapchain[]>(count);
	m_views = std::make_unique<XrView[]>(count);
	for (uint32_t i = 0; i < count; i++) {
		m_views[i].type = XR_TYPE_VIEW;
		XrSwapchainCreateInfo info{XR_TYPE_SWAPCHAIN_CREATE_INFO};
		info.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
		info.sampleCount = 1;
		info.width = m_view_configs[i].recommendedImageRectWidth;
		info.height = m_view_configs[i].recommendedImageRectHeight;
		info.faceCount = 1;
		info.arraySize = 1;
		info.mipCount = 1;
		const XrResult result = SDL_CreateGPUXRSwapchain(m_device, m_session, &info, format,
			&m_swapchains[i].handle, &m_swapchains[i].images);
		if (!xr_ok(result)) {
			fail_xr("could not create an OpenXR swapchain", result);
			return false;
		}
		m_swapchains[i].size = {static_cast<int32_t>(info.width), static_cast<int32_t>(info.height)};
	}
	XrSwapchainCreateInfo hud_info{XR_TYPE_SWAPCHAIN_CREATE_INFO};
	hud_info.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
	hud_info.sampleCount = 1;
	hud_info.width = 1024;
	hud_info.height = 768;
	hud_info.faceCount = hud_info.arraySize = hud_info.mipCount = 1;
	const XrResult result = SDL_CreateGPUXRSwapchain(m_device, m_session, &hud_info, format,
		&m_hud_swapchain.handle, &m_hud_swapchain.images);
	if (!xr_ok(result)) {
		fail_xr("could not create the OpenXR HUD swapchain", result);
		return false;
	}
	m_hud_swapchain.size = {static_cast<int32_t>(hud_info.width), static_cast<int32_t>(hud_info.height)};
	return true;
}

void openxr_android::destroy_swapchains()
{
	if (m_hud_texture) SDL_DestroyTexture(m_hud_texture);
	m_hud_texture = nullptr;
	m_hud_width = m_hud_height = 0;
	m_hud_uploaded = false;
	if (m_hud_swapchain.handle)
		SDL_DestroyGPUXRSwapchain(m_device, m_hud_swapchain.handle, m_hud_swapchain.images);
	m_hud_swapchain = {};
	if (!m_swapchains) return;
	for (uint32_t i = 0; i < m_view_count; i++)
		if (m_swapchains[i].handle)
			SDL_DestroyGPUXRSwapchain(m_device, m_swapchains[i].handle, m_swapchains[i].images);
	m_swapchains.reset();
	m_views.reset();
	m_view_configs.reset();
	m_view_count = 0;
}

void openxr_android::poll_events()
{
	XrEventDataBuffer buffer{XR_TYPE_EVENT_DATA_BUFFER};
	XrResult poll_result;
	while ((poll_result = m_poll_event(m_instance, &buffer)) == XR_SUCCESS) {
		if (buffer.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
			auto *event = reinterpret_cast<XrEventDataSessionStateChanged *>(&buffer);
			if (event->session != m_session) {
				buffer = {XR_TYPE_EVENT_DATA_BUFFER};
				continue;
			}
			fprintf(stderr, "OpenXR: session state %d\n", int(event->state));
			const bool focused = event->state == XR_SESSION_STATE_FOCUSED;
			if (m_session_focused && !focused && m_controller && !reset_quest_gamepad(m_controller)) {
				fail_sdl("could not release Quest virtual gamepad controls");
				m_should_quit = true;
			}
			m_session_focused = focused;
			if (event->state == XR_SESSION_STATE_READY && !m_session_running) {
				m_have_origin = false;
				m_heading_warning = false;
				m_reference_change_time = 0;
				m_timings = {};
				XrSessionBeginInfo begin{XR_TYPE_SESSION_BEGIN_INFO};
				begin.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
				const XrResult result = m_begin_session(m_session, &begin);
				if (xr_ok(result)) {
					m_session_running = create_swapchains();
					if (!m_session_running) m_should_quit = true;
				} else {
					fail_xr("could not begin the OpenXR session", result);
					m_should_quit = true;
				}
			} else if (event->state == XR_SESSION_STATE_STOPPING && m_session_running) {
				const XrResult result = m_end_session(m_session);
				if (!xr_ok(result)) {
					fail_xr("could not end the OpenXR session", result);
					m_should_quit = true;
				}
				m_session_running = false;
				destroy_swapchains();
			} else if (event->state == XR_SESSION_STATE_EXITING ||
				event->state == XR_SESSION_STATE_LOSS_PENDING) {
				m_should_quit = true;
			}
		} else if (buffer.type == XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING) {
			auto *event = reinterpret_cast<XrEventDataReferenceSpaceChangePending *>(&buffer);
			if (event->session == m_session && event->referenceSpaceType == XR_REFERENCE_SPACE_TYPE_LOCAL)
				m_reference_change_time = event->changeTime;
		} else if (buffer.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING) {
			m_should_quit = true;
		}
		buffer = {XR_TYPE_EVENT_DATA_BUFFER};
	}
	if (poll_result != XR_EVENT_UNAVAILABLE) {
		fail_xr("could not poll OpenXR events", poll_result);
		m_should_quit = true;
	}
}

bool openxr_android::frame(SDL_Renderer *renderer, SDL_Texture *source,
	bool menu_open, const std::function<bool(int, const XrView &, const xr_math::cockpit_anchor &)> &before_eye,
	const std::function<hud_image()> &hud, const std::function<void()> &draw_menu)
{
	if (m_should_quit) return false;
	poll_events();
	if (m_should_quit) return false;
	if (!m_session_running) return true;
	if (m_controller && m_session_focused && !update_input(menu_open)) return false;
	const uint64_t frame_start = SDL_GetTicksNS();
	uint64_t image_wait_ns = 0, eye_ns = 0, gpu_wait_ns = 0;
	XrFrameWaitInfo wait{XR_TYPE_FRAME_WAIT_INFO};
	XrFrameState state{XR_TYPE_FRAME_STATE};
	XrResult result = m_wait_frame(m_session, &wait, &state);
	const uint64_t work_start = SDL_GetTicksNS();
	if (!xr_ok(result)) {
		fail_xr("could not wait for the OpenXR frame", result);
		return false;
	}
	static int last_should_render = -1;
	if (last_should_render != int(state.shouldRender)) {
		last_should_render = int(state.shouldRender);
		fprintf(stderr, "OpenXR: shouldRender=%d\n", last_should_render);
	}
	XrFrameBeginInfo begin{XR_TYPE_FRAME_BEGIN_INFO};
	result = m_begin_frame(m_session, &begin);
	if (!xr_ok(result)) {
		fail_xr("could not begin the OpenXR frame", result);
		return false;
	}
	m_frame_begun = true;
	auto end_empty_frame = [&] {
		XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO};
		end.displayTime = state.predictedDisplayTime;
		end.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
		m_frame_begun = false;
		const XrResult end_result = m_end_frame(m_session, &end);
		if (!xr_ok(end_result)) {
			fail_xr("could not end the OpenXR frame", end_result);
			return false;
		}
		return true;
	};
	auto abort_frame = [&](XrSwapchain swapchain, bool acquired) {
		const std::string error = m_error.empty() ? "could not render the OpenXR frame" : m_error;
		if (acquired) {
			XrSwapchainImageReleaseInfo release{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
			const XrResult release_result = m_release_image(swapchain, &release);
			if (!xr_ok(release_result))
				fail_xr("could not release the OpenXR swapchain image", release_result);
		}
		end_empty_frame();
		m_error = error;
		return false;
	};
	auto render_image = [&](swapchain &chain, Uint8 clear_alpha, const std::function<bool()> &draw) {
		uint32_t index = 0;
		XrSwapchainImageAcquireInfo acquire{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
		XrResult image_result = m_acquire_image(chain.handle, &acquire, &index);
		if (!xr_ok(image_result)) {
			fail_xr("could not acquire the OpenXR swapchain image", image_result);
			return abort_frame(XR_NULL_HANDLE, false);
		}
		XrSwapchainImageWaitInfo image_wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
		image_wait.timeout = XR_INFINITE_DURATION;
		const uint64_t wait_start = SDL_GetTicksNS();
		image_result = m_wait_image(chain.handle, &image_wait);
		image_wait_ns += SDL_GetTicksNS() - wait_start;
		if (image_result != XR_SUCCESS) {
			fail_xr("could not wait for the OpenXR swapchain image", image_result);
			return abort_frame(XR_NULL_HANDLE, false);
		}
		SDL_ClearError();
		SDL_PropertiesID props = SDL_CreateProperties();
		if (!props) {
			fail_sdl("could not create swapchain texture properties");
			return abort_frame(chain.handle, true);
		}
		const bool properties_set =
			SDL_SetPointerProperty(props, SDL_PROP_TEXTURE_CREATE_GPU_TEXTURE_POINTER, chain.images[index]) &&
			SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_WIDTH_NUMBER, chain.size.width) &&
			SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_HEIGHT_NUMBER, chain.size.height) &&
			SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_FORMAT_NUMBER, m_pixel_format) &&
			SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_COLORSPACE_NUMBER, m_colorspace) &&
			SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_ACCESS_NUMBER, SDL_TEXTUREACCESS_TARGET);
		if (!properties_set) {
			fail_sdl("could not set swapchain texture properties");
			SDL_DestroyProperties(props);
			return abort_frame(chain.handle, true);
		}
		SDL_Texture *target = SDL_CreateTextureWithProperties(renderer, props);
		SDL_DestroyProperties(props);
		if (!target) {
			fail_sdl("could not create the swapchain render target");
			return abort_frame(chain.handle, true);
		}
		const bool rendered = SDL_SetRenderTarget(renderer, target) &&
			SDL_SetRenderDrawColor(renderer, 0, 0, 0, clear_alpha) &&
			SDL_RenderClear(renderer) && draw();
		if (!rendered) fail_sdl("could not draw the OpenXR swapchain image");
		const bool restored_target = SDL_SetRenderTarget(renderer, nullptr);
		if (!restored_target && rendered) fail_sdl("could not restore the render target");
		bool presented = false, idle = false;
		if (restored_target) {
			presented = SDL_RenderPresent(renderer);
			if (!presented) {
				if (rendered) fail_sdl("could not submit the OpenXR swapchain image");
				else fprintf(stderr, "OpenXR: could not submit the failed image for cleanup: %s\n", SDL_GetError());
			}
			if (presented) {
				const uint64_t idle_start = SDL_GetTicksNS();
				idle = SDL_WaitForGPUIdle(m_device);
				gpu_wait_ns += SDL_GetTicksNS() - idle_start;
				if (!idle) {
					if (rendered) fail_sdl("could not wait for the OpenXR GPU");
					else fprintf(stderr, "OpenXR: could not wait for the failed image's GPU work: %s\n", SDL_GetError());
				}
			}
		}
		if (!rendered || !restored_target || !presented || !idle) {
			SDL_DestroyTexture(target);
			// A rendered image is releasable only after its commands have been submitted and completed.
			return abort_frame(chain.handle, presented && idle);
		}
		SDL_DestroyTexture(target);
		XrSwapchainImageReleaseInfo release{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
		image_result = m_release_image(chain.handle, &release);
		if (!xr_ok(image_result)) {
			fail_xr("could not release the OpenXR swapchain image", image_result);
			return abort_frame(XR_NULL_HANDLE, false);
		}
		return true;
	};
	if (!state.shouldRender) return end_empty_frame();
	XrViewLocateInfo locate{XR_TYPE_VIEW_LOCATE_INFO};
	locate.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
	locate.displayTime = state.predictedDisplayTime;
	locate.space = m_space;
	XrViewState view_state{XR_TYPE_VIEW_STATE};
	uint32_t count = 0;
	result = m_locate_views(m_session, &locate, &view_state, m_view_count, &count, m_views.get());
	if (!xr_ok(result)) {
		fail_xr("could not locate the OpenXR views", result);
		return abort_frame(XR_NULL_HANDLE, false);
	}
	if (count != m_view_count) {
		fail("OpenXR view count changed");
		return abort_frame(XR_NULL_HANDLE, false);
	}
	if (!(view_state.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT) ||
		!(view_state.viewStateFlags & XR_VIEW_STATE_POSITION_VALID_BIT))
		return end_empty_frame();
	if (count != 2) {
		fail("primary stereo did not provide two eye views");
		return abort_frame(XR_NULL_HANDLE, false);
	}
	if (m_reference_change_time && state.predictedDisplayTime >= m_reference_change_time) {
		m_have_origin = false;
		m_heading_warning = false;
		m_reference_change_time = 0;
	}
	if (!m_have_origin) {
		const auto &orientation = m_views[0].pose.orientation;
		const auto anchor = xr_math::make_cockpit_anchor({
			(m_views[0].pose.position.x + m_views[1].pose.position.x) * 0.5f,
			(m_views[0].pose.position.y + m_views[1].pose.position.y) * 0.5f,
			(m_views[0].pose.position.z + m_views[1].pose.position.z) * 0.5f
		}, {orientation.x, orientation.y, orientation.z, orientation.w});
		if (!anchor) {
			if (!m_heading_warning) {
				fprintf(stderr, "OpenXR: waiting for a valid, nonvertical cockpit heading\n");
				m_heading_warning = true;
			}
			return end_empty_frame();
		}
		m_origin = *anchor;
		m_have_origin = true;
	}
	std::unique_ptr<XrCompositionLayerProjectionView[]> layers(new XrCompositionLayerProjectionView[count]);
	for (uint32_t i = 0; i < count; i++) {
		const uint64_t eye_start = SDL_GetTicksNS();
		const bool eye_ok = !before_eye || before_eye(static_cast<int>(i), m_views[i], m_origin);
		eye_ns += SDL_GetTicksNS() - eye_start;
		if (!eye_ok) {
			fail("could not render the OpenXR eye view");
			return abort_frame(XR_NULL_HANDLE, false);
		}
		layers[i] = {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW};
		layers[i].pose = m_views[i].pose;
		layers[i].fov = m_views[i].fov;
		if (!render_image(m_swapchains[i], 255, [&] {
			return SDL_RenderTexture(renderer, source, nullptr, nullptr);
		})) return false;
		layers[i].subImage.swapchain = m_swapchains[i].handle;
		layers[i].subImage.imageRect = {{0, 0}, m_swapchains[i].size};
		layers[i].subImage.imageArrayIndex = 0;
	}
	XrCompositionLayerProjection projection{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
	projection.space = m_space;
	projection.viewCount = count;
	projection.views = layers.get();
	const hud_image image = hud();
	if (!image.pixels || image.width <= 0 || image.height <= 0 || image.stride < size_t(image.width)) {
		fail("invalid OpenXR HUD image");
		return abort_frame(XR_NULL_HANDLE, false);
	}
	if (image.width != m_hud_width || image.height != m_hud_height) {
		if (m_hud_texture) SDL_DestroyTexture(m_hud_texture);
		m_hud_texture = nullptr;
		m_hud_width = m_hud_height = 0;
		m_hud_uploaded = false;
		m_hud_texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING,
			image.width, image.height);
		if (!m_hud_texture || !SDL_SetTextureBlendMode(m_hud_texture, SDL_BLENDMODE_NONE)) {
			fail_sdl("could not create the OpenXR HUD texture");
			return abort_frame(XR_NULL_HANDLE, false);
		}
		m_hud_width = image.width;
		m_hud_height = image.height;
		m_hud_pixels.resize(size_t(image.width) * image.height);
	}
	if (!menu_open && (!m_hud_uploaded || image.generation != m_hud_generation)) {
		for (int y = 0; y < image.height; y++)
			for (int x = 0; x < image.width; x++)
				m_hud_pixels[size_t(y) * image.width + x] = image.pixels[size_t(y) * image.stride + x] ^ 0xff000000u;
		if (!SDL_UpdateTexture(m_hud_texture, nullptr, m_hud_pixels.data(), image.width * int(sizeof(uint32_t)))) {
			fail_sdl("could not upload the OpenXR HUD texture");
			return abort_frame(XR_NULL_HANDLE, false);
		}
		m_hud_generation = image.generation;
		m_hud_uploaded = true;
	}
	if (!render_image(m_hud_swapchain, menu_open ? 255 : 0, [&] {
		if (menu_open) {
			draw_menu();
			return true;
		}
		return SDL_RenderTexture(renderer, m_hud_texture, nullptr, nullptr);
	})) return false;
	XrCompositionLayerQuad panel{XR_TYPE_COMPOSITION_LAYER_QUAD};
	panel.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT |
		XR_COMPOSITION_LAYER_UNPREMULTIPLIED_ALPHA_BIT;
	panel.space = m_space;
	panel.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
	panel.subImage.swapchain = m_hud_swapchain.handle;
	panel.subImage.imageRect = {{0, 0}, m_hud_swapchain.size};
	panel.pose.orientation = {0, m_origin.sin_half_yaw, 0, m_origin.cos_half_yaw};
	const auto panel_position = xr_math::cockpit_point(m_origin, {0, 0, -xr_math::hud_distance_m});
	panel.pose.position = {panel_position[0], panel_position[1], panel_position[2]};
	const auto panel_size = xr_math::hud_panel_size(menu_open, {image.width, image.height},
		{m_hud_swapchain.size.width, m_hud_swapchain.size.height}, xr_math::hud_width_m);
	if (!panel_size) {
		fail("invalid OpenXR HUD panel size");
		return abort_frame(XR_NULL_HANDLE, false);
	}
	panel.size = {(*panel_size)[0], (*panel_size)[1]};
	const XrCompositionLayerBaseHeader *headers[] = {
		reinterpret_cast<const XrCompositionLayerBaseHeader *>(&projection),
		reinterpret_cast<const XrCompositionLayerBaseHeader *>(&panel)
	};
	XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO};
	end.displayTime = state.predictedDisplayTime;
	end.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
	end.layerCount = 2;
	end.layers = headers;
	m_frame_begun = false;
	result = m_end_frame(m_session, &end);
	const uint64_t finished = SDL_GetTicksNS();
	if (!xr_ok(result)) {
		fail_xr("could not submit the OpenXR frame", result);
		return false;
	}
	const uint64_t work_ns = finished - work_start;
	m_timings.record(frame_start, work_start - frame_start, image_wait_ns, eye_ns, gpu_wait_ns,
		work_ns, state.predictedDisplayPeriod);
	if (m_timings.frames == 120) {
		const double n = m_timings.frames;
		fprintf(stderr, "OpenXR timing: %.1f submitted fps, period %.2f ms, submission avg/max %.2f/%.2f ms, "
			"over period %u/%u, frame wait %.2f ms, image wait %.2f ms, eyes %.2f ms, GPU idle %.2f ms\n",
			n * 1e9 / double(finished - m_timings.started), double(state.predictedDisplayPeriod) / 1e6,
			double(m_timings.work) / n / 1e6, double(m_timings.max_work) / 1e6,
			m_timings.over_budget, m_timings.frames, double(m_timings.wait) / n / 1e6,
			double(m_timings.image_wait) / n / 1e6, double(m_timings.eye) / n / 1e6,
			double(m_timings.gpu_wait) / n / 1e6);
		m_timings = {};
	}
	return true;
}

#endif
