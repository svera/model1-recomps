// The 3D on the GPU, Metal (src/gpu/gpu3d.h). The rows' spans above 1x are model1::fill_quad_hd's
// (ours), worked out a thread a row; the pixels' rule is the rasterizer's (model1_video.cpp:
// draw_hline, draw_hline_moired and fill_quad_hd's model shadow).
#include "gpu3d.h"
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace {

const char *const kShaders = R"(
#include <metal_stdlib>
using namespace metal;
struct poly {
	float x[4], y[4];
	int cx0, cx1, cy0, cy1;
	int y0, rows;
	uint span0, colour, flags, batch;
};
struct span { uint poly; int y, xa, xb; };
constant uint SHADOW = 1, CHECKER = 2, MODEL_SHADOW = 4, SCENERY = 8, LINE = 32;
constant uint L = 8;   // the threads a span (each every L-th pixel of it: neighbours write neighbours)
constant uint KEY = 0xff000000u, SHADOW_KEY = 0xfd000000u, MOIRE_MARK = 0x01000000u;

// ---- above 1x: a polygon's row, as fill_quad_hd works it out (two spans at most) ----
kernel void k_rows(uint t [[thread_position_in_grid]], constant uint &total [[buffer(0)]],
	const device poly *polys [[buffer(1)]], const device uint *jobpoly [[buffer(2)]], const device uint *jobbase [[buffer(3)]],
	constant uint2 &jb [[buffer(4)]], device span *spans [[buffer(5)]])
{
	if (t >= total) return;
	uint lo = 0, hi = jb.x - 1;   // jb: the jobs, the rows' spans' first place
	while (lo < hi) { const uint mid = (lo + hi + 1) >> 1; if (jobbase[mid] <= t) lo = mid; else hi = mid - 1; }
	const uint idx = jobpoly[lo];
	const device poly &q = polys[idx];
	const uint r = t - jobbase[lo];
	const int y = q.y0 + int(r);
	device span *out = spans + jb.y + q.span0 + 2 * r;
	out[0] = span{ idx, y, 1, 0 };
	out[1] = span{ idx, y, 1, 0 };
	const float yc = float(y) + 0.5f;
	float xs[4];
	int n = 0;
	for (int i = 0; i < 4; i++) {
		const int j = (i + 1) & 3;
		float ax = q.x[i], ay = q.y[i], bx = q.x[j], by = q.y[j];
		if (ay > by || (ay == by && ax > bx)) { float tt = ax; ax = bx; bx = tt; tt = ay; ay = by; by = tt; }
		if (ay == by) continue;
		const float dx = bx - ax, dy = by - ay;
		if (yc < ay || yc >= by) continue;
		xs[n++] = ax + precise::divide((yc - ay) * dx, dy);
	}
	if (n < 2) return;
	for (int a = 1; a < n; a++)
		for (int b = a; b > 0 && xs[b] < xs[b - 1]; b--) { const float tt = xs[b]; xs[b] = xs[b - 1]; xs[b - 1] = tt; }
	for (int k = 0; k + 1 < n; k += 2) {
		const int xa = max(q.cx0, int(ceil(xs[k] - 0.5f)));
		const int xb = min(q.cx1, int(ceil(xs[k + 1] - 0.5f)) - 1);
		out[k >> 1] = span{ idx, y, xa, xb };
	}
}

// ---- each pixel's last solid polygon (its place + 1; 0 none) ----
kernel void k_solid(uint t [[thread_position_in_grid]], constant uint &total [[buffer(0)]],
	const device poly *polys [[buffer(1)]], const device span *spans [[buffer(5)]],
	device atomic_uint *owner [[buffer(6)]], constant uint &W [[buffer(7)]], device atomic_uint *depth [[buffer(10)]])
{
	if (t / L >= total) return;
	const int lane = int(t % L);
	const span s = spans[t / L];
	if (s.xa > s.xb) return;
	const uint f = polys[s.poly].flags;
	if (f & SHADOW) return;
	device atomic_uint *row = owner + uint(s.y) * W;
	const uint v = s.poly + 1;
	if (!(f & (CHECKER | LINE))) {   // (the polygons a model's shadow looks under: model1::s_owner's)
		device atomic_uint *drow = depth + uint(s.y) * W;
		for (int x = s.xa + lane; x <= s.xb; x += int(L)) { atomic_fetch_max_explicit(&row[x], v, memory_order_relaxed); atomic_fetch_max_explicit(&drow[x], v, memory_order_relaxed); }
		return;
	}
	if (f & CHECKER) {
		for (int x = s.xa + ((s.xa ^ s.y) & 1) + 2 * lane; x <= s.xb; x += 2 * int(L)) atomic_fetch_max_explicit(&row[x], v, memory_order_relaxed);
	} else
		for (int x = s.xa + lane; x <= s.xb; x += int(L)) atomic_fetch_max_explicit(&row[x], v, memory_order_relaxed);
}

// ---- each pixel's first shadow after that (its place; ~0 none) ----
kernel void k_shadow(uint t [[thread_position_in_grid]], constant uint &total [[buffer(0)]],
	const device poly *polys [[buffer(1)]], const device span *spans [[buffer(5)]],
	const device uint *owner [[buffer(6)]], constant uint &W [[buffer(7)]], device atomic_uint *shade [[buffer(8)]],
	const device uint *depth [[buffer(10)]])
{
	if (t / L >= total) return;
	const int lane = int(t % L);
	const span s = spans[t / L];
	if (s.xa > s.xb) return;
	const device poly &q = polys[s.poly];
	if (!(q.flags & SHADOW)) return;
	const bool mshadow = (q.flags & MODEL_SHADOW) != 0;
	const uint at = uint(s.y) * W;
	for (int x = s.xa + lane; x <= s.xb; x += int(L)) {
		const uint o = owner[at + uint(x)];
		if (o > s.poly) continue;                 // a solid polygon (or line) drawn after it
		const uint d = mshadow ? depth[at + uint(x)] : 0u;
		if (d) {                                  // a model's shadow: not over a model's polygon in its own list
			const device poly &u = polys[d - 1];
			if (u.batch == q.batch && !(u.flags & SCENERY)) continue;
		}
		atomic_fetch_min_explicit(&shade[at + uint(x)], s.poly, memory_order_relaxed);
	}
}

// ---- the pixels: the solid colour, or the picture beneath; a shadow's half over it ----
kernel void k_pixels(uint2 g [[thread_position_in_grid]], constant uint4 &k [[buffer(0)]],
	const device poly *polys [[buffer(1)]], const device uint *owner [[buffer(6)]], const device uint *shade [[buffer(8)]],
	device uint *px [[buffer(9)]])
{
	// k: W, the first row, rows
	if (g.x >= k.x || g.y >= k.z) return;
	const uint at = (g.y + k.y) * k.x + g.x;
	const uint o = owner[at], s = shade[at];
	if (!o && s == 0xffffffffu) return;
	uint c = o ? polys[o - 1].colour : px[at];
	if (s != 0xffffffffu) {
		const uint h = (polys[s].colour >> 1) & 0x7f7f7fu;
		c = (!o && c == KEY) ? (SHADOW_KEY | h) : (MOIRE_MARK | (((c >> 1) & 0x7f7f7fu) + h));
	}
	px[at] = c;
}
)";

