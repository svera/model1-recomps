#ifdef __ANDROID__

#include "openxr_android.h"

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
	destroy_swapchains();
	if (m_space && m_destroy_space) m_destroy_space(m_space);
	if (m_session && m_destroy_session) m_destroy_session(m_session);
}

void openxr_android::fail(const char *message)
{
	m_error = message;
	fprintf(stderr, "OpenXR: %s%s%s\n", message, SDL_GetError()[0] ? ": " : "", SDL_GetError());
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
#undef LOAD
	return true;
}

bool openxr_android::init(SDL_GPUDevice *device, XrInstance instance, XrSystemId system)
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
	if (!xr_ok(SDL_CreateGPUXRSession(m_device, &session_info, &m_session))) {
		fail("could not create the OpenXR session");
		return false;
	}
	XrReferenceSpaceCreateInfo space_info{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
	space_info.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
	space_info.poseInReferenceSpace.orientation.w = 1.0f;
	if (!xr_ok(m_create_space(m_session, &space_info, &m_space))) {
		fail("could not create the OpenXR local space");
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
	SDL_GPUTextureFormat *formats = SDL_GetGPUXRSwapchainFormats(m_device, m_session, &format_count);
	if (!formats || format_count == 0) {
		fail("OpenXR provided no compatible swapchain formats");
		SDL_free(formats);
		return false;
	}
	SDL_GPUTextureFormat format = formats[0];
	for (int i = 0; i < format_count; i++)
		if (formats[i] == SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM_SRGB ||
			formats[i] == SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM_SRGB) {
			format = formats[i];
			break;
		}
	SDL_free(formats);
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
		if (!xr_ok(SDL_CreateGPUXRSwapchain(m_device, m_session, &info, format,
				&m_swapchains[i].handle, &m_swapchains[i].images))) {
			fail("could not create an OpenXR swapchain");
			return false;
		}
		m_swapchains[i].size = {static_cast<int32_t>(info.width), static_cast<int32_t>(info.height)};
	}
	return true;
}

void openxr_android::destroy_swapchains()
{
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
	while (m_poll_event(m_instance, &buffer) == XR_SUCCESS) {
		if (buffer.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
			auto *event = reinterpret_cast<XrEventDataSessionStateChanged *>(&buffer);
			if (event->state == XR_SESSION_STATE_READY && !m_session_running) {
				XrSessionBeginInfo begin{XR_TYPE_SESSION_BEGIN_INFO};
				begin.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
				if (xr_ok(m_begin_session(m_session, &begin))) {
					m_session_running = create_swapchains();
					if (!m_session_running) m_should_quit = true;
				} else {
					fail("could not begin the OpenXR session");
					m_should_quit = true;
				}
			} else if (event->state == XR_SESSION_STATE_STOPPING && m_session_running) {
				m_end_session(m_session);
				m_session_running = false;
				destroy_swapchains();
			} else if (event->state == XR_SESSION_STATE_EXITING ||
				event->state == XR_SESSION_STATE_LOSS_PENDING) {
				m_should_quit = true;
			}
		} else if (buffer.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING) {
			m_should_quit = true;
		}
		buffer = {XR_TYPE_EVENT_DATA_BUFFER};
	}
}

