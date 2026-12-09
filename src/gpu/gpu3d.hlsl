// The 3D on the GPU, SDL_GPU's compute (src/gpu/gpu3d_sdlgpu.cpp): Vulkan (SPIR-V) and Direct3D 12
// (DXIL), gpu3d_metal.mm's kernels in HLSL. The rows' spans above 1x are model1::fill_quad_hd's
// (ours); the pixels' rule is the rasterizer's (model1_video.cpp: draw_hline, draw_hline_moired and
// fill_quad_hd's model shadow).
//
// The one float sum (an edge's crossing, ax + (yc - ay) * dx / dy) as an x86-64 build has it: each
// step rounded on its own (`precise`), the division correctly rounded (fdiv: a GPU's divide is
// within 2.5 ulp), a float to an int as SSE's cvttss2si.
//
// The picture isn't on the GPU (a discrete card's memory isn't the CPU's): the pixels pass writes
// each pixel's result (res) and what it is (kind, a byte a pixel: 0 untouched, 1 a colour, 2 a
// shadow over the picture beneath, res its half colour), and the CPU puts them into the picture.
// Or, on the host's renderer's own device, the target pass writes the 3D straight into one of its
// textures (gpu3d::draw_target), keyed for the GPU's putting the picture together.
//
// Built once per kernel (-D K_CLEAR, K_ROWS, K_SOLID, K_SHADOW, K_PIXELS, K_TARGET,
// K_RT_HALF, K_RT_PIXELS, K_RT_TARGET) by tools/gpu/shaders.sh
// into src/gpu/gpu3d_shaders.h; resources in SDL_GPU's layout for compute (read-only storage
// buffers t0.. space 0, read-write u0.. space 1, uniforms b0 space 2).
//
// Every buffer is a byte-address buffer (ByteAddressBuffer, loads and stores by byte offset), not a
// structured buffer: SDL_GPU's Direct3D 12 backend binds storage buffers as raw views (R32_TYPELESS,
// D3D12_BUFFER_*_FLAG_RAW), and a raw view in a structured buffer's slot is undefined there. NVIDIA's
// recent drivers read it anyway; AMD's (a Radeon 780M, vf1-recomp #10) drew nothing. Vulkan has no
// such distinction (SPIR-V's storage buffers are the same either way).
#if defined(K_MOTION_SOURCE)
#define K_TARGET
#define MOTION_SOURCE
#endif
#if defined(K_MOTION_RT_SOURCE)
#define K_RT_TARGET
#define MOTION_SOURCE
#endif
#define LD(b, i) (b).Load((i) * 4u)
#define ST(b, i, v) (b).Store((i) * 4u, (v))

float fdiv(float a, float b)
{
	const uint ua = asuint(a), ub = asuint(b);
	const uint sign = (ua ^ ub) & 0x80000000u;
	int ea = int((ua >> 23) & 0xffu), eb = int((ub >> 23) & 0xffu);
	uint ma = ua & 0x7fffffu, mb = ub & 0x7fffffu;
	if (ea == 255 || eb == 255) {
		if (ea == 255 && ma != 0u) return asfloat(ua | 0x00400000u);
		if (eb == 255 && mb != 0u) return asfloat(ub | 0x00400000u);
		if (ea == 255 && eb == 255) return asfloat(0xffc00000u);
		if (ea == 255) return asfloat(sign | 0x7f800000u);
		return asfloat(sign);
	}
	if (eb == 0 && mb == 0u) {
		if (ea == 0 && ma == 0u) return asfloat(0xffc00000u);
		return asfloat(sign | 0x7f800000u);
	}
	if (ea == 0 && ma == 0u) return asfloat(sign);
	if (ea == 0) { const int sh = 23 - int(firstbithigh(ma)); ma <<= sh; ea = 1 - sh; } else ma |= 0x800000u;
	if (eb == 0) { const int sh = 23 - int(firstbithigh(mb)); mb <<= sh; eb = 1 - sh; } else mb |= 0x800000u;
	int e = ea - eb + 127;
	if (ma < mb) { ma <<= 1; e--; }
	uint q = 0u, r = ma;
	[unroll] for (int i = 0; i < 26; i++) {
		q <<= 1;
		if (r >= mb) { r -= mb; q |= 1u; }
		r <<= 1;
	}
	bool sticky = r != 0u;
	if (e <= 0) {
		const int sh = 1 - e;
		if (sh >= 26) { sticky = sticky || q != 0u; q = 0u; }
		else { sticky = sticky || (q & ((1u << sh) - 1u)) != 0u; q >>= sh; }
		e = 0;
	}
	uint m = q >> 2;
	const bool g = (q & 2u) != 0u, rest = (q & 1u) != 0u || sticky;
	if (g && (rest || (m & 1u) != 0u)) m++;
	if (e == 0) return asfloat(sign | m);
	if (m == 0x1000000u) { m >>= 1; e++; }
	if (e >= 255) return asfloat(sign | 0x7f800000u);
	return asfloat(sign | (uint(e) << 23) | (m & 0x7fffffu));
}
int ftoi(float x) { return abs(x) < 2147483648.0f ? int(x) : int(0x80000000u); }