const char *const kRaytraceShaders = R"(
#include <metal_stdlib>
using namespace metal;
struct poly {
	float x[4], y[4];
	int cx0, cx1, cy0, cy1;
	int y0, rows;
	uint span0, colour, flags, batch;
};
constant uint KEY = 0xff000000u, SHADOW_KEY = 0xfd000000u, MOIRE_MARK = 0x01000000u;
struct rt_face {
	packed_float3 points[3];
	packed_float2 screen, a, b;
	packed_float3 normal;
	float inverse_area;
};
struct rt_receiver { rt_face faces[2]; uint source, batch, flags; packed_float3 reflection_normal; float shadow_support_bias; };
struct rt_node { packed_float3 minimum, maximum; uint first, count, left, right; };
struct rt_triangle { packed_float3 a, b, c; uint source, colour; };
struct rt_local_light { packed_float3 position; uint source; float intensity; };
struct rt_batch { packed_float3 light; uint node_base, triangle_base, node_count, local_light_count; rt_local_light local_lights[64]; };

bool rt_box(float3 origin, float3 direction, float3 inverse, const device rt_node &n, float far_t, thread float &near_t)
{
	near_t = 0.0f;
	for (int axis = 0; axis < 3; axis++) {
		if (abs(direction[axis]) < 1e-8f) {
			if (origin[axis] < n.minimum[axis] || origin[axis] > n.maximum[axis]) return false;
		} else {
			const float a = (n.minimum[axis] - origin[axis]) * inverse[axis];
			const float b = (n.maximum[axis] - origin[axis]) * inverse[axis];
			near_t = max(near_t, min(a, b));
			far_t = min(far_t, max(a, b));
			if (near_t > far_t) return false;
		}
	}
	return far_t > 1e-4f;
}

bool rt_shadow_box(float3 origin, float3 inverse, bool3 parallel, const device rt_node &n, float far_t, thread float &near_t)
{
	const float3 lo = float3(n.minimum), hi = float3(n.maximum);
	if (any(parallel & ((origin < lo) | (origin > hi)))) return false;
	const float3 a = (lo - origin) * inverse, b = (hi - origin) * inverse;
	// Parallel axes inside the slab impose no distance limit.
	const float3 lower = select(min(a, b), float3(-3.402823466e+38f), parallel);
	const float3 upper = select(max(a, b), float3(3.402823466e+38f), parallel);
	near_t = max(0.0f, max(lower.x, max(lower.y, lower.z)));
	far_t = min(far_t, min(upper.x, min(upper.y, upper.z)));
	return near_t <= far_t && far_t > 1e-4f;
}

float rt_hit(float3 origin, float3 direction, const device rt_triangle &t)
{
	const float3 edge1 = float3(t.b) - float3(t.a), edge2 = float3(t.c) - float3(t.a);
	const float3 p = cross(direction, edge2);
	const float determinant = dot(edge1, p);
	if (!isfinite(determinant) || abs(determinant) < 1e-8f) return -1.0f;
	const float inverse = precise::divide(1.0f, determinant);
	const float3 from_a = origin - float3(t.a);
	const float u = dot(from_a, p) * inverse;
	if (u < 0.0f || u > 1.0f) return -1.0f;
	const float3 q = cross(from_a, edge1);
	const float v = dot(direction, q) * inverse;
	if (v < 0.0f || u + v > 1.0f) return -1.0f;
	const float distance = dot(edge2, q) * inverse;
	return distance > 1e-4f && isfinite(distance) ? distance : -1.0f;
}