bool openxr_android::frame(SDL_Renderer *renderer, SDL_Texture *source,
	const std::function<void(int, const XrPosef &)> &before_eye)
{
	if (m_should_quit) return false;
	poll_events();
	if (!m_session_running) return true;
	XrFrameWaitInfo wait{XR_TYPE_FRAME_WAIT_INFO};
	XrFrameState state{XR_TYPE_FRAME_STATE};
	if (!xr_ok(m_wait_frame(m_session, &wait, &state))) {
		fail("could not wait for the OpenXR frame");
		return false;
	}
	XrFrameBeginInfo begin{XR_TYPE_FRAME_BEGIN_INFO};
	if (!xr_ok(m_begin_frame(m_session, &begin))) {
		fail("could not begin the OpenXR frame");
		return false;
	}
	m_frame_begun = true;
	auto abort_frame = [&](XrSwapchain swapchain, bool acquired) {
		if (acquired) {
			XrSwapchainImageReleaseInfo release{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
			m_release_image(swapchain, &release);
		}
		XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO};
		end.displayTime = state.predictedDisplayTime;
		end.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
		m_frame_begun = false;
		m_end_frame(m_session, &end);
		fail("could not render the OpenXR frame");
		return false;
	};
	XrViewLocateInfo locate{XR_TYPE_VIEW_LOCATE_INFO};
	locate.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
	locate.displayTime = state.predictedDisplayTime;
	locate.space = m_space;
	XrViewState view_state{XR_TYPE_VIEW_STATE};
	uint32_t count = 0;
	if (!xr_ok(m_locate_views(m_session, &locate, &view_state, m_view_count, &count, m_views.get())))
		return abort_frame(XR_NULL_HANDLE, false);
	std::unique_ptr<XrCompositionLayerProjectionView[]> layers(new XrCompositionLayerProjectionView[count]);
	for (uint32_t i = 0; i < count; i++) {
		if (before_eye) before_eye(static_cast<int>(i), m_views[i].pose);
		layers[i] = {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW};
		layers[i].pose = m_views[i].pose;
		layers[i].fov = m_views[i].fov;
		uint32_t index = 0;
		XrSwapchainImageAcquireInfo acquire{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
		if (!xr_ok(m_acquire_image(m_swapchains[i].handle, &acquire, &index)))
			return abort_frame(XR_NULL_HANDLE, false);
		bool image_acquired = true;
		XrSwapchainImageWaitInfo image_wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
		image_wait.timeout = XR_INFINITE_DURATION;
		if (!xr_ok(m_wait_image(m_swapchains[i].handle, &image_wait)))
			return abort_frame(m_swapchains[i].handle, image_acquired);
		SDL_PropertiesID props = SDL_CreateProperties();
		if (!props) return abort_frame(m_swapchains[i].handle, image_acquired);
		SDL_SetPointerProperty(props, SDL_PROP_TEXTURE_CREATE_GPU_TEXTURE_POINTER, m_swapchains[i].images[index]);
		SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_WIDTH_NUMBER, m_swapchains[i].size.width);
		SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_HEIGHT_NUMBER, m_swapchains[i].size.height);
		SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_FORMAT_NUMBER, SDL_PIXELFORMAT_RGBA32);
		SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_ACCESS_NUMBER, SDL_TEXTUREACCESS_TARGET);
		SDL_Texture *target = SDL_CreateTextureWithProperties(renderer, props);
		SDL_DestroyProperties(props);
		if (!target) return abort_frame(m_swapchains[i].handle, image_acquired);
		bool rendered = SDL_SetRenderTarget(renderer, target) &&
			SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255) &&
			SDL_RenderClear(renderer) &&
			SDL_RenderTexture(renderer, source, nullptr, nullptr);
		const bool restored_target = SDL_SetRenderTarget(renderer, nullptr);
		if (!rendered || !restored_target) {
			SDL_DestroyTexture(target);
			return abort_frame(m_swapchains[i].handle, image_acquired);
		}
		SDL_DestroyTexture(target);
		XrSwapchainImageReleaseInfo release{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
		if (!xr_ok(m_release_image(m_swapchains[i].handle, &release)))
			return abort_frame(XR_NULL_HANDLE, false);
		image_acquired = false;
		layers[i].subImage.swapchain = m_swapchains[i].handle;
		layers[i].subImage.imageRect = {{0, 0}, m_swapchains[i].size};
		layers[i].subImage.imageArrayIndex = 0;
	}
	XrCompositionLayerProjection projection{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
	projection.space = m_space;
	projection.viewCount = count;
	projection.views = layers.get();
	const XrCompositionLayerBaseHeader *header = reinterpret_cast<const XrCompositionLayerBaseHeader *>(&projection);
	XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO};
	end.displayTime = state.predictedDisplayTime;
	end.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
	end.layerCount = 1;
	end.layers = &header;
	m_frame_begun = false;
	return xr_ok(m_end_frame(m_session, &end));
}

#endif