struct poly {
	float x[4]; float y[4];
	int cx0; int cx1; int cy0; int cy1;
	int y0; int rows;
	uint span0; uint colour; uint flags; uint batch;
};
struct span { uint poly; int y; int xa; int xb; };
#define SHADOW 1u
#define CHECKER 2u
#define MODEL_SHADOW 4u
#define SCENERY 8u
#define LINE 32u
#define L 8u   // the threads a span (each every L-th pixel of it: neighbours write neighbours)
#define KEY 0xff000000u
#define SHADOW_KEY 0xfd000000u
#define MOIRE_MARK 0x01000000u

// ---- the region's owners, depths and shadows cleared ----
#ifdef K_CLEAR
RWByteAddressBuffer owner : register(u0, space1);
RWByteAddressBuffer depth : register(u1, space1);
RWByteAddressBuffer shade : register(u2, space1);
cbuffer k : register(b0, space2) { uint k_off; uint k_n; uint k_pad0; uint k_pad1; };
[numthreads(64, 1, 1)]
void main(uint3 t : SV_DispatchThreadID)
{
	const uint i = t.x + t.y * 65535u * 64u;
	if (i >= k_n) return;
	ST(owner, k_off + i, 0u); ST(depth, k_off + i, 0u); ST(shade, k_off + i, 0xffffffffu);
}
#endif

#if defined(K_RT_HALF)
ByteAddressBuffer owner : register(t0, space0);
ByteAddressBuffer receivers : register(t1, space0);
ByteAddressBuffer batches : register(t2, space0);
ByteAddressBuffer nodes : register(t3, space0);
ByteAddressBuffer triangles : register(t4, space0);
RWByteAddressBuffer indices : register(u0, space1);
#elif defined(K_RT_PIXELS) || defined(K_RT_TARGET)
ByteAddressBuffer polys : register(t0, space0);
ByteAddressBuffer owner : register(t1, space0);
ByteAddressBuffer shade : register(t2, space0);
ByteAddressBuffer indices : register(t3, space0);
ByteAddressBuffer receivers : register(t4, space0);
ByteAddressBuffer batches : register(t5, space0);
ByteAddressBuffer nodes : register(t6, space0);
ByteAddressBuffer triangles : register(t7, space0);
#endif

#if defined(K_RT_HALF) || defined(K_RT_PIXELS) || defined(K_RT_TARGET)
float3 load3(ByteAddressBuffer b, uint at) { return asfloat(b.Load3(at)); }
float2 load2(ByteAddressBuffer b, uint at) { return asfloat(b.Load2(at)); }

bool rt_box(float3 origin, float3 direction, float3 inverse, uint at, float far_t, out float near_t)
{
	const float3 minimum = load3(nodes, at), maximum = load3(nodes, at + 12u);
	const bool3 parallel = abs(direction) < 1e-8f;
	near_t = 0.0f;
	if (any(and(parallel, or(origin < minimum, origin > maximum)))) return false;
	const float3 a = (minimum - origin) * inverse, b = (maximum - origin) * inverse;
	const float3 lo = min(a, b), hi = max(a, b);
	const float3 near_planes = float3(parallel.x ? 0.0f : lo.x, parallel.y ? 0.0f : lo.y, parallel.z ? 0.0f : lo.z);
	const float3 far_planes = float3(parallel.x ? far_t : hi.x, parallel.y ? far_t : hi.y, parallel.z ? far_t : hi.z);
	near_t = max(0.0f, max(near_planes.x, max(near_planes.y, near_planes.z)));
	far_t = min(far_t, min(far_planes.x, min(far_planes.y, far_planes.z)));
	return near_t <= far_t && far_t > 1e-4f;
}

float rt_hit(float3 origin, float3 direction, uint at)
{
	const float3 a = load3(triangles, at);
	const float3 edge1 = load3(triangles, at + 12u) - a, edge2 = load3(triangles, at + 24u) - a;
	const float3 p = cross(direction, edge2);
	const float determinant = dot(edge1, p);
	if (!isfinite(determinant) || abs(determinant) < 1e-8f) return -1.0f;
	const float inverse = 1.0f / determinant;
	const float3 from_a = origin - a;
	const float u = dot(from_a, p) * inverse;
	if (u < 0.0f || u > 1.0f) return -1.0f;
	const float3 q = cross(from_a, edge1);
	const float v = dot(direction, q) * inverse;
	if (v < 0.0f || u + v > 1.0f) return -1.0f;
	const float distance = dot(edge2, q) * inverse;
	return distance > 1e-4f && isfinite(distance) ? distance : -1.0f;
}

bool rt_occluded(float3 origin, float3 direction, float max_distance, uint batch_at, uint source)
{
	const uint node_base = batches.Load(batch_at + 12u), triangle_base = batches.Load(batch_at + 16u);
	if (!batches.Load(batch_at + 20u) || !all(isfinite(origin))) return false;
	const float3 inverse = 1.0f / direction;
	uint pending[64], count = 1;
	pending[0] = 0;
	while (count) {
		const uint at = (node_base + pending[--count]) * 40u;
		float near_t;
		if (!rt_box(origin, direction, inverse, at, max_distance, near_t)) continue;
		const uint first = nodes.Load(at + 24u), n = nodes.Load(at + 28u);
		if (n) {
			for (uint i = 0; i < n; i++) {
				const uint triangle_at = (triangle_base + first + i) * 44u;
				if (!(triangles.Load(triangle_at + 40u) & 0x02000000u) &&
					triangles.Load(triangle_at + 36u) != source) {
					const float distance = rt_hit(origin, direction, triangle_at);
					if (distance > 0 && distance < max_distance) return true;
				}
			}
		} else if (count + 2u <= 64u) {
			pending[count++] = nodes.Load(at + 32u);
			pending[count++] = nodes.Load(at + 36u);
		}
	}
	return false;
}