bool rt_occluded(float3 origin, float3 direction, float max_distance, float support_distance, const device rt_batch &batch, uint source,
	const device rt_node *nodes, const device rt_triangle *triangles)
{
	if (!batch.node_count || !all(isfinite(origin))) return false;
	const bool3 parallel = abs(direction) < 1e-8f;
	const float3 inverse = select(precise::divide(float3(1.0f), direction), float3(0), parallel);
	uint pending[64], count = 1;
	float root_near;
	if (!rt_shadow_box(origin, inverse, parallel, nodes[batch.node_base], max_distance, root_near)) return false;
	pending[0] = 0;
	while (count) {
		const device rt_node &n = nodes[batch.node_base + pending[--count]];
		if (n.count) {
			for (uint i = 0; i < n.count; i++) {
				const device rt_triangle &t = triangles[batch.triangle_base + n.first + i];
				if (!(t.colour & 0x02000000u) && t.source != source) {
					const float distance = rt_hit(origin, direction, t);
					if (distance > 0 && distance < max_distance &&
						(!(t.colour & 0x04000000u) || distance > support_distance)) return true;
				}
			}
		} else if (count + 2 <= 64) {
			float left_near, right_near;
			const bool left_hit = rt_shadow_box(origin, inverse, parallel, nodes[batch.node_base + n.left], max_distance, left_near);
			const bool right_hit = rt_shadow_box(origin, inverse, parallel, nodes[batch.node_base + n.right], max_distance, right_near);
			if (left_hit && right_hit) {
				// Visit the nearer child first so an occluder can end the search early.
				const bool left_first = left_near < right_near;
				pending[count++] = left_first ? n.right : n.left;
				pending[count++] = left_first ? n.left : n.right;
			} else if (left_hit || right_hit) {
				pending[count++] = left_hit ? n.left : n.right;
			}
		}
	}
	return false;
}

bool rt_reflection(float3 origin, float3 direction, const device rt_batch &batch, uint source,
	const device rt_node *nodes, const device rt_triangle *triangles, thread uint &colour)
{
	if (!batch.node_count || !all(isfinite(origin)) || !all(isfinite(direction))) return false;
	const float3 inverse = precise::divide(float3(1.0f), direction);
	float closest = 3.402823466e+38f;
	bool found = false;
	uint closest_leaf = 0, closest_triangle = 0;
	uint pending[64], count = 1;
	float pending_near[64], root_near;
	if (!rt_box(origin, direction, inverse, nodes[batch.node_base], closest, root_near)) return false;
	pending[0] = 0;
	pending_near[0] = root_near;
	while (count) {
		--count;
		if (pending_near[count] > closest) continue;
		const device rt_node &n = nodes[batch.node_base + pending[count]];
		if (n.count) {
			for (uint i = 0; i < n.count; i++) {
				const device rt_triangle &t = triangles[batch.triangle_base + n.first + i];
				if (t.source == source) continue;
				const float distance = rt_hit(origin, direction, t);
				// Equal-distance hits retain the original right-first leaf order.
				if (distance > 0 && (distance < closest ||
					(distance == closest && (n.first > closest_leaf ||
					(n.first == closest_leaf && i < closest_triangle))))) {
					closest = distance;
					closest_leaf = n.first;
					closest_triangle = i;
					const bool underside = (t.colour & 0x01000000u) &&
						dot(cross(float3(t.b) - float3(t.a), float3(t.c) - float3(t.a)), direction) > 0;
					colour = underside ? 0x202020u : t.colour & 0x00ffffffu;
					found = true;
				}
			}
		} else if (count + 2 <= 64) {
			float left_near, right_near;
			const bool left_hit = rt_box(origin, direction, inverse, nodes[batch.node_base + n.left], closest, left_near);
			const bool right_hit = rt_box(origin, direction, inverse, nodes[batch.node_base + n.right], closest, right_near);
			if (left_hit && right_hit) {
				const bool left_first = left_near < right_near;
				pending[count] = left_first ? n.right : n.left;
				pending_near[count++] = left_first ? right_near : left_near;
				pending[count] = left_first ? n.left : n.right;
				pending_near[count++] = left_first ? left_near : right_near;
			} else if (left_hit || right_hit) {
				pending[count] = left_hit ? n.left : n.right;
				pending_near[count++] = left_hit ? left_near : right_near;
			}
		}
	}
	return found;
}

