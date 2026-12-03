// Exercises the production half-sample shader's ray results, not rendered pixels.
#include "../src/gpu/gpu3d.h"
#include "../src/gpu/gpu3d_shaders.h"
#include "../src/machine/model1_raytrace.h"
#include <SDL3/SDL.h>
#include <glm/geometric.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

static void require(bool ok, const char *what)
{
	if (!ok) {
		fprintf(stderr, "%s: %s\n", what, SDL_GetError());
		std::exit(1);
	}
}

int main()
{
	require(SDL_Init(SDL_INIT_VIDEO), "SDL initialization");
	SDL_GPUDevice *dev = SDL_CreateGPUDevice(SDL_GPU_SHADERFORMAT_SPIRV | SDL_GPU_SHADERFORMAT_DXIL |
		SDL_GPU_SHADERFORMAT_MSL, std::getenv("GPU3D_VALIDATE") != nullptr, nullptr);
	require(dev != nullptr, "GPU device");
	const SDL_GPUShaderFormat formats = SDL_GetGPUShaderFormats(dev);
	const bool spirv = (formats & SDL_GPU_SHADERFORMAT_SPIRV) != 0;
	const bool dxil = (formats & SDL_GPU_SHADERFORMAT_DXIL) != 0;
	require(spirv || dxil || (formats & SDL_GPU_SHADERFORMAT_MSL), "GPU shader format");
	SDL_GPUComputePipelineCreateInfo ci{};
	ci.code = spirv ? gpu3d_rt_half_spv : dxil ? gpu3d_rt_half_dxil : reinterpret_cast<const uint8_t *>(gpu3d_rt_half_msl);
	ci.code_size = spirv ? sizeof gpu3d_rt_half_spv : dxil ? sizeof gpu3d_rt_half_dxil : sizeof gpu3d_rt_half_msl - 1;
	ci.format = spirv ? SDL_GPU_SHADERFORMAT_SPIRV : dxil ? SDL_GPU_SHADERFORMAT_DXIL : SDL_GPU_SHADERFORMAT_MSL;
	ci.entrypoint = spirv || dxil ? "main" : "main0";
	ci.num_readonly_storage_buffers = 5;
	ci.num_readwrite_storage_buffers = 1;
	ci.num_uniform_buffers = 1;
	ci.threadcount_x = ci.threadcount_y = 8;
	ci.threadcount_z = 1;
	SDL_GPUComputePipeline *pipeline = SDL_CreateGPUComputePipeline(dev, &ci);
	require(pipeline != nullptr, "ray-tracing pipeline");

	std::vector<model1_raytrace::triangle> triangles{
		{{-10, -10, 3}, {10, -10, 3}, {0, 10, 3}, 1, 0x112233},
		{{-10, -10, -1}, {10, -10, -1}, {0, 10, -1}, 2, 0xabcdef},
		{{-10, -10, -1}, {10, -10, -1}, {0, 10, -1}, 2, 0x778899},
		{{-10, -10, -3}, {10, -10, -3}, {0, 10, -3}, 3, 0x456789},
		{{-60, -10, -1}, {-50, 10, -1}, {-40, -10, -1}, 4, 0xabcdef, true},
		{{-60, -10, -3}, {-40, -10, -3}, {-50, 10, -3}, 5, 0xff0000},
		{{-90, -10, -1}, {-70, -10, -1}, {-80, 10, -1}, 6, 0xabcdef, true},
		{{-120, -10, -1}, {-110, 10, -1}, {-100, -10, -1}, 7, 0xabcdef},
		{{-150, -10, 3}, {-130, -10, 3}, {-140, 10, 3}, 8, 0xffffff, false, true},
		{{-150, -10, -1}, {-130, -10, -1}, {-140, 10, -1}, 9, 0xffff00, false, true},
		{{-180, -10, 3}, {-160, -10, 3}, {-170, 10, 3}, 10, 0x112233},
		{{-180, -3, -9}, {-160, -3, -9}, {-170, -3, 11}, 11, 0xaacc11},
	};
	for (uint32_t i = 0; i < 8193; i++) {
		const float x = 30 + float(i % 128) * 3, y = float(i / 128) * 3;
		triangles.push_back({{x, y, 4}, {x + 1, y, 4}, {x, y + 1, 4}, i + 10, i});
	}
	for (uint32_t i = 0; i < 64; i++) {
		const float front = 2 + float(i) * 0.5f, back = -1 - float(i) * 0.5f;
		triangles.push_back({{40, -10, front}, {60, -10, front}, {50, 10, front}, 10000 + i, 0x100000 + i});
		triangles.push_back({{40, -10, back}, {60, -10, back}, {50, 10, back}, 20000 + i, 0x200000 + i});
	}
	model1_raytrace::bvh scene(triangles);
	std::vector<gpu3d_rt_node> nodes(1);
	std::vector<gpu3d_rt_triangle> gpu_triangles(1);
	scene.append_gpu(nodes, gpu_triangles);

	constexpr uint32_t count = 34, width = count * 2;
	const std::array<uint32_t, 8> sources{UINT32_MAX, 1, 2, 3, 1, 2, UINT32_MAX, UINT32_MAX};
	const std::array<glm::vec3, 8> normals{{
		{0, 0, 1}, {0, 0, 1}, {0, 0, 1}, {0, 0, 1},
		{0, 0, -1}, {0.6f, 0, 0.8f}, {0, 0, 1}, {0, 0, 1},
	}};
	const std::array<glm::vec3, 8> lights{{
		{0, 0, 1}, {0, 0, 1}, {0, 0, 1}, {0, 0, 1},
		{0, 0, 1}, {0.6f, 0, 0.8f}, {1, 0, 0}, {0, 1, 0},
	}};
	std::array<uint32_t, width * 2> owners{};
	std::array<uint32_t, count * 3> indices{};
	std::array<gpu3d_rt_receiver, count> receivers{};
	std::array<gpu3d_rt_batch, count> batches{};
	std::array<uint32_t, count> expected{};
	for (uint32_t i = 0; i < count; i++) {
		const glm::vec3 origin = i == 33 ? glm::vec3{-170, 0, 1} : i == 32 ? glm::vec3{-140, 0, 1} : i < 8 ? glm::vec3{0, 0, 1} :
			i >= 29 ? glm::vec3{-110 + float(i - 29) * 30, 0, 1} :
			glm::vec3{48 + float(i % 5), float(i % 3) * 0.25f, 1};
		const glm::vec3 normal = i == 33 ? glm::vec3{0, 0, 1} :
			i < 8 ? normals[i] : glm::normalize(glm::normalize(origin) - glm::vec3{0, 0, -1});
		const glm::vec3 light = i < 8 ? lights[i] :
			glm::vec3{i % 2 ? 5e-9f : -5e-9f, 0, 1};
		const uint32_t source = i < 8 ? sources[i] : i % 3 == 0 ? 10000u : i % 3 == 1 ? 20000u : UINT32_MAX;
		for (uint32_t y = 0; y < 2; y++)
			owners[y * width + i * 2] = owners[y * width + i * 2 + 1] = i + 1;
		indices[i] = i;
		auto &receiver = receivers[i];
		auto &face = receiver.faces[0];
		for (auto &point : face.points)
			for (int axis = 0; axis < 3; axis++) point[axis] = origin[axis];
		face.screen[0] = float(i * 2);
		face.a[0] = face.b[1] = face.inverse_area = 1;
		for (int axis = 0; axis < 3; axis++) {
			face.normal[axis] = normal[axis];
			batches[i].light[axis] = light[axis];
		}
		receiver.source = source;
		receiver.batch = i;
		receiver.flags = RT_SHADOW | RT_WATER;
		batches[i].node_base = batches[i].triangle_base = 1;
		batches[i].node_count = uint32_t(nodes.size() - 1);
		const glm::vec3 start = origin + normal * std::max(0.002f, glm::length(origin) * 1e-4f);
		const bool shadow = glm::dot(normal, light) > 1e-4f && scene.occluded(start, light, source);
		const glm::vec3 reflection_normal = i == 33 ?
			glm::normalize(glm::normalize(origin) - glm::vec3{0, -1, 0}) : normal;
		if (i == 33)
			for (int axis = 0; axis < 3; axis++) receiver.reflection_normal[axis] = reflection_normal[axis];
		const auto reflected = scene.nearest(start, glm::reflect(glm::normalize(origin), reflection_normal), source);
		expected[i] = 0xa0000000u | (shadow ? 0x10000000u : 0u) |
			(reflected ? 0x40000000u | (reflected->color & 0x00ffffffu) : 0u);
	}
	require((expected[0] & 0xf0000000u) == 0xf0000000u, "fixture: shadow and reflection hits");
	require((expected[1] & 0xf0000000u) == 0xe0000000u, "fixture: ignored shadow caster");
	require(expected[2] == 0xf0456789u, "fixture: ignored nearest reflection");
	require((expected[5] & 0x40000000u) == 0, "fixture: reflection miss");
	require((expected[29] & 0x00ffffffu) == 0xabcdef, "fixture: two-sided back material");
	require((expected[30] & 0x00ffffffu) == 0xabcdef, "fixture: single-sided front material");
	require((expected[31] & 0x00ffffffu) == 0x202020, "fixture: opaque single-sided underside");
	require(expected[32] == 0xe0ffff00u, "fixture: decals reflect without casting shadows");
	require(expected[33] == 0xf0aacc11u, "fixture: independent reflection and shadow normals");

	const void *data[] = {owners.data(), receivers.data(), batches.data(), nodes.data(), gpu_triangles.data(), indices.data()};
	const uint32_t sizes[] = {sizeof owners, sizeof receivers, sizeof batches, uint32_t(nodes.size() * sizeof nodes[0]),
		uint32_t(gpu_triangles.size() * sizeof gpu_triangles[0]), sizeof indices};
	SDL_GPUBuffer *buffers[6]{};
	uint32_t offsets[6]{}, total = 0;
	for (int i = 0; i < 6; i++) {
		offsets[i] = total;
		total += sizes[i];
		SDL_GPUBufferCreateInfo info{};
		info.size = sizes[i];
		info.usage = SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_READ |
			(i == 5 ? SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_WRITE : 0);
		buffers[i] = SDL_CreateGPUBuffer(dev, &info);
		require(buffers[i] != nullptr, "GPU buffer");
	}
	SDL_GPUTransferBufferCreateInfo upload_info{};
	upload_info.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
	upload_info.size = total;
	SDL_GPUTransferBuffer *upload = SDL_CreateGPUTransferBuffer(dev, &upload_info);
	require(upload != nullptr, "upload buffer");
	SDL_GPUTransferBufferCreateInfo download_info{};
	download_info.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
	download_info.size = sizeof indices;
	SDL_GPUTransferBuffer *download = SDL_CreateGPUTransferBuffer(dev, &download_info);
	require(download != nullptr, "download buffer");
	auto *mapped = static_cast<uint8_t *>(SDL_MapGPUTransferBuffer(dev, upload, false));
	require(mapped != nullptr, "map upload");
	for (int i = 0; i < 6; i++) std::memcpy(mapped + offsets[i], data[i], sizes[i]);
	SDL_UnmapGPUTransferBuffer(dev, upload);

	SDL_GPUCommandBuffer *cb = SDL_AcquireGPUCommandBuffer(dev);
	require(cb != nullptr, "GPU command buffer");
	SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cb);
	for (int i = 0; i < 6; i++) {
		const SDL_GPUTransferBufferLocation src{upload, offsets[i]};
		const SDL_GPUBufferRegion dst{buffers[i], 0, sizes[i]};
		SDL_UploadToGPUBuffer(copy, &src, &dst, false);
	}
	SDL_EndGPUCopyPass(copy);
	SDL_GPUStorageBufferReadWriteBinding rw{};
	rw.buffer = buffers[5];
	SDL_GPUComputePass *compute = SDL_BeginGPUComputePass(cb, nullptr, 0, &rw, 1);
	SDL_BindGPUComputePipeline(compute, pipeline);
	SDL_BindGPUComputeStorageBuffers(compute, 0, buffers, 5);
	const uint32_t uniforms[8] = {width, 2, 0, 1, count, 3, 0, 0};
	SDL_PushGPUComputeUniformData(cb, 0, uniforms, sizeof uniforms);
	SDL_DispatchGPUCompute(compute, (count + 7) / 8, 1, 1);
	SDL_EndGPUComputePass(compute);
	copy = SDL_BeginGPUCopyPass(cb);
	const SDL_GPUBufferRegion src{buffers[5], 0, sizeof indices};
	const SDL_GPUTransferBufferLocation dst{download, 0};
	SDL_DownloadFromGPUBuffer(copy, &src, &dst);
	SDL_EndGPUCopyPass(copy);
	SDL_GPUFence *fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cb);
	require(fence != nullptr, "submit GPU work");
	require(SDL_WaitForGPUFences(dev, true, &fence, 1), "wait for GPU");
	SDL_ReleaseGPUFence(dev, fence);
	const auto *results = static_cast<const uint32_t *>(SDL_MapGPUTransferBuffer(dev, download, false));
	require(results != nullptr, "map ray results");
	for (uint32_t i = 0; i < count; i++) {
		if (results[count + 2 * i] != expected[i]) {
			fprintf(stderr, "ray %u: expected %08x, got %08x\n", i, expected[i], results[count + 2 * i]);
			return 1;
		}
	}
	SDL_UnmapGPUTransferBuffer(dev, download);

	{
		constexpr uint32_t w = 9, h = 5, n = 2, half_count = 15;
		std::array<uint32_t, w * h> sample_owners{};
		for (uint32_t y = 1; y < h; y++)
			for (uint32_t x = 0; x < w; x++)
				sample_owners[y * w + x] = x >= 4 && x < 8 ? 2 : 1;
		sample_owners[2 * w + 2] = 2;
		std::array<gpu3d_rt_receiver, 2> sample_receivers{receivers[0], receivers[1]};
		for (auto &receiver : sample_receivers) {
			auto &face = receiver.faces[0];
			face.screen[0] = face.screen[1] = 0;
			face.a[0] = face.b[1] = 100;
			face.inverse_area = 0.0001f;
		}
		std::array<uint32_t, n + 2 * half_count> sample_indices{};
		sample_indices[1] = 1;
		batches[0].local_light_count = 1;
		batches[0].local_lights[0] = {{0, 0, 2}, 42};
		const void *inputs[] = {sample_owners.data(), sample_receivers.data(), batches.data(), nodes.data(),
			gpu_triangles.data(), sample_indices.data()};
		const uint32_t lengths[] = {sizeof sample_owners, sizeof sample_receivers, sizeof batches,
			uint32_t(nodes.size() * sizeof nodes[0]), uint32_t(gpu_triangles.size() * sizeof gpu_triangles[0]),
			sizeof sample_indices};
		SDL_GPUBuffer *sample_buffers[6]{};
		uint32_t locations[6]{}, bytes = 0;
		for (int i = 0; i < 6; i++) {
			locations[i] = bytes; bytes += lengths[i];
			SDL_GPUBufferCreateInfo info{};
			info.size = lengths[i];
			info.usage = SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_READ |
				(i == 5 ? SDL_GPU_BUFFERUSAGE_COMPUTE_STORAGE_WRITE : 0);
			sample_buffers[i] = SDL_CreateGPUBuffer(dev, &info);
			require(sample_buffers[i] != nullptr, "sample GPU buffer");
		}
		SDL_GPUTransferBufferCreateInfo ui{};
		ui.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD; ui.size = bytes;
		SDL_GPUTransferBuffer *up = SDL_CreateGPUTransferBuffer(dev, &ui);
		ui.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD; ui.size = sizeof sample_indices;
		SDL_GPUTransferBuffer *down = SDL_CreateGPUTransferBuffer(dev, &ui);
		require(up && down, "sample transfer buffers");
		auto run_samples = [&](uint32_t mode) {
			auto *stage = static_cast<uint8_t *>(SDL_MapGPUTransferBuffer(dev, up, false));
			require(stage != nullptr, "map sample upload");
			for (int i = 0; i < 6; i++) std::memcpy(stage + locations[i], inputs[i], lengths[i]);
			SDL_UnmapGPUTransferBuffer(dev, up);
			SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(dev);
			require(cmd != nullptr, "sample command buffer");
			SDL_GPUCopyPass *cp = SDL_BeginGPUCopyPass(cmd);
			for (int i = 0; i < 6; i++) {
				const SDL_GPUTransferBufferLocation from{up, locations[i]};
				const SDL_GPUBufferRegion to{sample_buffers[i], 0, lengths[i]};
				SDL_UploadToGPUBuffer(cp, &from, &to, false);
			}
			SDL_EndGPUCopyPass(cp);
			SDL_GPUStorageBufferReadWriteBinding binding{};
			binding.buffer = sample_buffers[5];
			SDL_GPUComputePass *pass = SDL_BeginGPUComputePass(cmd, nullptr, 0, &binding, 1);
			SDL_BindGPUComputePipeline(pass, pipeline);
			SDL_BindGPUComputeStorageBuffers(pass, 0, sample_buffers, 5);
			const uint32_t k[8] = {w, h, 1, 4, n, mode, 0, 0};
			SDL_PushGPUComputeUniformData(cmd, 0, k, sizeof k);
			SDL_DispatchGPUCompute(pass, 1, 1, 1);
			SDL_EndGPUComputePass(pass);
			cp = SDL_BeginGPUCopyPass(cmd);
			const SDL_GPUBufferRegion from{sample_buffers[5], 0, sizeof sample_indices};
			const SDL_GPUTransferBufferLocation to{down, 0};
			SDL_DownloadFromGPUBuffer(cp, &from, &to);
			SDL_EndGPUCopyPass(cp);
			SDL_GPUFence *done = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd);
			require(done && SDL_WaitForGPUFences(dev, true, &done, 1), "sample GPU wait");
			SDL_ReleaseGPUFence(dev, done);
			const auto *values = static_cast<const uint32_t *>(SDL_MapGPUTransferBuffer(dev, down, false));
			require(values != nullptr, "map sample results");
			std::array<uint32_t, n + 2 * half_count> results;
			std::copy_n(values, results.size(), results.begin());
			SDL_UnmapGPUTransferBuffer(dev, down);
			return results;
		};
		for (uint32_t mode : {1u, 2u, 3u}) {
			const auto values = run_samples(mode);
			const uint32_t mask = (mode & 1u ? 0xc0ffffffu : 0u) | (mode & 2u ? 0x30000000u : 0u);
			const uint32_t light_flag = mode & 2u ? 0x08000000u : 0u;
			require(values[n + 2 * 5] == ((expected[0] & mask) | light_flag), "half sample");
			require(values[n + 2 * 6] == 0, "mixed-owner half block");
			require(values[n + 2 * 7] == (expected[1] & mask), "independent effect quality");
			require(values[n] == ((expected[0] & mask) | light_flag), "clipped half block");
			require(values[n + 2 * 9] == ((expected[0] & mask) | light_flag), "partial half block");
			if (mode & 2u) {
				const float falloff = 1.0f - 0.998f / 16.0f;
				require(std::abs(std::bit_cast<float>(values[n + 2 * 5 + 1]) - 2.0f * falloff * falloff) < 1e-4f,
					"half local-light intensity");
			}
		}
		batches[0].local_lights[0].intensity = 0.25f;
		for (uint32_t mode : {2u, 3u}) {
			const auto dimmed = run_samples(mode);
			const float falloff = 1.0f - 0.998f / 16.0f;
			require(std::abs(std::bit_cast<float>(dimmed[n + 2 * 5 + 1]) - 0.5f * falloff * falloff) < 1e-4f,
				"half local-light per-source intensity");
		}
		batches[0].local_lights[0].position[2] = 4;
		const auto blocked = run_samples(3);
		require((blocked[n + 2 * 5] & 0x08000000u) != 0 &&
			std::bit_cast<float>(blocked[n + 2 * 5 + 1]) == 0, "half local-light occlusion");
		for (auto *buffer : sample_buffers) SDL_ReleaseGPUBuffer(dev, buffer);
		SDL_ReleaseGPUTransferBuffer(dev, up);
		SDL_ReleaseGPUTransferBuffer(dev, down);
	}

	{
		auto renderer = gpu3d_create_sdlgpu_on(dev);
		require(renderer && renderer->prepare_raytrace_shadows(), "production ray-tracing renderer");
		gpu3d_poly poly{};
		poly.cx1 = poly.cy1 = 1;
		poly.colour = 0x123456;
		gpu3d_span spans[2] = {{0, 0, 0, 1}, {0, 1, 0, 1}};
		uint32_t receiver_index = 0, pixels[4] = {};
		gpu3d_raytrace rt{&receiver_index, receivers.data(), 1, batches.data(), batches.size(),
			nodes.data(), nodes.size(), gpu_triangles.data(), gpu_triangles.size(), true, true};
		auto draw = [&](bool hit) {
			double elapsed = -1;
			require(renderer->draw_raytrace(&poly, 1, spans, 2, 0, pixels, sizeof pixels, 2, 2, 0, 1, rt, &elapsed),
				"production ray-tracing draw");
			require(hit ? elapsed == 0 : elapsed > 0, hit ? "expected reused readback" : "expected GPU submission");
		};
		draw(false);
		std::fill(std::begin(pixels), std::end(pixels), 0x112233);
		draw(true);
		poly.colour ^= 1; draw(false); draw(true);
		spans[0].xb = 0; draw(false); draw(true);
		receivers[0].source ^= 1; draw(false); draw(true);
		batches[0].light[0] += 0.1f; draw(false); draw(true);
		nodes[1].minimum[0] -= 0.1f; draw(false); draw(true);
		gpu_triangles[1].colour ^= 1; draw(false); draw(true);
		rt.reflections_half = false; draw(false); draw(true);
		rt.shadows_half = false; draw(false); draw(true);
		rt.receiver_count = 2; draw(false); draw(true);
		receiver_index = 1; draw(false); draw(true);
		double clipped_ms = -1;
		require(renderer->draw_raytrace(&poly, 1, spans, 2, 0, pixels, sizeof pixels, 2, 2, 0, 0, rt, &clipped_ms) &&
			clipped_ms > 0, "changed readback clip submits GPU work");
		draw(false); draw(true);
		uint32_t wider_pixels[8] = {};
		double wider_ms = -1;
		require(renderer->draw_raytrace(&poly, 1, spans, 2, 0, wider_pixels, sizeof wider_pixels, 4, 2, 0, 1, rt, &wider_ms) &&
			wider_ms > 0, "changed readback size submits GPU work");
		draw(false); draw(true);
		if (renderer->supports_raytrace_targets()) {
			require(renderer->make_targets(2, 2, 2), "production render targets");
			require(renderer->draw_raytrace_target(&poly, 1, spans, 2, 0, 2, 2, 0, 1, 0, rt), "production target draw");
			require(renderer->supports_motion_blur(), "production motion-blur capability");
			gpu3d_motion_poly geometry{};
			geometry.enabled = 1;
			const float screen[4][2] = {{0, 0}, {2, 0}, {2, 2}, {0, 2}};
			for (int v = 0; v < 4; v++) {
				std::copy_n(screen[v], 2, geometry.screen[v]);
				geometry.inverse_z[v] = 0.1f;
				geometry.previous[v][0] = (screen[v][0] + .1f) * 10;
				geometry.previous[v][1] = screen[v][1] * 10;
				geometry.previous[v][2] = 10;
			}
			const gpu3d_motion motion{&geometry, 1, .5f, 1};
			renderer->set_motion_blur(&motion);
			require(renderer->supports_motion_blur(), "production motion-blur shaders");
			require(renderer->draw_target(&poly, 1, spans, 2, 0, 2, 2, 0, 1, 1), "motion-blurred target submission");
			require(renderer->draw_raytrace_target(&poly, 1, spans, 2, 0, 2, 2, 0, 1, 0, rt), "ray-traced motion-blur submission");
			require(SDL_WaitForGPUIdle(dev), "motion-blur submissions completed");
			renderer->set_motion_blur(nullptr);
			draw(true);
		}
		double elapsed = -1;
		require(renderer->draw(&poly, 1, spans, 2, 0, pixels, sizeof pixels, 2, 2, 0, 1, &elapsed), "non-ray-traced draw");
		draw(false); draw(true);
		renderer->test_repeat = 2; draw(false);
		renderer->test_repeat = 1; draw(false); draw(true);
	}

	for (auto *buffer : buffers) SDL_ReleaseGPUBuffer(dev, buffer);
	SDL_ReleaseGPUTransferBuffer(dev, upload);
	SDL_ReleaseGPUTransferBuffer(dev, download);
	SDL_ReleaseGPUComputePipeline(dev, pipeline);
	SDL_DestroyGPUDevice(dev);
	SDL_Quit();
	puts("GPU ray-tracing results passed");
}