bool rt_reflection(float3 origin, float3 direction, uint batch_at, uint source, out uint colour)
{
	const uint node_base = batches.Load(batch_at + 12u), triangle_base = batches.Load(batch_at + 16u);
	colour = 0u;
	if (!batches.Load(batch_at + 20u) || !all(isfinite(origin)) || !all(isfinite(direction))) return false;
	const float3 inverse = 1.0f / direction;
	float closest = 3.402823466e+38f;
	bool found = false;
	uint closest_leaf = 0u, closest_triangle = 0u;
	uint pending[64], count = 1;
	float pending_near[64], root_near;
	if (!rt_box(origin, direction, inverse, node_base * 40u, closest, root_near)) return false;
	pending[0] = 0;
	pending_near[0] = root_near;
	while (count) {
		--count;
		if (pending_near[count] > closest) continue;
		const uint at = (node_base + pending[count]) * 40u;
		const uint first = nodes.Load(at + 24u), n = nodes.Load(at + 28u);
		if (n) {
			for (uint i = 0; i < n; i++) {
				const uint triangle_at = (triangle_base + first + i) * 44u;
				if (triangles.Load(triangle_at + 36u) == source) continue;
				const float distance = rt_hit(origin, direction, triangle_at);
				// Equal-distance hits retain the original right-first leaf order.
				if (distance > 0.0f && (distance < closest ||
					(distance == closest && (first > closest_leaf ||
					(first == closest_leaf && i < closest_triangle))))) {
					closest = distance;
					closest_leaf = first;
					closest_triangle = i;
					const uint material = triangles.Load(triangle_at + 40u);
					const float3 a = asfloat(triangles.Load3(triangle_at));
					const float3 b = asfloat(triangles.Load3(triangle_at + 12u));
					const float3 c = asfloat(triangles.Load3(triangle_at + 24u));
					const bool underside = (material & 0x01000000u) &&
						dot(cross(b - a, c - a), direction) > 0.0f;
					colour = underside ? 0x202020u : material & 0x00ffffffu;
					found = true;
				}
			}
		} else if (count + 2u <= 64u) {
			const uint left = nodes.Load(at + 32u), right = nodes.Load(at + 36u);
			float left_near, right_near;
			const bool left_hit = rt_box(origin, direction, inverse, (node_base + left) * 40u, closest, left_near);
			const bool right_hit = rt_box(origin, direction, inverse, (node_base + right) * 40u, closest, right_near);
			if (left_hit && right_hit) {
				const bool left_first = left_near < right_near;
				pending[count] = left_first ? right : left;
				pending_near[count++] = left_first ? right_near : left_near;
				pending[count] = left_first ? left : right;
				pending_near[count++] = left_first ? left_near : right_near;
			} else if (left_hit || right_hit) {
				pending[count] = left_hit ? left : right;
				pending_near[count++] = left_hit ? left_near : right_near;
			}
		}
	}
	return found;
}