uint rt_colour(uint colour, float2 pixel, const device rt_receiver &receiver, const device rt_batch *batches,
	const device rt_node *nodes, const device rt_triangle *triangles,
	bool reuse_reflection, bool reuse_shadow, bool no_shadow, bool no_reflection, bool sample_lighting, bool reuse_lighting,
	thread bool &cached_shadow, thread bool &cached_hit, thread uint &cached_colour, thread float &cached_illumination)
{
	const device rt_batch &batch = batches[receiver.batch];
	bool shadow_done = !(receiver.flags & 1u) || no_shadow || reuse_shadow;
	bool reflection_done = !(receiver.flags & 6u) || no_reflection || reuse_reflection;
	bool lighting_done = !sample_lighting || reuse_lighting || !batch.local_light_count;
	float illumination = reuse_lighting ? cached_illumination : 0;
	bool shadowed = reuse_shadow && cached_shadow, reflected = reuse_reflection && cached_hit;
	uint hit_colour = reuse_reflection ? cached_colour : 0;
	for (int i = 0; i < 2; i++) {
		if (shadow_done && reflection_done && lighting_done) break;
		const device rt_face &f = receiver.faces[i];
		if (!f.inverse_area) continue;
		const float2 p = pixel - float2(f.screen), a = float2(f.a), b = float2(f.b);
		const float u = (p.x * b.y - p.y * b.x) * f.inverse_area;
		const float v = (a.x * p.y - a.y * p.x) * f.inverse_area;
		if (u < -0.01f || v < -0.01f || u + v > 1.01f) continue;
		const float w0 = precise::divide(1 - u - v, f.points[0].z);
		const float w1 = precise::divide(u, f.points[1].z);
		const float w2 = precise::divide(v, f.points[2].z);
		const float total = w0 + w1 + w2;
		if (!isfinite(total) || total <= 0) continue;
		const float3 origin = (float3(f.points[0]) * w0 + float3(f.points[1]) * w1 + float3(f.points[2]) * w2) / total;
		const float bias = max(0.002f, length(origin) * 1e-4f);
		const float3 normal = float3(f.normal), start = origin + normal * bias;
		if (!shadow_done && dot(normal, float3(batch.light)) > 1e-4f) {
			shadowed = rt_occluded(start, float3(batch.light), 3.402823466e+38f,
				receiver.shadow_support_bias / dot(normal, float3(batch.light)), batch, receiver.source, nodes, triangles);
			shadow_done = true;
		}
		if (!lighting_done) {
			for (uint j = 0; j < min(batch.local_light_count, 64u); j++) {
				const device rt_local_light &light = batch.local_lights[j];
				if (light.source == receiver.source) continue;
				const float3 delta = float3(light.position) - start;
				const float distance = length(delta);
				if (!(distance > 1e-4f && distance < 16.0f)) continue;
				const float3 direction = delta / distance;
				const float cosine = dot(normal, direction);
				if (cosine <= 0 || rt_occluded(start, direction, distance, receiver.shadow_support_bias / cosine,
					batch, receiver.source, nodes, triangles)) continue;
				const float falloff = 1.0f - distance / 16.0f;
				illumination += light.intensity * 2.0f * cosine * falloff * falloff;
			}
			lighting_done = true;
		}
		if (!reflection_done) {
			if (length(origin) > 1e-6f)
				reflected = rt_reflection(start, reflect(normalize(origin),
					dot(float3(receiver.reflection_normal), float3(receiver.reflection_normal)) > 0
						? float3(receiver.reflection_normal) : normal), batch, receiver.source, nodes, triangles, hit_colour);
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
		for (uint shift = 0; shift <= 16; shift += 8)
			shaded |= (((((colour >> shift) & 0xffu) * 128u) + 127u) / 255u) << shift;
		colour = shaded;
	}
	if (illumination > 0) {
		const float amount = clamp(illumination, 0.0f, 1.0f);
		const uint r = min(255u, ((colour >> 16) & 255u) + uint(amount * 100.0f + 0.5f));
		const uint g = min(255u, ((colour >> 8) & 255u) + uint(amount * 82.0f + 0.5f));
		const uint b = min(255u, (colour & 255u) + uint(amount * 8.0f + 0.5f));
		colour = (colour & 0xff000000u) | (r << 16) | (g << 8) | b;
	}
	if (reflected) {
		const uint strength = (receiver.flags & 2u) ? 96u : 64u;
		uint mixed = colour & 0xff000000u;
		for (uint shift = 0; shift <= 16; shift += 8)
			mixed |= (((((colour >> shift) & 0xffu) * (255u - strength)) +
				(((hit_colour >> shift) & 0xffu) * strength) + 127u) / 255u) << shift;
		colour = mixed;
	}
	return colour;
}

kernel void k_rt_half(uint2 g [[thread_position_in_grid]], constant uint4 &k [[buffer(0)]],
	const device uint *indices [[buffer(2)]], const device rt_receiver *receivers [[buffer(3)]],
	const device rt_batch *batches [[buffer(4)]], const device rt_node *nodes [[buffer(5)]],
	const device uint *owner [[buffer(6)]], const device rt_triangle *triangles [[buffer(7)]],
	device uint *cache [[buffer(10)]])
{
	const uint half_w = (k.x + 1) / 2, end_y = k.y + k.z;
	if (g.x >= half_w || g.y >= (end_y + 1) / 2) return;
	const uint x = g.x * 2u, y = g.y * 2u;
	uint result = 0;
	const uint sample_y = max(y, k.y);
	if (sample_y < y + 2u && sample_y < end_y) {
		const uint first = owner[sample_y * k.x + x];
		const uint index = first ? indices[first - 1] : 0xffffffffu;
		const uint flags = index != 0xffffffffu ? receivers[index].flags : 0u;
		const bool sample_reflection = (flags & 6u) && (k.w & 1u);
		const bool sample_shadow = (flags & 1u) && (k.w & 2u);
		const bool sample_lighting = sample_shadow && batches[receivers[index].batch].local_light_count;
		bool same = true;
		if (sample_reflection || sample_shadow) {
			for (uint dy = 0; dy < 2u; dy++) for (uint dx = 0; dx < 2u; dx++) {
				const uint px = x + dx, py = y + dy;
				if (px >= k.x || py < k.y || py >= end_y) continue;
				if (owner[py * k.x + px] != first) same = false;
			}
		} else {
			same = false;
		}
		if (same) {
			bool hit = false, shadowed = false;
			uint colour = 0;
			float illumination = 0;
			rt_colour(0, float2(x, sample_y) + 0.5f, receivers[index], batches, nodes, triangles,
				false, false, !sample_shadow, !sample_reflection, sample_lighting, false, shadowed, hit, colour, illumination);
			result = (sample_reflection ? 0x80000000u : 0u) | (hit ? 0x40000000u : 0u) |
				(sample_shadow ? 0x20000000u : 0u) | (shadowed ? 0x10000000u : 0u) |
				(sample_lighting ? 0x08000000u : 0u) | (colour & 0x00ffffffu);
			cache[2u * (g.y * half_w + g.x) + 1u] = as_type<uint>(illumination);
		}
	}
	cache[2u * (g.y * half_w + g.x)] = result;
}

kernel void k_rt_pixels(uint2 g [[thread_position_in_grid]], constant uint4 &k [[buffer(0)]],
	const device poly *polys [[buffer(1)]], const device uint *indices [[buffer(2)]],
	const device rt_receiver *receivers [[buffer(3)]], const device rt_batch *batches [[buffer(4)]],
	const device rt_node *nodes [[buffer(5)]], const device uint *owner [[buffer(6)]],
	const device rt_triangle *triangles [[buffer(7)]], const device uint *shade [[buffer(8)]],
	device uint *px [[buffer(9)]], const device uint *cache [[buffer(10)]])
{
	if (g.x >= k.x || g.y >= k.z) return;
	const uint y = g.y + k.y, at = y * k.x + g.x;
	const uint o = owner[at], s = shade[at];
	if (!o && s == 0xffffffffu) return;
	uint c = o ? polys[o - 1].colour : px[at];
	if (o && indices[o - 1] != 0xffffffffu) {
		const uint cache_at = 2u * ((y / 2) * ((k.x + 1) / 2) + g.x / 2);
		const uint cached = k.w ? cache[cache_at] : 0;
		bool hit = (cached & 0x40000000u) != 0;
		bool shadowed = (cached & 0x10000000u) != 0;
		uint colour = cached & 0x00ffffffu;
		float illumination = (cached & 0x08000000u) ? as_type<float>(cache[cache_at + 1u]) : 0;
		c = rt_colour(c, float2(g.x, y) + 0.5f, receivers[indices[o - 1]], batches, nodes, triangles,
			(cached & 0x80000000u) != 0, (cached & 0x20000000u) != 0, false, false, true,
			(cached & 0x08000000u) != 0, shadowed, hit, colour, illumination);
	}
	if (s != 0xffffffffu) {
		const uint h = (polys[s].colour >> 1) & 0x7f7f7fu;
		c = (!o && c == KEY) ? (SHADOW_KEY | h) : (MOIRE_MARK | (((c >> 1) & 0x7f7f7fu) + h));
	}
	px[at] = c;
}
)";

struct mpoly { float x[4], y[4]; int32_t cx0, cx1, cy0, cy1, y0, rows; uint32_t span0, colour, flags, batch; };
static_assert(sizeof(mpoly) == sizeof(gpu3d_poly), "gpu3d_poly is the shader's poly");
static_assert(sizeof(gpu3d_rt_face) == 76 && sizeof(gpu3d_rt_receiver) == 180 &&
	sizeof(gpu3d_rt_node) == 40 && sizeof(gpu3d_rt_triangle) == 44 && sizeof(gpu3d_rt_batch) == 1308);

class gpu3d_metal final : public gpu3d
{
public:
	explicit gpu3d_metal(id<MTLDevice> dev) : m_dev(dev) {}
	bool init()
	{
		const auto t0 = std::chrono::steady_clock::now();
		NSError *err = nil;
		MTLCompileOptions *co = [MTLCompileOptions new];
		// no fast math: the CPU's float arithmetic as it is
		if (@available(macOS 15.0, *)) co.mathMode = MTLMathModeSafe;
		else {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
			co.fastMathEnabled = NO;
#pragma clang diagnostic pop
		}
		std::string src = kShaders;
		if (getenv("GPU3D_COLD")) src += "// " + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "\n";   // (tests: not from Metal's cache)
		id<MTLLibrary> lib = [m_dev newLibraryWithSource:[NSString stringWithUTF8String:src.c_str()] options:co error:&err];
		if (!lib) { fprintf(stderr, "gpu3d metal: shaders: %s\n", err ? err.localizedDescription.UTF8String : "?"); return false; }
		auto kernel = [&](id<MTLLibrary> library, NSString *name) -> id<MTLComputePipelineState> {
			id<MTLFunction> f = [library newFunctionWithName:name];
			id<MTLComputePipelineState> p = f ? [m_dev newComputePipelineStateWithFunction:f error:&err] : nil;
			if (!p) fprintf(stderr, "gpu3d metal: %s: %s\n", name.UTF8String, err ? err.localizedDescription.UTF8String : "?");
			return p;
		};
		m_k_rows = kernel(lib, @"k_rows"); m_k_solid = kernel(lib, @"k_solid");
		m_k_shadow = kernel(lib, @"k_shadow"); m_k_pixels = kernel(lib, @"k_pixels");
		if (!m_k_rows || !m_k_solid || !m_k_shadow || !m_k_pixels) return false;
		m_compile_options = co;
		m_queue = [m_dev newCommandQueue];
		fprintf(stderr, "gpu3d metal: %s, its shaders ready in %.0f ms\n", m_dev.name.UTF8String,
				std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
		return m_queue != nil;
	}
	const char *name() const override { return "metal"; }
	bool supports_raytrace_shadows() const override { return m_k_rt_pixels != nil; }
	bool prepare_raytrace_shadows() override
	{
		if (!m_rt_prepared) {
			m_rt_prepared = true;
			@autoreleasepool {
				NSError *err = nil;
				id<MTLLibrary> lib = [m_dev newLibraryWithSource:[NSString stringWithUTF8String:kRaytraceShaders] options:m_compile_options error:&err];
				if (lib) {
					id<MTLFunction> f = [lib newFunctionWithName:@"k_rt_pixels"];
					if (f) m_k_rt_pixels = [m_dev newComputePipelineStateWithFunction:f error:&err];
					f = [lib newFunctionWithName:@"k_rt_half"];
					if (f) m_k_rt_half = [m_dev newComputePipelineStateWithFunction:f error:&err];
				}
				if (!m_k_rt_pixels || !m_k_rt_half) fprintf(stderr, "gpu3d metal: ray-tracing shader: %s\n", err ? err.localizedDescription.UTF8String : "?");
			}
		}
		return supports_raytrace_shadows();
	}

	bool draw(const gpu3d_poly *polys, size_t count, const gpu3d_span *spans, size_t nspans, size_t rowspans,
		uint32_t *px, size_t bytes, int w, int h, int y0, int y1, double *gpu_ms) override
	{
		return draw_impl(polys, count, spans, nspans, rowspans, px, bytes, w, h, y0, y1, nullptr, gpu_ms);
	}
	bool draw_raytrace(const gpu3d_poly *polys, size_t count, const gpu3d_span *spans, size_t nspans, size_t rowspans,
		uint32_t *px, size_t bytes, int w, int h, int y0, int y1, const gpu3d_raytrace &rt, double *gpu_ms) override
	{
		return draw_impl(polys, count, spans, nspans, rowspans, px, bytes, w, h, y0, y1, &rt, gpu_ms);
	}

private:
	bool draw_impl(const gpu3d_poly *polys, size_t count, const gpu3d_span *spans, size_t nspans, size_t rowspans,
		uint32_t *px, size_t bytes, int w, int h, int y0, int y1, const gpu3d_raytrace *rt, double *gpu_ms)
	{
		@autoreleasepool {
		if (gpu_ms) *gpu_ms = 0;
		y0 = std::max(y0, 0); y1 = std::min(y1, h - 1);
		if (!count || y1 < y0) return true;
		if (w <= 0 || h <= 0 || (uintptr_t(px) & 16383) || (bytes & 16383) || bytes < size_t(w) * h * 4) return false;
		// the picture's own pages, as a buffer (made again when they move)
		if (px != m_px || bytes != m_px_bytes) {
			m_pxbuf = [m_dev newBufferWithBytesNoCopy:px length:bytes options:MTLResourceStorageModeShared deallocator:nil];
			if (!m_pxbuf) return false;
			m_px = px; m_px_bytes = bytes;
		}
		const size_t npx = size_t(w) * h;
		if (!m_owner || m_owner.length < npx * 4) {
			m_owner = [m_dev newBufferWithLength:npx * 4 options:MTLResourceStorageModePrivate];
			m_shade = [m_dev newBufferWithLength:npx * 4 options:MTLResourceStorageModePrivate];
			m_depth = [m_dev newBufferWithLength:npx * 4 options:MTLResourceStorageModePrivate];
			if (!m_owner || !m_shade || !m_depth) { m_owner = m_shade = m_depth = nil; return false; }
		}
		// the rows worked out here: a job a polygon, its rows' first place among them all
		m_jobpoly.clear(); m_jobbase.clear();
		uint32_t rows = 0;
		bool any_shadow = false;
		for (size_t i = 0; i < count; i++) {
			any_shadow = any_shadow || (polys[i].flags & G3_SHADOW);
			if (!(polys[i].flags & G3_ROWS) || polys[i].rows <= 0) continue;
			m_jobpoly.push_back(uint32_t(i));
			m_jobbase.push_back(rows);
			rows += uint32_t(polys[i].rows);
		}
		auto put = [&](id<MTLBuffer> __strong &b, const void *src, size_t n) {
			const size_t allocated = std::max<size_t>(n, 16);
			if (!b || b.length < allocated) b = [m_dev newBufferWithLength:allocated * 3 / 2 options:MTLResourceStorageModeShared];
			if (!b) return false;
			if (src && n) memcpy(b.contents, src, n);
			return true;
		};
		if (!put(m_pbuf, polys, count * sizeof(gpu3d_poly)) || !put(m_sbuf, nullptr, (nspans + rowspans) * sizeof(gpu3d_span))
			|| !put(m_jp, m_jobpoly.data(), m_jobpoly.size() * 4) || !put(m_jb, m_jobbase.data(), m_jobbase.size() * 4)) return false;
		const bool tracing = rt && rt->receiver_count;
		const uint32_t half_mode = tracing ? (rt->reflections_half ? 1u : 0u) | (rt->shadows_half ? 2u : 0u) : 0u;
		if (half_mode && !m_k_rt_half) return false;
		if (tracing && (!put(m_rt_indices, rt->receiver_indices, count * sizeof(uint32_t)) ||
			!put(m_rt_receivers, rt->receivers, rt->receiver_count * sizeof(gpu3d_rt_receiver)) ||
			!put(m_rt_batches, rt->batches, rt->batch_count * sizeof(gpu3d_rt_batch)) ||
			!put(m_rt_nodes, rt->nodes, rt->node_count * sizeof(gpu3d_rt_node)) ||
			!put(m_rt_triangles, rt->triangles, rt->triangle_count * sizeof(gpu3d_rt_triangle)) ||
			!put(m_rt_cache, nullptr, half_mode ? size_t((w + 1) / 2) * ((h + 1) / 2) * 8 : 16))) return false;
		if (spans) memcpy(m_sbuf.contents, spans, nspans * sizeof(gpu3d_span));
		const auto t0 = std::chrono::steady_clock::now();
		id<MTLCommandBuffer> cb = [m_queue commandBuffer];
		const uint32_t W = uint32_t(w), ns = uint32_t(nspans + rowspans), jb[2] = { uint32_t(m_jobpoly.size()), uint32_t(nspans) };
		const size_t off = size_t(y0) * w * 4, len = size_t(y1 - y0 + 1) * w * 4;
		for (int rep = 0; rep < std::max(1, test_repeat); rep++) {
			id<MTLBlitCommandEncoder> bl = [cb blitCommandEncoder];
			[bl fillBuffer:m_owner range:NSMakeRange(off, len) value:0];
			[bl fillBuffer:m_depth range:NSMakeRange(off, len) value:0];
			if (any_shadow) [bl fillBuffer:m_shade range:NSMakeRange(off, len) value:0xff];
			[bl endEncoding];
			id<MTLComputeCommandEncoder> ce = [cb computeCommandEncoder];
			[ce setBuffer:m_pbuf offset:0 atIndex:1];
			[ce setBuffer:m_sbuf offset:0 atIndex:5];
			[ce setBuffer:m_owner offset:0 atIndex:6];
			[ce setBytes:&W length:4 atIndex:7];
			[ce setBuffer:m_shade offset:0 atIndex:8];
			[ce setBuffer:m_pxbuf offset:0 atIndex:9];
			[ce setBuffer:m_depth offset:0 atIndex:10];
			if (rows) {
				[ce setComputePipelineState:m_k_rows];
				[ce setBytes:&rows length:4 atIndex:0];
				[ce setBuffer:m_jp offset:0 atIndex:2];
				[ce setBuffer:m_jb offset:0 atIndex:3];
				[ce setBytes:jb length:8 atIndex:4];
				dispatch1(ce, m_k_rows, rows);
				[ce memoryBarrierWithScope:MTLBarrierScopeBuffers];
			}
			[ce setComputePipelineState:m_k_solid];
			[ce setBytes:&ns length:4 atIndex:0];
			dispatch1(ce, m_k_solid, ns * 8);
			[ce memoryBarrierWithScope:MTLBarrierScopeBuffers];
			if (any_shadow) {
				[ce setComputePipelineState:m_k_shadow];
				dispatch1(ce, m_k_shadow, ns * 8);   // 8 threads per span (L)
				[ce memoryBarrierWithScope:MTLBarrierScopeBuffers];
			}
			if (rep + 1 == std::max(1, test_repeat)) {   // (a slow GPU's repeats leave the picture alone)
				if (!any_shadow) {
					[ce endEncoding];
					bl = [cb blitCommandEncoder];
					[bl fillBuffer:m_shade range:NSMakeRange(off, len) value:0xff];
					[bl endEncoding];
					ce = [cb computeCommandEncoder];
					[ce setBuffer:m_pbuf offset:0 atIndex:1];
					[ce setBuffer:m_owner offset:0 atIndex:6];
					[ce setBuffer:m_shade offset:0 atIndex:8];
					[ce setBuffer:m_pxbuf offset:0 atIndex:9];
				}
				const uint32_t k[4] = { W, uint32_t(y0), uint32_t(y1 - y0 + 1),
					half_mode };
				id<MTLComputePipelineState> pixels = tracing ? m_k_rt_pixels : m_k_pixels;
				if (tracing) {
					[ce setBuffer:m_rt_indices offset:0 atIndex:2];
					[ce setBuffer:m_rt_receivers offset:0 atIndex:3];
					[ce setBuffer:m_rt_batches offset:0 atIndex:4];
					[ce setBuffer:m_rt_nodes offset:0 atIndex:5];
					[ce setBuffer:m_rt_triangles offset:0 atIndex:7];
					[ce setBuffer:m_rt_cache offset:0 atIndex:10];
				}
				[ce setBytes:k length:sizeof k atIndex:0];
				if (k[3]) {
					[ce setComputePipelineState:m_k_rt_half];
					const NSUInteger tw = m_k_rt_half.threadExecutionWidth;
					const NSUInteger th = std::max<NSUInteger>(1, m_k_rt_half.maxTotalThreadsPerThreadgroup / tw);
					[ce dispatchThreadgroups:MTLSizeMake(((W + 1) / 2 + tw - 1) / tw,
						((uint32_t(y1) + 2) / 2 + th - 1) / th, 1) threadsPerThreadgroup:MTLSizeMake(tw, th, 1)];
					[ce memoryBarrierWithScope:MTLBarrierScopeBuffers];
				}
				[ce setComputePipelineState:pixels];
				const NSUInteger tw = pixels.threadExecutionWidth, th = std::max<NSUInteger>(1, pixels.maxTotalThreadsPerThreadgroup / tw);
				[ce dispatchThreadgroups:MTLSizeMake((W + tw - 1) / tw, (k[2] + th - 1) / th, 1) threadsPerThreadgroup:MTLSizeMake(tw, th, 1)];
			}
			[ce endEncoding];
		}
		[cb commit];
		[cb waitUntilCompleted];
		if (cb.status != MTLCommandBufferStatusCompleted) {
			fprintf(stderr, "gpu3d metal: a picture failed (%s)\n", cb.error ? cb.error.localizedDescription.UTF8String : "?");
			return false;
		}
		(void)t0;
		if (gpu_ms) *gpu_ms = (cb.GPUEndTime - cb.GPUStartTime) * 1000.0;
		return true;
		}
	}

private:
	static void dispatch1(id<MTLComputeCommandEncoder> ce, id<MTLComputePipelineState> p, uint32_t n)
	{
		if (!n) return;
		const NSUInteger tg = std::min<NSUInteger>(64, p.maxTotalThreadsPerThreadgroup);
		[ce dispatchThreadgroups:MTLSizeMake((n + tg - 1) / tg, 1, 1) threadsPerThreadgroup:MTLSizeMake(tg, 1, 1)];
	}

	id<MTLDevice> m_dev;
	id<MTLCommandQueue> m_queue = nil;
	id<MTLComputePipelineState> m_k_rows = nil, m_k_solid = nil, m_k_shadow = nil, m_k_pixels = nil;
	id<MTLComputePipelineState> m_k_rt_pixels = nil, m_k_rt_half = nil;
	MTLCompileOptions *m_compile_options = nil;
	bool m_rt_prepared = false;
	id<MTLBuffer> m_pxbuf = nil, m_owner = nil, m_shade = nil, m_depth = nil, m_pbuf = nil, m_sbuf = nil, m_jp = nil, m_jb = nil;
	id<MTLBuffer> m_rt_indices = nil, m_rt_receivers = nil, m_rt_batches = nil, m_rt_nodes = nil, m_rt_triangles = nil, m_rt_cache = nil;
	void *m_px = nullptr;
	size_t m_px_bytes = 0;
	std::vector<uint32_t> m_jobpoly, m_jobbase;
};

}