uint rt_colour(uint colour, uint polygon, float2 pixel, bool reuse_reflection, bool reuse_shadow,
	bool no_shadow, bool no_reflection, bool sample_lighting, bool reuse_lighting,
	inout bool cached_shadow, inout bool cached_hit, inout uint cached_colour, inout float cached_illumination)
{
	const uint receiver_index = LD(indices, polygon);
	if (receiver_index == 0xffffffffu) return colour;
	const uint receiver_at = receiver_index * 176u;
	const uint source = receivers.Load(receiver_at + 152u);
	const uint batch_at = receivers.Load(receiver_at + 156u) * 1308u;
	const uint flags = receivers.Load(receiver_at + 160u);
	bool shadow_done = !(flags & 1u) || no_shadow || reuse_shadow;
	bool reflection_done = !(flags & 6u) || no_reflection || reuse_reflection;
	bool lighting_done = !sample_lighting || reuse_lighting || batches.Load(batch_at + 24u) == 0u;
	float illumination = reuse_lighting ? cached_illumination : 0.0f;
	bool shadowed = reuse_shadow && cached_shadow, reflected = reuse_reflection && cached_hit;
	uint hit_colour = reuse_reflection ? cached_colour : 0u;
	for (uint i = 0; i < 2; i++) {
		if (shadow_done && reflection_done && lighting_done) break;
		const uint at = receiver_at + i * 76u;
		const float inverse_area = asfloat(receivers.Load(at + 72u));
		if (!inverse_area) continue;
		const float2 p = pixel - load2(receivers, at + 36u);
		const float2 a = load2(receivers, at + 44u), b = load2(receivers, at + 52u);
		const float u = (p.x * b.y - p.y * b.x) * inverse_area;
		const float v = (a.x * p.y - a.y * p.x) * inverse_area;
		if (u < -0.01f || v < -0.01f || u + v > 1.01f) continue;
		const float3 p0 = load3(receivers, at), p1 = load3(receivers, at + 12u), p2 = load3(receivers, at + 24u);
		const float w0 = (1 - u - v) / p0.z, w1 = u / p1.z, w2 = v / p2.z;
		const float total = w0 + w1 + w2;
		if (!isfinite(total) || total <= 0) continue;
		const float3 origin = (p0 * w0 + p1 * w1 + p2 * w2) / total;
		const float bias = max(0.002f, length(origin) * 1e-4f);
		const float3 normal = load3(receivers, at + 60u), start = origin + normal * bias;
		if (!shadow_done && dot(normal, load3(batches, batch_at)) > 1e-4f) {
			shadowed = rt_occluded(start, load3(batches, batch_at), 3.402823466e+38f, batch_at, source);
			shadow_done = true;
		}
		if (!lighting_done) {
			const uint count = min(batches.Load(batch_at + 24u), 64u);
			for (uint j = 0; j < count; j++) {
				const uint light_at = batch_at + 28u + j * 20u;
				if (batches.Load(light_at + 12u) == source) continue;
				const float3 delta = load3(batches, light_at) - start;
				const float distance = length(delta);
				if (!(distance > 1e-4f && distance < 16.0f)) continue;
				const float3 direction = delta / distance;
				const float cosine = dot(normal, direction);
				if (cosine <= 0.0f || rt_occluded(start, direction, distance, batch_at, source)) continue;
				const float falloff = 1.0f - distance / 16.0f;
				illumination += asfloat(batches.Load(light_at + 16u)) * 2.0f * cosine * falloff * falloff;
			}
			lighting_done = true;
		}
		if (!reflection_done) {
			if (length(origin) > 1e-6f)
				reflected = rt_reflection(start, reflect(normalize(origin),
					dot(load3(receivers, receiver_at + 164u), load3(receivers, receiver_at + 164u)) > 0
						? load3(receivers, receiver_at + 164u) : normal), batch_at, source, hit_colour);
			reflection_done = true;
		}
		if (shadow_done && reflection_done && lighting_done) break;
	}
	cached_shadow = shadowed;
	cached_hit = reflected;
	cached_colour = hit_colour;
	cached_illumination = illumination;
	if (shadowed) {
		uint shaded = colour & 0xff000000u;
		[unroll] for (uint shift = 0; shift <= 16u; shift += 8u)
			shaded |= (((((colour >> shift) & 0xffu) * 128u) + 127u) / 255u) << shift;
		colour = shaded;
	}
	if (illumination > 0.0f) {
		const float amount = saturate(illumination);
		const uint r = min(255u, ((colour >> 16u) & 255u) + uint(amount * 100.0f + 0.5f));
		const uint g = min(255u, ((colour >> 8u) & 255u) + uint(amount * 82.0f + 0.5f));
		const uint b = min(255u, (colour & 255u) + uint(amount * 8.0f + 0.5f));
		colour = (colour & 0xff000000u) | (r << 16u) | (g << 8u) | b;
	}
	if (reflected) {
		const uint strength = (flags & 2u) ? 96u : 64u;
		uint mixed = colour & 0xff000000u;
		[unroll] for (uint shift = 0; shift <= 16u; shift += 8u)
			mixed |= (((((colour >> shift) & 0xffu) * (255u - strength)) +
				(((hit_colour >> shift) & 0xffu) * strength) + 127u) / 255u) << shift;
		colour = mixed;
	}
	return colour;
}

bool rt_same_owner(uint x, uint y, uint width, uint height, uint first_y, uint last_y)
{
	uint first = 0u;
	bool have_first = false;
	for (uint dy = 0; dy < 2u; dy++) for (uint dx = 0; dx < 2u; dx++) {
		const uint px = x + dx, py = y + dy;
		if (px >= width || py >= height || py < first_y || py > last_y) continue;
		const uint o = LD(owner, py * width + px);
		if (have_first && o != first) return false;
		first = o;
		have_first = true;
	}
	return have_first && first != 0u;
}
#endif

#ifdef K_RT_HALF
cbuffer k : register(b0, space2) { uint k_W; uint k_H; uint k_y0; uint k_y1; uint k_count; uint k_mode; };
[numthreads(8, 8, 1)]
void main(uint3 g : SV_DispatchThreadID)
{
	const uint half_w = (k_W + 1u) / 2u, half_h = (k_H + 1u) / 2u;
	if (g.x >= half_w || g.y >= half_h) return;
	const uint x = g.x * 2u, y = g.y * 2u;
	uint result = 0u;
	const uint sample_y = max(y, k_y0);
	if (sample_y < y + 2u && sample_y <= k_y1 && sample_y < k_H) {
		const uint o = LD(owner, sample_y * k_W + x);
		const uint index = o ? LD(indices, o - 1u) : 0xffffffffu;
		const uint flags = index != 0xffffffffu ? receivers.Load(index * 176u + 160u) : 0u;
		const bool sample_reflection = (flags & 6u) && (k_mode & 1u);
		const bool sample_shadow = (flags & 1u) && (k_mode & 2u);
		const bool sample_lighting = sample_shadow && batches.Load(receivers.Load(index * 176u + 156u) * 1308u + 24u) != 0u;
		if ((sample_reflection || sample_shadow || sample_lighting) && rt_same_owner(x, y, k_W, k_H, k_y0, k_y1)) {
			bool hit = false, shadowed = false;
			uint colour = 0u;
			float illumination = 0.0f;
			rt_colour(0u, o - 1u, float2(x, sample_y) + 0.5f, false, false,
				!sample_shadow, !sample_reflection, sample_lighting, false, shadowed, hit, colour, illumination);
			// Each effect has a validity bit and a result bit; the low 24 bits hold the hit colour.
			result = (sample_reflection ? 0x80000000u : 0u) | (hit ? 0x40000000u : 0u) |
				(sample_shadow ? 0x20000000u : 0u) | (shadowed ? 0x10000000u : 0u) |
				(sample_lighting ? 0x08000000u : 0u) | (colour & 0x00ffffffu);
			ST(indices, k_count + 2u * (g.y * half_w + g.x) + 1u, asuint(illumination));
		}
	}
	ST(indices, k_count + 2u * (g.y * half_w + g.x), result);
}
#endif