std::unique_ptr<gpu3d> gpu3d_create_metal(void *mtl_device)
{
	@autoreleasepool {
	id<MTLDevice> dev = mtl_device ? (__bridge id<MTLDevice>)mtl_device : MTLCreateSystemDefaultDevice();
	if (!dev) return nullptr;
	auto g = std::make_unique<gpu3d_metal>(dev);
	if (!g->init()) return nullptr;
	return g;
	}
}

// The start's head start: the system's device's backend made (its shaders compiled from source the
// first time a build runs, cached by Metal after) on another thread while the game boots, taken by
// gpu3d_create_metal_layer if the host's renderer draws on that device.
namespace {
std::mutex g_pre_mutex;
std::condition_variable g_pre_cv;
bool g_pre_started = false, g_pre_done = false;
std::unique_ptr<gpu3d> g_pre;
id<MTLDevice> g_pre_dev = nil;
}

void gpu3d_metal_prewarm()
{
	{
		std::lock_guard<std::mutex> l(g_pre_mutex);
		if (g_pre_started) return;
		g_pre_started = true;
	}
	std::thread([] {
		@autoreleasepool {
		id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
		std::unique_ptr<gpu3d> g = dev ? gpu3d_create_metal((__bridge void *)dev) : nullptr;
		std::lock_guard<std::mutex> l(g_pre_mutex);
		g_pre = std::move(g);
		g_pre_dev = dev;
		g_pre_done = true;
		g_pre_cv.notify_all();
		}
	}).detach();
}

std::unique_ptr<gpu3d> gpu3d_create_metal_layer(void *ca_metal_layer)
{
	@autoreleasepool {
	CAMetalLayer *layer = (__bridge CAMetalLayer *)ca_metal_layer;
	id<MTLDevice> dev = layer ? layer.device : nil;
	if (!dev) return nullptr;
	{
		std::unique_lock<std::mutex> l(g_pre_mutex);
		if (g_pre_started) {
			g_pre_cv.wait(l, [] { return g_pre_done; });
			if (g_pre && g_pre_dev == dev) return std::move(g_pre);
			g_pre.reset();
		}
	}
	return gpu3d_create_metal((__bridge void *)dev);
	}
}