#ifdef K_RT_PIXELS
RWByteAddressBuffer res : register(u0, space1);
RWByteAddressBuffer kind : register(u1, space1);
cbuffer k : register(b0, space2) { uint k_W; uint k_y0; uint k_rows; uint k_half; uint k_count; };
[numthreads(8, 8, 1)]
void main(uint3 g : SV_DispatchThreadID)
{
	const uint words = (k_W + 3u) / 4u;
	if (g.x >= words || g.y >= k_rows) return;
	uint kw = 0u;
	[loop] for (uint i = 0; i < 4u; i++) {
		const uint x = g.x * 4u + i, y = g.y + k_y0;
		if (x >= k_W) break;
		const uint at = y * k_W + x, o = LD(owner, at), s = LD(shade, at);
		if (!o && s == 0xffffffffu) continue;
		uint c = 0u;
		if (o) {
			const uint cache_at = k_count + 2u * ((y / 2u) * ((k_W + 1u) / 2u) + x / 2u);
			const uint cached = k_half ? LD(indices, cache_at) : 0u;
			bool hit = (cached & 0x40000000u) != 0u;
			bool shadowed = (cached & 0x10000000u) != 0u;
			uint hit_colour = cached & 0x00ffffffu;
			float illumination = (cached & 0x08000000u) ? asfloat(LD(indices, cache_at + 1u)) : 0.0f;
			c = rt_colour(polys.Load<poly>((o - 1u) * sizeof(poly)).colour, o - 1u,
				float2(x, y) + 0.5f, (cached & 0x80000000u) != 0u, (cached & 0x20000000u) != 0u,
				false, false, true, (cached & 0x08000000u) != 0u, shadowed, hit, hit_colour, illumination);
		}
		uint kd = 1u;
		if (s != 0xffffffffu) {
			const uint h = (polys.Load<poly>(s * sizeof(poly)).colour >> 1) & 0x7f7f7fu;
			if (o) c = MOIRE_MARK | (((c >> 1) & 0x7f7f7fu) + h);
			else { c = h; kd = 2u; }
		}
		ST(res, g.y * k_W + x, c);
		kw |= kd << (8u * i);
	}
	ST(kind, g.y * words + g.x, kw);
}
#endif

#ifdef K_RT_TARGET
#ifdef MOTION_SOURCE
RWByteAddressBuffer motion_colour : register(u0, space1);
#else
[[vk::image_format("rgba8")]] RWTexture2D<unorm float4> target : register(u0, space1);
#endif
cbuffer k : register(b0, space2) { uint k_W; uint k_H; uint k_y0; uint k_y1; uint k_half; uint k_count; };
float3 rt_rgb(uint c) { return float3((c >> 16) & 255u, (c >> 8) & 255u, c & 255u) / 255.0f; }
[numthreads(8, 8, 1)]
void main(uint3 g : SV_DispatchThreadID)
{
	if (g.x >= k_W || g.y >= k_H) return;
	float4 out_colour = float4(0.0f, 0.0f, 0.0f, 1.0f);
	if (g.y >= k_y0 && g.y <= k_y1) {
		const uint at = g.y * k_W + g.x, o = LD(owner, at), s = LD(shade, at);
		uint c = 0u;
		if (o) {
			const uint cache_at = k_count + 2u * ((g.y / 2u) * ((k_W + 1u) / 2u) + g.x / 2u);
			const uint cached = k_half ? LD(indices, cache_at) : 0u;
			bool hit = (cached & 0x40000000u) != 0u;
			bool shadowed = (cached & 0x10000000u) != 0u;
			uint hit_colour = cached & 0x00ffffffu;
			float illumination = (cached & 0x08000000u) ? asfloat(LD(indices, cache_at + 1u)) : 0.0f;
			c = rt_colour(polys.Load<poly>((o - 1u) * sizeof(poly)).colour, o - 1u,
				float2(g.xy) + 0.5f, (cached & 0x80000000u) != 0u, (cached & 0x20000000u) != 0u,
				false, false, true, (cached & 0x08000000u) != 0u, shadowed, hit, hit_colour, illumination);
		}
		if (s == 0xffffffffu) {
			if (o) out_colour = float4(rt_rgb(c), 0.0f);
		} else {
			const uint h = (polys.Load<poly>(s * sizeof(poly)).colour >> 1) & 0x7f7f7fu;
			if (o) out_colour = float4(rt_rgb(((c >> 1) & 0x7f7f7fu) + h), 0.0f);
			else out_colour = float4(min(rt_rgb(h) * (255.0f / 127.0f), 1.0f), 128.0f / 255.0f);
		}
	}
#ifdef MOTION_SOURCE
	motion_colour.Store4((g.y * k_W + g.x) * 16u, asuint(out_colour));
#else
	target[g.xy] = out_colour;
#endif
}
#endif

// ---- above 1x: a polygon's row, as fill_quad_hd works it out (two spans at most) ----
#ifdef K_ROWS
ByteAddressBuffer polys : register(t0, space0);
ByteAddressBuffer jobpoly : register(t1, space0);
ByteAddressBuffer jobbase : register(t2, space0);
RWByteAddressBuffer spans : register(u0, space1);
cbuffer k : register(b0, space2) { uint k_total; uint k_jobs; uint k_first; uint k_pad0; };
[numthreads(64, 1, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
	const uint t = tid.x + tid.y * 65535u * 64u;
	if (t >= k_total) return;
	uint lo = 0, hi = k_jobs - 1;
	while (lo < hi) { const uint mid = (lo + hi + 1) >> 1; if (LD(jobbase, mid) <= t) lo = mid; else hi = mid - 1; }
	const uint idx = LD(jobpoly, lo);
	const poly q = polys.Load<poly>((idx) * sizeof(poly));
	const uint r = t - LD(jobbase, lo);
	const int y = q.y0 + int(r);
	const uint at = k_first + q.span0 + 2u * r;
	span none; none.poly = idx; none.y = y; none.xa = 1; none.xb = 0;
	spans.Store<span>((at) * sizeof(span), none);
	spans.Store<span>((at + 1) * sizeof(span), none);
	precise const float yc = float(y) + 0.5f;
	float xs[4];
	int n = 0;
	[unroll] for (int i = 0; i < 4; i++) {
		const int j = (i + 1) & 3;
		float ax = q.x[i], ay = q.y[i], bx = q.x[j], by = q.y[j];
		if (ay > by || (ay == by && ax > bx)) { float tt = ax; ax = bx; bx = tt; tt = ay; ay = by; by = tt; }
		if (ay == by) continue;
		precise const float dx = bx - ax, dy = by - ay;
		if (yc < ay || yc >= by) continue;
		precise const float num = (yc - ay) * dx;
		precise const float xc = ax + fdiv(num, dy);
		xs[n++] = xc;
	}
	if (n < 2) return;
	for (int a = 1; a < n; a++)
		for (int b = a; b > 0 && xs[b] < xs[b - 1]; b--) { const float tt = xs[b]; xs[b] = xs[b - 1]; xs[b - 1] = tt; }
	for (int k = 0; k + 1 < n; k += 2) {
		precise const float sa = xs[k] - 0.5f, sb = xs[k + 1] - 0.5f;
		span s;
		s.poly = idx; s.y = y;
		s.xa = max(q.cx0, ftoi(ceil(sa)));
		s.xb = min(q.cx1, ftoi(ceil(sb)) - 1);
		spans.Store<span>((at + uint(k >> 1)) * sizeof(span), s);
	}
}
#endif

// ---- each pixel's last solid polygon (its place + 1; 0 none) ----
#ifdef K_SOLID
ByteAddressBuffer polys : register(t0, space0);
ByteAddressBuffer spans : register(t1, space0);
RWByteAddressBuffer owner : register(u0, space1);
RWByteAddressBuffer depth : register(u1, space1);
cbuffer k : register(b0, space2) { uint k_total; uint k_W; uint k_pad0; uint k_pad1; };
[numthreads(64, 1, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
	const uint t = tid.x + tid.y * 65535u * 64u;
	if (t / L >= k_total) return;
	const int lane = int(t % L);
	const span s = spans.Load<span>((t / L) * sizeof(span));
	if (s.xa > s.xb) return;
	const uint f = polys.Load<poly>((s.poly) * sizeof(poly)).flags;
	if (f & SHADOW) return;
	const uint row = uint(s.y) * k_W;
	const uint v = s.poly + 1u;
	uint was;
	if (!(f & (CHECKER | LINE))) {   // (the polygons a model's shadow looks under: model1::s_owner's)
		for (int x = s.xa + lane; x <= s.xb; x += int(L)) { owner.InterlockedMax((row + uint(x)) * 4u, v, was); depth.InterlockedMax((row + uint(x)) * 4u, v, was); }
		return;
	}
	if (f & CHECKER) {
		for (int x2 = s.xa + ((s.xa ^ s.y) & 1) + 2 * lane; x2 <= s.xb; x2 += 2 * int(L)) owner.InterlockedMax((row + uint(x2)) * 4u, v, was);
	} else
		for (int x3 = s.xa + lane; x3 <= s.xb; x3 += int(L)) owner.InterlockedMax((row + uint(x3)) * 4u, v, was);
}
#endif

// ---- each pixel's first shadow after that (its place; ~0 none) ----
#ifdef K_SHADOW
ByteAddressBuffer polys : register(t0, space0);
ByteAddressBuffer spans : register(t1, space0);
ByteAddressBuffer owner : register(t2, space0);
ByteAddressBuffer depth : register(t3, space0);
RWByteAddressBuffer shade : register(u0, space1);
cbuffer k : register(b0, space2) { uint k_total; uint k_W; uint k_pad0; uint k_pad1; };
[numthreads(64, 1, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
	const uint t = tid.x + tid.y * 65535u * 64u;
	if (t / L >= k_total) return;
	const int lane = int(t % L);
	const span s = spans.Load<span>((t / L) * sizeof(span));
	if (s.xa > s.xb) return;
	const poly q = polys.Load<poly>((s.poly) * sizeof(poly));
	if (!(q.flags & SHADOW)) return;
	const bool mshadow = (q.flags & MODEL_SHADOW) != 0u;
	const uint at = uint(s.y) * k_W;
	uint was;
	for (int x = s.xa + lane; x <= s.xb; x += int(L)) {
		const uint o = LD(owner, at + uint(x));
		if (o > s.poly) continue;                 // a solid polygon (or line) drawn after it
		const uint d = mshadow ? LD(depth, at + uint(x)) : 0u;
		if (d) {                                  // a model's shadow: not over a model's polygon in its own list
			const poly u = polys.Load<poly>((d - 1u) * sizeof(poly));
			if (u.batch == q.batch && !(u.flags & SCENERY)) continue;
		}
		shade.InterlockedMin((at + uint(x)) * 4u, s.poly, was);
	}
}
#endif

// ---- the pixels: the solid colour, or a shadow's half over the picture beneath (for the CPU) ----
#ifdef K_PIXELS
ByteAddressBuffer polys : register(t0, space0);
ByteAddressBuffer owner : register(t1, space0);
ByteAddressBuffer shade : register(t2, space0);
RWByteAddressBuffer res : register(u0, space1);    // the region's rows (from y0), W apart
RWByteAddressBuffer kind : register(u1, space1);   // a byte a pixel, rows (W + 3) / 4 words apart
cbuffer k : register(b0, space2) { uint k_W; uint k_y0; uint k_rows; uint k_pad0; };
// four pixels a thread (a word of kinds)
[numthreads(8, 8, 1)]
void main(uint3 g : SV_DispatchThreadID)
{
	const uint words = (k_W + 3u) / 4u;
	if (g.x >= words || g.y >= k_rows) return;
	uint kw = 0u;
	[unroll] for (uint i = 0; i < 4u; i++) {
		const uint x = g.x * 4u + i;
		if (x >= k_W) break;
		const uint at = (g.y + k_y0) * k_W + x;
		const uint o = LD(owner, at), s = LD(shade, at);
		if (!o && s == 0xffffffffu) continue;
		uint c, kd;
		if (s == 0xffffffffu) { c = polys.Load<poly>((o - 1u) * sizeof(poly)).colour; kd = 1u; }
		else {
			const uint h = (polys.Load<poly>((s) * sizeof(poly)).colour >> 1) & 0x7f7f7fu;
			if (o) { const uint b = polys.Load<poly>((o - 1u) * sizeof(poly)).colour; c = MOIRE_MARK | (((b >> 1) & 0x7f7f7fu) + h); kd = 1u; }
			else { c = h; kd = 2u; }   // (over the picture beneath: the CPU's)
		}
		ST(res, g.y * k_W + x, c);
		kw |= kd << (8u * i);
	}
	ST(kind, g.y * words + g.x, kw);
}
#endif

// ---- the pixels straight into a texture of the host's renderer, on its own device ----
// (gpu3d::draw_target: nothing comes back to the CPU.) The whole picture, keyed for gpu_compose's
// blend (out = src * (1 - a) + beneath * a): a colour opaque (alpha 0), nothing clear (alpha 1). A
// shadow over the 2D beneath is half of it plus the shadow's half colour, the CPU's
// ((beneath >> 1) & 0x7f7f7f) + h: alpha 128/255 and the colour h * 255 / 127, within a level of
// it in the blend's rounding.
#ifdef K_TARGET
ByteAddressBuffer polys : register(t0, space0);
ByteAddressBuffer owner : register(t1, space0);
ByteAddressBuffer shade : register(t2, space0);
#ifdef MOTION_SOURCE
RWByteAddressBuffer motion_colour : register(u0, space1);
#else
[[vk::image_format("rgba8")]] RWTexture2D<unorm float4> target : register(u0, space1);
#endif
cbuffer k : register(b0, space2) { uint k_W; uint k_H; uint k_y0; uint k_y1; };
float3 rgb(uint c) { return float3((c >> 16) & 255u, (c >> 8) & 255u, c & 255u) / 255.0f; }
[numthreads(8, 8, 1)]
void main(uint3 g : SV_DispatchThreadID)
{
	if (g.x >= k_W || g.y >= k_H) return;
	float4 o = float4(0.0f, 0.0f, 0.0f, 1.0f);
	if (g.y >= k_y0 && g.y <= k_y1) {   // (only the region's owners and shadows are this picture's)
		const uint at = g.y * k_W + g.x;
		const uint ow = LD(owner, at), s = LD(shade, at);
		if (s == 0xffffffffu) {
			if (ow) o = float4(rgb(polys.Load<poly>((ow - 1u) * sizeof(poly)).colour), 0.0f);
		} else {
			const uint h = (polys.Load<poly>(s * sizeof(poly)).colour >> 1) & 0x7f7f7fu;
			if (ow) {
				const uint b = polys.Load<poly>((ow - 1u) * sizeof(poly)).colour;
				o = float4(rgb(((b >> 1) & 0x7f7f7fu) + h), 0.0f);
			} else
				o = float4(min(rgb(h) * (255.0f / 127.0f), 1.0f), 128.0f / 255.0f);
		}
	}
#ifdef MOTION_SOURCE
	motion_colour.Store4((g.y * k_W + g.x) * 16u, asuint(o));
#else
	target[g.xy] = o;
#endif
}
#endif

#ifdef K_MOTION_BLUR
ByteAddressBuffer colours : register(t0, space0);
ByteAddressBuffer owners : register(t1, space0);
ByteAddressBuffer motion : register(t2, space0);
[[vk::image_format("rgba8")]] RWTexture2D<unorm float4> target : register(u0, space1);
cbuffer k : register(b0, space2) {
	uint width; uint height; float strength; float radius; float2 focus;
};

bool motion_depth(uint index, float2 pixel, out float depth)
{
	depth = 0;
	if (!index) return false;
	const uint base = (index - 1u) * 52u;
	if (!motion.Load(base + 48u)) return false;
	[unroll] for (uint face = 0; face < 2; face++) {
		const uint a = 0, b = face + 1u, c = face + 2u;
		const float2 sa = asfloat(motion.Load2(base + a * 8u));
		const float2 sb = asfloat(motion.Load2(base + b * 8u));
		const float2 sc = asfloat(motion.Load2(base + c * 8u));
		const float2 ab = sb - sa, ac = sc - sa, ap = pixel - sa;
		const float area = ab.x * ac.y - ab.y * ac.x;
		if (abs(area) < 1e-8f) continue;
		const float v = (ap.x * ac.y - ap.y * ac.x) / area;
		const float w = (ab.x * ap.y - ab.y * ap.x) / area;
		const float u = 1.0f - v - w;
		if (min(u, min(v, w)) < -0.02f) continue;
		const float3 weights = float3(u, v, w) * float3(
			asfloat(motion.Load(base + 32u + a * 4u)),
			asfloat(motion.Load(base + 32u + b * 4u)),
			asfloat(motion.Load(base + 32u + c * 4u)));
		const float inverse_z = weights.x + weights.y + weights.z;
		if (inverse_z <= 0 || !isfinite(inverse_z)) return false;
		depth = 1.0f / inverse_z;
		return isfinite(depth);
	}
	return false;
}

bool motion_uncovered(int2 pixel)
{
	if (any(pixel < 0) || pixel.x >= int(width) || pixel.y >= int(height)) return false;
	return !LD(owners, uint(pixel.y) * width + uint(pixel.x));
}

float motion_edge(uint2 pixel)
{
	// Owner IDs are polygon-level, so detect coverage boundaries rather than polygon seams.
	[unroll] for (int y = -1; y <= 1; y++) {
		[unroll] for (int x = -1; x <= 1; x++) {
			if ((x || y) && motion_uncovered(int2(pixel) + int2(x, y))) return 1.0f;
		}
	}
	if (motion_uncovered(int2(pixel) + int2(-2, 0)) ||
		motion_uncovered(int2(pixel) + int2(2, 0)) ||
		motion_uncovered(int2(pixel) + int2(0, -2)) ||
		motion_uncovered(int2(pixel) + int2(0, 2))) return 0.35f;
	return 0;
}

[numthreads(8, 8, 1)]
void main(uint3 g : SV_DispatchThreadID)
{
	if (g.x >= width || g.y >= height) return;
	const uint at = g.y * width + g.x;
	const float4 original = asfloat(colours.Load4(at * 16u));
	const float2 pixel = float2(g.xy) + 0.5f;
	const uint owner = LD(owners, at);
	float depth;
	if (original.a != 0 || !motion_depth(owner, pixel, depth)) {
		target[g.xy] = original;
		return;
	}
	const float edge = motion_edge(g.xy);
	if (edge == 0) { target[g.xy] = original; return; }
	float2 velocity = (focus - pixel) * strength;
	const float distance = length(velocity);
	if (!isfinite(distance)) { target[g.xy] = original; return; }
	velocity *= min(1.0f, radius / max(distance, 1e-6f));
	// Apply after clamping so saturation cannot flatten the centre-to-edge gradient.
	velocity *= smoothstep(0.1f, 0.9f, length(2.0f * (pixel - focus) / float2(width, height)));
	velocity *= lerp(1.0f, 0.2f, smoothstep(64.0f, 512.0f, depth));
	velocity *= edge;
	if (length(velocity) < 0.5f) { target[g.xy] = original; return; }
	float4 sum = original;
	float count = 1;
	[unroll] for (uint sample = 1; sample <= 16; sample++) {
		const int2 p = int2(floor(pixel + velocity * (float(sample) / 16.0f)));
		if (any(p < 0) || p.x >= int(width) || p.y >= int(height)) break;
		const uint offset = uint(p.y) * width + uint(p.x);
		const float4 colour = asfloat(colours.Load4(offset * 16u));
		const uint owner = LD(owners, offset);
		// Uncovered taps reveal the unchanged sky through the composited 3D silhouette.
		if (!owner && colour.a == 1.0f) {
			sum.a += 1.0f; count++;
			continue;
		}
		float sample_depth;
		if (colour.a != 0 || !motion_depth(owner, float2(p) + 0.5f, sample_depth) ||
			sample_depth < 0.9f * depth) break;
		sum += colour; count++;
	}
	// The compositor expects straight RGB with inverse alpha, not premultiplied colour.
	target[g.xy] = float4(sum.rgb / (count - sum.a), sum.a / count);
}
#endif
