#include "model1.h"
#include "model1_raytrace.h"
#include "android_frame_trace.h"
#include <set>
#include <mutex>
#include <queue>
#include "parallel.h"
#include <array>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <cstring>
// license:BSD-3-Clause
// copyright-holders:Olivier Galibert




#include <glm/geometric.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/mat3x3.hpp>
#include <glm/matrix.hpp>
#include <glm/vec2.hpp>

#define LOG_TGP (1U << 1)

#define VERBOSE (0)


// Model 1 geometrizer TGP and rasterizer simulation
enum { FRAC_SHIFT = 16 };
enum { MOIRE = 0x01000000 };
constexpr uint32_t MOIRE_MARK = 0x01000000;   // in a drawn pixel's unused top byte: already shaded
constexpr int GEOMETRY_QUADS = 1000000;
constexpr int GEOMETRY_POINTS = GEOMETRY_QUADS * 2;
thread_local int model1::s_cur_quad = 0;
thread_local bool model1::s_cur_mshadow = false;

bool model1::sync_replay_render_settings(const model1 &source)
{
	const bool gameplay_changed = m_gameplay.sync_render_settings && m_gameplay.sync_render_settings(source);
	const bool changed = gameplay_changed || m_rt_shadows_setting != source.m_rt_shadows_setting ||
		m_rt_reflections_setting != source.m_rt_reflections_setting ||
		m_rt_shadows_half != source.m_rt_shadows_half ||
		m_rt_reflections_half != source.m_rt_reflections_half ||
		m_sky_smooth != source.m_sky_smooth ||
		m_gpu3d != source.m_gpu3d || m_gpu3d_on != source.m_gpu3d_on;
	if (m_sky_smooth != source.m_sky_smooth) set_sky_filter(source.m_sky_smooth);
	m_rt_shadows_setting = source.m_rt_shadows_setting;
	m_rt_reflections_setting = source.m_rt_reflections_setting;
	m_rt_shadows_half = source.m_rt_shadows_half;
	m_rt_reflections_half = source.m_rt_reflections_half;
	m_gpu3d = source.m_gpu3d;
	m_gpu3d_on = source.m_gpu3d_on;
	m_gpu3d_chosen = source.m_gpu3d_chosen;
	m_g3_target = false;
	return changed;
}

bool model1::rt_shadows_enabled() const
{
	static const bool enabled = [] {
		const char *value = std::getenv("M1_RT_SHADOWS");
		return value && !std::strcmp(value, "1");
	}();
	return m_rt_shadows_setting.value_or(enabled) && m_video->raytrace;
}

void model1::set_motion_blur(int strength, bool eligible, float speed_kmh, uint32_t view)
{
	const bool active = strength > 0 && eligible && m_video->motion_world && m_gpu3d && m_gpu3d_on &&
		m_g3_target && m_gpu3d->supports_motion_blur();
	if (!active || !m_motion_enabled || strength != motion_blur_strength || view != m_motion_view)
		m_motion_history.reset();
	motion_blur_strength = strength;
	m_motion_speed = speed_kmh;
	m_motion_enabled = active;
	m_motion_view = view;
	if (!strength) motion_blur_status.clear();
	else if (!eligible) motion_blur_status = "Active solo races only";
	else if (!active) motion_blur_status = "SDL GPU rendering only";
	else motion_blur_status.clear();
	if (!active && m_gpu3d) m_gpu3d->set_motion_blur(nullptr);
}

bool model1::rt_reflections_enabled() const
{
	static const bool enabled = [] {
		const char *value = std::getenv("M1_RT_REFLECTIONS");
		return value && !std::strcmp(value, "1");
	}();
	return m_rt_reflections_setting.value_or(enabled) && m_video->raytrace;
}

bool model1::rt_gpu_enabled() const
{
	static const bool requested = [] {
		const char *value = std::getenv("M1_RT_GPU");
		return value && !std::strcmp(value, "1");
	}();
	const bool active = rt_shadows_enabled() || rt_reflections_enabled();
	const bool use_gpu = m_rt_shadows_setting.value_or(false) || m_rt_reflections_setting.value_or(false) || requested;
	if (!active || !use_gpu || !m_gpu3d || !m_gpu3d_on) return false;
	if (m_gpu3d->prepare_raytrace_shadows()) return true;
	static const bool warned = [this] {
		fprintf(stderr, "ray tracing: %s has no GPU tracing support; using the CPU\n", m_gpu3d->name());
		return true;
	}();
	(void)warned;
	return false;
}

bool model1::gpu3d_on() const
{
	return m_gpu3d && m_gpu3d_on && (!(rt_shadows_enabled() || rt_reflections_enabled()) || rt_gpu_enabled());
}

static thread_local const model1_raytrace::bvh *t_rt_scene = nullptr;
static thread_local const model1_raytrace::receiver *t_rt_receiver = nullptr;
static thread_local const std::vector<model1_raytrace::local_light> *t_rt_local_lights = nullptr;
static thread_local model1_raytrace::half_light_cache *t_rt_light_cache = nullptr;
static thread_local uint32_t t_rt_flags = 0;
static thread_local model1_raytrace::half_reflection_cache *t_rt_reflection_cache = nullptr;
static thread_local model1_raytrace::half_shadow_cache *t_rt_shadow_cache = nullptr;

// The polygons are drawn in row bands, several at once (draw_quads): each band notes its own
// shaded rows (merged after) and only plots its own rows of a wireframe line, which is clipped
// against the whole view as before so its pixels don't change.
static thread_local int t_mark_y1 = 1 << 30, t_mark_y2 = -1;
static thread_local int t_band_y1 = -(1 << 30), t_band_y2 = 1 << 30;
static thread_local rectangle t_full_clip;
static thread_local bool t_banded = false;
// Recording for the GPU at 1x: the rasterizer's own spans, kept instead of drawn
static thread_local std::vector<gpu3d_span> *t_sink = nullptr;
static thread_local uint32_t t_sink_poly = 0;

// Crack-free filling for scales above 1: the edges are evaluated at each pixel row's centre from
// the vertices' unrounded positions, and a pixel is filled when its centre lies inside (left
// edge inclusive, right edge exclusive; rows half-open the same way). Two polygons that share an
// edge compute the same crossing on every row, so the pixels along it go to exactly one of them:
// no backdrop showing through between neighbours, nothing drawn twice.
void model1::fill_quad_hd(bitmap_rgb32 &bitmap, view_t *view, const quad_t &q, int color) const
{
	float vx[4], vy[4];
	for (int i = 0; i < 4; i++) { vx[i] = q.p[i]->fx; vy[i] = q.p[i]->fy; }
	float ymin = std::min({vy[0], vy[1], vy[2], vy[3]}), ymax = std::max({vy[0], vy[1], vy[2], vy[3]});
	int y0 = std::max(view->y1, int(std::ceil(ymin - 0.5f)));
	int y1 = std::min(view->y2, int(std::ceil(ymax - 0.5f)) - 1);
	// The edges, set up once: each oriented top to bottom so both polygons sharing it compute it the
	// same way, horizontal ones dropped. The crossing below is the same expression as when this was
	// worked out on every row, so every pixel is the same.
	struct edge { float ax, ay, by, dx, dy; } e[4];
	int ne = 0;
	for (int i = 0; i < 4; i++) {
		int j = (i + 1) & 3;
		float ax = vx[i], ay = vy[i], bx = vx[j], by = vy[j];
		if (ay > by || (ay == by && ax > bx)) { std::swap(ax, bx); std::swap(ay, by); }
		if (ay == by) continue;
		e[ne++] = { ax, ay, by, bx - ax, by - ay };
	}
	for (int y = y0; y <= y1; y++) {
		float yc = y + 0.5f;
		float xs[4];
		int n = 0;
		for (int k = 0; k < ne; k++) {
			const edge &g = e[k];
			if (yc < g.ay || yc >= g.by) continue;
			xs[n++] = g.ax + (yc - g.ay) * g.dx / g.dy;
		}
		if (n < 2) continue;
		for (int a = 1; a < n; a++)        // (insertion sort: at most four)
			for (int b = a; b > 0 && xs[b] < xs[b - 1]; b--) std::swap(xs[b], xs[b - 1]);
		for (int k = 0; k + 1 < n; k += 2) {
			int xa = std::max(view->x1, int(std::ceil(xs[k] - 0.5f)));
			int xb = std::min(view->x2, int(std::ceil(xs[k + 1] - 0.5f)) - 1);
			if (xa > xb) continue;
			if (s_depth_pass && s_cur_mshadow) {   // a moving model's shadow
				uint32_t *pix = &bitmap.pix(y);
				const int32_t *own = &s_owner[size_t(y) * s_depth_w];
				for (int x = xa; x <= xb; x++) {
					if (pix[x] == KEY) {                   // over the 2D (in the GPU's parts): its half, for later
						t_mark_y1 = std::min(t_mark_y1, y);
						t_mark_y2 = std::max(t_mark_y2, y);
						pix[x] = SHADOW_KEY | ((uint32_t(color) >> 1) & 0x7f7f7f);
						continue;
					}
					const int o = own[x] - s_owner_base - 1;     // the polygon that painted it (< 0: none)
					if ((pix[x] & MOIRE_MARK) || (o >= 0 && !s_qscenery[o])) continue;   // not on a model
					t_mark_y1 = std::min(t_mark_y1, y);
					t_mark_y2 = std::max(t_mark_y2, y);
					pix[x] = MOIRE_MARK | (((pix[x] >> 1) & 0x7f7f7f) + ((uint32_t(color) >> 1) & 0x7f7f7f));
				}
				continue;
			}
			if (s_depth_pass == 1 && !(color & MOIRE)) {   // who painted each pixel
				int32_t *own = &s_owner[size_t(y) * s_depth_w];
				std::fill(own + xa, own + xb + 1, s_owner_base + s_cur_quad + 1);
			}
			if (color & MOIRE) draw_hline_moired(bitmap, xa, xb, y, color);
			else draw_hline(bitmap, xa, xb, y, color);
		}
	}
}

uint32_t model1::readi(int adr) const
{
	return m_display_list_current[(adr + 0)&0x7fff] | (m_display_list_current[(adr + 1)&0x7fff] << 16);
}

int16_t model1::readi16(int adr) const
{
	return m_display_list_current[(adr + 0)&0x7fff];
}

float model1::readf(int adr) const
{
	return u2f(readi(adr));
}

void model1::view_t::transform_point(point_t *p) const
{
	point_t q = *p;
	float xx = translation[0] * q.x + translation[3] * q.y + translation[6] * q.z + translation[ 9] + vxx;
		p->y = translation[1] * q.x + translation[4] * q.y + translation[7] * q.z + translation[10] + vyy;
	float zz = translation[2] * q.x + translation[5] * q.y + translation[8] * q.z + translation[11] + vzz;
	p->x = ayyc * xx - ayys * zz;
	p->z = ayys * xx + ayyc * zz;
}

void model1::view_t::transform_vector(glm::vec3& p) const
{
	glm::vec3 q(p);
	glm::vec3 row1(translation[0], translation[3], translation[6]);
	glm::vec3 row2(translation[1], translation[4], translation[7]);
	glm::vec3 row3(translation[2], translation[5], translation[8]);
	p = glm::vec3(glm::dot(q, row1), glm::dot(q, row2), glm::dot(q, row3));
	//p->set_x(translation[0] * q.x() + translation[3] * q.y() + translation[6] * q.z());
	//p->set_y(translation[1] * q.x() + translation[4] * q.y() + translation[7] * q.z());
	//p->set_z(translation[2] * q.x() + translation[5] * q.y() + translation[8] * q.z());
}

void model1::cross_product(point_t* o, const point_t* p, const point_t* q) const
{
	o->x = (p->y * q->z) - (q->y * p->z);
	o->y = (p->z * q->x) - (q->z * p->x);
	o->z = (p->x * q->y) - (q->x * p->y);
}

float model1::view_determinant(const point_t *p1, const point_t *p2, const point_t *p3) const
{
	double x1 = double(p2->x) - p1->x;
	double y1 = double(p2->y) - p1->y;
	double z1 = double(p2->z) - p1->z;
	double x2 = double(p3->x) - p1->x;
	double y2 = double(p3->y) - p1->y;
	double z2 = double(p3->z) - p1->z;

	return p1->x * (y1 * z2 - y2 * z1) + p1->y * (z1 * x2 - z2 * x1) + p1->z * (x1 * y2 - x2 * y1);
}

void model1::view_t::project_point(point_t *p) const
{
	p->xx = p->x / p->z;
	p->yy = p->y / p->z;
	p->fx = (xc + (p->xx * zoomx + viewx) + ext) * scale;
	p->fy = (yc - (p->yy * zoomy + viewy)) * scale;
	p->s.x = int32_t(p->fx);
	p->s.y = int32_t(p->fy);
}

void model1::view_t::project_point_direct(point_t *p) const
{
	p->xx = p->x /*/ p->z*/;
	p->yy = p->y /*/ p->z*/;
	p->fx = (xc + p->xx + ext) * scale;
	p->fy = (yc - p->yy) * scale;
	p->s.x = int32_t(p->fx);
	p->s.y = int32_t(p->fy);
}

void model1::draw_hline(bitmap_rgb32 &bitmap, int x1, int x2, int y, int color)
{
	if (t_sink) { t_sink->push_back({ t_sink_poly, y, x1, x2 }); return; }
	uint32_t *const base = &bitmap.pix(y);
	if (t_rt_receiver && t_rt_scene) {
		const uint32_t shadow_color = model1_raytrace::shadow_color(uint32_t(color));
		for (int x = x1; x <= x2; x++) {
			const float px = float(x) + 0.5f, py = float(y) + 0.5f;
			uint32_t shaded = uint32_t(color);
			if (t_rt_flags & RT_SHADOW) {
				const auto trace = [&] { return t_rt_receiver->shadowed(*t_rt_scene, px, py); };
				if (t_rt_shadow_cache ? t_rt_shadow_cache->sample(x, y, trace) : trace())
					shaded = shadow_color;
			}
			if (t_rt_local_lights && !t_rt_local_lights->empty()) {
				const auto trace = [&] { return t_rt_receiver->local_illumination(*t_rt_scene, *t_rt_local_lights, px, py); };
				shaded = model1_raytrace::local_light_color(shaded,
					t_rt_light_cache ? t_rt_light_cache->sample(x, y, trace) : trace());
			}
			if (t_rt_flags & (RT_WATER | RT_CAR)) {
				const auto trace = [&] { return t_rt_receiver->reflected(*t_rt_scene, px, py); };
				const auto hit = t_rt_reflection_cache ? t_rt_reflection_cache->sample(x, y, trace) : trace();
				if (hit)
					shaded = model1_raytrace::reflection_color(shaded, hit->color, (t_rt_flags & RT_WATER) ? 96 : 64);
			}
			base[x] = shaded;
		}
		return;
	}
	while(x1 <= x2)
	{
		base[x1] = color;
		x1++;
	}
}

void model1::draw_hline_moired(bitmap_rgb32 &bitmap, int x1, int x2, int y, int color) const
{
	if (t_sink) { t_sink->push_back({ t_sink_poly, y, x1, x2 }); return; }
	uint32_t *const base = &bitmap.pix(y);
	if (s_moire_blend) {
		// The arcade's checkerboard shades a pixel once however many shadows overlap (they
		// all hit the same half of the pixels), so blend once: a marked pixel is already
		// shaded. Opaque polygons drawn later overwrite the mark; screen_update clears the rest.
		t_mark_y1 = std::min(t_mark_y1, y);
		t_mark_y2 = std::max(t_mark_y2, y);
		for (; x1 <= x2; x1++)
			if (base[x1] == KEY) base[x1] = SHADOW_KEY | ((uint32_t(color) >> 1) & 0x7f7f7f);   // over the 2D (GPU's parts): its half, for later
			else if (!(base[x1] & MOIRE_MARK))
				base[x1] = MOIRE_MARK | (((base[x1] >> 1) & 0x7f7f7f) + ((uint32_t(color) >> 1) & 0x7f7f7f));
		return;
	}
	const uint32_t c = uint32_t(color) & 0xffffff;   // (not the MOIRE flag: the top byte says "drawn" to the GPU)
	while(x1 <= x2)
	{
		if(!((x1^y) & 1))
		{
			base[x1] = c;
		}
		x1++;
	}
}

void model1::fill_slope(bitmap_rgb32 &bitmap, view_t *view, int color, int32_t x1, int32_t x2, int32_t sl1, int32_t sl2, int32_t y1, int32_t y2, int32_t *nx1, int32_t *nx2) const
{
	if(y1 > view->y2)
	{
		return;
	}

	if (y2 <= view->y1)
	{
		int delta = y2 - y1;
		*nx1 = x1 + delta * sl1;
		*nx2 = x2 + delta * sl2;
		return;
	}

	if (y2 > view->y2)
	{
		y2 = view->y2 + 1;
	}

	if (y1 < view->y1)
	{
		int delta = view->y1 - y1;
		x1 += delta * sl1;
		x2 += delta * sl2;
		y1 = view->y1;
	}

	if (x1 > x2 || (x1 == x2 && sl1 > sl2))
	{
		int32_t t = x1;
		x1 = x2;
		x2 = t;

		t = sl1;
		sl1 = sl2;
		sl2 = t;

		int32_t *tp = nx1;
		nx1 = nx2;
		nx2 = tp;
	}

	while(y1 < y2)
	{
		if(y1 >= view->y1)
		{
			int xx1 = x1>>FRAC_SHIFT;
			int xx2 = x2>>FRAC_SHIFT;
			if(xx1 <= view->x2 || xx2 >= view->x1)
			{
				if(xx1 < view->x1)
				{
					xx1 = view->x1;
				}
				if(xx2 > view->x2)
				{
					xx2 = view->x2;
				}

				if(color & MOIRE)
				{
					draw_hline_moired(bitmap, xx1, xx2, y1, color);
				}
				else
				{
					draw_hline(bitmap, xx1, xx2, y1, color);
				}
			}
		}

		x1 += sl1;
		x2 += sl2;
		y1++;
	}
	*nx1 = x1;
	*nx2 = x2;
}

void model1::fill_line(bitmap_rgb32 &bitmap, view_t *view, int color, int32_t y, int32_t x1, int32_t x2) const
{
	int xx1 = x1>>FRAC_SHIFT;
	int xx2 = x2>>FRAC_SHIFT;

	if(y > view->y2 || y < view->y1)
		return;

	if(xx1 <= view->x2 || xx2 >= view->x1) {
		if(xx1 < view->x1)
			xx1 = view->x1;
		if(xx2 > view->x2)
			xx2 = view->x2;

		if(color & MOIRE)
			draw_hline_moired(bitmap, xx1, xx2, y, color);
		else
			draw_hline(bitmap, xx1, xx2, y, color);
	}
}

// Draw a solid line between two screen points (integer Bresenham).  Wireframe
// primitives reach the rasterizer as a degenerate quad with two coincident
// vertex pairs (A,A,B,B); the scanline filler only touches one pixel per row,
// collapsing near-horizontal wires to dots (e.g. the Star Wars Arcade target
// box).  The endpoints come from the unclipped projection and can be garbage
// (a degenerate projection yields inf/NaN, which float->int conversion turns
// into INT32_MIN on x86 hosts), so clip the segment to the viewport first,
// like fill_slope() does for the filler - unclipped, wingwar hung during boot
// walking a ~2^31-pixel line.
// A wireframe line's pixels (clipped, then Bresenham), each handed to plot(x, y): the CPU draws
// them, the GPU's recording keeps them
template <class F>
static void line_pixels(const rectangle &clip, int bw, int bh, int x1, int y1, int x2, int y2, bool moire, F plot)
{
	// Liang-Barsky clip against the viewport rectangle (doubles hold every
	// int32 exactly, so in-range endpoints pass through unchanged)
	const double lx1 = x1, ly1 = y1;
	const double cdx = double(x2) - lx1, cdy = double(y2) - ly1;
	const double p[4] = { -cdx, cdx, -cdy, cdy };
	const double q[4] = { lx1 - clip.min_x, clip.max_x - lx1, ly1 - clip.min_y, clip.max_y - ly1 };
	double t0 = 0.0, t1 = 1.0;
	for (int i = 0; i < 4; i++)
	{
		if (p[i] == 0.0)
		{
			if (q[i] < 0.0)
				return; // parallel to this edge and outside it
		}
		else
		{
			const double t = q[i] / p[i];
			if (p[i] < 0.0)
				t0 = std::max(t0, t);
			else
				t1 = std::min(t1, t);
		}
	}
	if (t0 > t1)
		return; // entirely outside the viewport

	if (t1 < 1.0)
	{
		x2 = int(std::lround(lx1 + t1 * cdx));
		y2 = int(std::lround(ly1 + t1 * cdy));
	}
	if (t0 > 0.0)
	{
		x1 = int(std::lround(lx1 + t0 * cdx));
		y1 = int(std::lround(ly1 + t0 * cdy));
	}

	int dx = std::abs(x2 - x1), dy = std::abs(y2 - y1);
	int sx = x1 < x2 ? 1 : -1, sy = y1 < y2 ? 1 : -1;
	int err = dx - dy;
	for (;;)
	{
		if (x1 >= 0 && x1 < bw && y1 >= 0 && y1 < bh && y1 >= t_band_y1 && y1 <= t_band_y2)
			if (!moire || !((x1 ^ y1) & 1))
				plot(x1, y1);
		if (x1 == x2 && y1 == y2)
			break;
		int e2 = 2 * err;
		if (e2 > -dy) { err -= dy; x1 += sx; }
		if (e2 < dx)  { err += dx; y1 += sy; }
	}
}


static void draw_wireframe_line(bitmap_rgb32 &bitmap, const rectangle &clip, int x1, int y1, int x2, int y2, uint32_t color, bool moire)
{
	line_pixels(clip, bitmap.width(), bitmap.height(), x1, y1, x2, y2, moire, [&](int x, int y) { bitmap.pix(y, x) = color; });
}

void model1::fill_quad(bitmap_rgb32 &bitmap, view_t *view, const quad_t& q) const
{
	spoint_t p[8];
	int color = q.col;
	if (m_gameplay.wireframe) {
		const auto col = m_gameplay.wireframe(q.obj, q.col);
		if (!col) return;
		const rectangle clip = t_banded ? t_full_clip : rectangle(view->x1, view->x2, view->y1, view->y2);
		for (int i = 0; i < 4; i++) {
			const point_t *a = q.p[i], *b = q.p[(i + 1) & 3];
			if (a->s.x != b->s.x || a->s.y != b->s.y)
				draw_wireframe_line(bitmap, clip, a->s.x, a->s.y, b->s.x, b->s.y, *col, false);
		}
		return;
	}

	if (color < 0)
	{
		color = -1 - color;
		M1_LOG(LOG_TGP, "VIDEOD: Q (%d, %d)-(%d, %d)-(%d, %d)-(%d, %d)\n",
					q.p[0]->s.x, q.p[0]->s.y,
					q.p[1]->s.x, q.p[1]->s.y,
					q.p[2]->s.x, q.p[2]->s.y,
					q.p[3]->s.x, q.p[3]->s.y);
	}

	// A wireframe primitive arrives as a degenerate quad with only two distinct
	// screen vertices (A,A,B,B); rasterize it as a line so near-horizontal wires
	// keep their full span instead of collapsing to one pixel per row.
	{
		int ax = q.p[0]->s.x, ay = q.p[0]->s.y;
		int bx = ax, by = ay, ndist = 1;
		for (int i = 1; i < 4; i++)
		{
			int vx = q.p[i]->s.x, vy = q.p[i]->s.y;
			if (vx == ax && vy == ay)
				continue;
			if (ndist == 1)
			{
				bx = vx;
				by = vy;
				ndist = 2;
			}
			else if (vx != bx || vy != by)
			{
				ndist = 3;
				break;
			}
		}
		if (ndist == 2)
		{
			// clip to the viewport, exactly like the scanline filler below does
			draw_wireframe_line(bitmap, t_banded ? t_full_clip : rectangle(view->x1, view->x2, view->y1, view->y2), ax, ay, bx, by, color & ~MOIRE, (color & MOIRE) != 0);
			return;
		}
	}

	if (s_hd_raster)
	{
		fill_quad_hd(bitmap, view, q, color);
		return;
	}

	for (int i = 0; i < 4; i++)
	{
		p[i].x = p[i+4].x = q.p[i]->s.x << FRAC_SHIFT;
		p[i].y = p[i+4].y = q.p[i]->s.y;
	}

	int pmin = 0;
	int pmax = 0;
	for (int i = 1; i < 4; i++)
	{
		if(p[i].y < p[pmin].y)
		{
			pmin = i;
		}
		if(p[i].y > p[pmax].y)
		{
			pmax = i;
		}
	}

	int32_t cury = p[pmin].y;
	int32_t limy = p[pmax].y;

	int32_t x1, x2;
	if (cury == limy)
	{
		x1 = p[0].x;
		x2 = p[0].x;
		for (int i = 1; i < 4; i++)
		{
			if (p[i].x < x1)
			{
				x1 = p[i].x;
			}
			if (p[i].x > x2)
			{
				x2 = p[i].x;
			}
		}
		fill_line(bitmap, view, color, cury, x1, x2);
		return;
	}

	if(cury > view->y2)
	{
		return;
	}
	if(limy <= view->y1)
	{
		return;
	}

	if(limy > view->y2)
	{
		limy = view->y2;
	}

	int ps1 = pmin+4;
	int ps2 = pmin;

	goto startup;

	int32_t sl1, sl2;
	for(;;)
	{
		if (p[ps1 - 1].y == p[ps2 + 1].y)
		{
			fill_slope(bitmap, view, color, x1, x2, sl1, sl2, cury, p[ps1 - 1].y, &x1, &x2);
			cury = p[ps1 - 1].y;
			if(cury >= limy)
			{
				break;
			}
			ps1--;
			ps2++;

		startup:
			while(p[ps1-1].y == cury)
			{
				ps1--;
			}
			while(p[ps2+1].y == cury)
			{
				ps2++;
			}
			x1 = p[ps1].x;
			x2 = p[ps2].x;
			sl1 = (x1 - p[ps1 - 1].x) / (cury - p[ps1 - 1].y);
			sl2 = (x2 - p[ps2 + 1].x) / (cury - p[ps2 + 1].y);
		}
		else if (p[ps1 - 1].y < p[ps2 + 1].y)
		{
			fill_slope(bitmap, view, color, x1, x2, sl1, sl2, cury, p[ps1 - 1].y, &x1, &x2);
			cury = p[ps1 - 1].y;
			if(cury >= limy)
			{
				break;
			}
			ps1--;
			while(p[ps1 - 1].y == cury)
			{
				ps1--;
			}
			x1 = p[ps1].x;
			sl1 = (x1 - p[ps1 - 1].x) / (cury - p[ps1 - 1].y);
		}
		else
		{
			fill_slope(bitmap, view, color, x1, x2, sl1, sl2, cury, p[ps2 + 1].y, &x1, &x2);
			cury = p[ps2 + 1].y;
			if(cury >= limy)
			{
				break;
			}
			ps2++;
			while(p[ps2 + 1].y == cury)
			{
				ps2++;
			}
			x2 = p[ps2].x;
			sl2 = (x2 - p[ps2 + 1].x) / (cury - p[ps2 + 1].y);
		}
	}
	if(cury == limy)
	{
		fill_line(bitmap, view, color, cury, x1, x2);
	}
}

#if 0
void model1::draw_line(bitmap_rgb32 &bitmap, model1::view_t *view, int color, int x1, int y1, int x2, int y2) const
{
	if ((x1 < view->x1 && x2 < view->x1) ||
		(x1 > view->x2 && x2 > view->x2) ||
		(y1 < view->y1 && y2 < view->y1) ||
		(y1 > view->y2 && y2 > view->y2))
		return;

	int x = x1;
	int y = y1;
	int s1x = 1;
	int s1y = 0;
	int s2x = 0;
	int s2y = 1;

	int d1 = x2-x1;
	int d2 = y2-y1;
	if (d1 < 0)
	{
		s1x = -s1x;
		d1 = -d1;
	}
	if (d2 < 0)
	{
		s2y = -s2y;
		d2 = -d2;
	}
	if (d1 < d2)
	{
		int t = s1x;
		s1x = s2x;
		s2x = t;
		t = s1y;
		s1y = s2y;
		s2y = t;
		t = d1;
		d1 = d2;
		d2 = t;
	}

	if(d1 > 600)
	{
		return;
	}

	int cur = 0;
	while (x != x2 || y != y2)
	{
		if (x >= view->x1 && x <= view->x2 && y >= view->y1 && y <= view->y2)
		{
			bitmap.pix(y, x) = color;
		}
		x += s1x;
		y += s1y;
		cur += d2;
		if (cur >= d1)
		{
			cur -= d1;
			x += s2x;
			y += s2y;
		}
	}
	if (x >= view->x1 && x <= view->x2 && y >= view->y1 && y <= view->y2)
	{
		bitmap.pix(y, x) = color;
	}
}
#endif

int model1::quad_t::compare(const model1::quad_t* other) const
{
	if (foreground != other->foreground)
		return foreground ? +1 : -1;
	float z2 = other->z;

	if (z < z2)
		return +1;
	if (z > z2)
		return -1;

	if (this - other < 0)
		return -1;

	return +1;
}

void model1::sort_quads() const
{
	android_frame_trace trace("M1 3D sort");
	const int count = m_quadpt - m_quadbase;
	bool finite = true;
	for (int i = 0; i < count; i++)
	{
		m_quadind[i] = &m_quadbase[i];
		finite = finite && std::isfinite(m_quadbase[i].z);
	}
	if (count < 256 || !finite) {
		std::sort(m_quadind.get(), m_quadind.get() + count, [](const quad_t *a, const quad_t *b) {
			return a->compare(b) < 0;
		});
		order_object_parts();
		return;
	}
	// Stable depth passes retain the original address order for equal depths.
	const auto key = [](const quad_t *q) {
		const uint32_t bits = q->z == 0 ? 0 : std::bit_cast<uint32_t>(q->z);
		return bits & 0x80000000u ? bits : bits ^ 0x7fffffffu;
	};
	// The keys read once, side by side; every pass's counts in one go, and a pass whose byte is the
	// same for every quad (the depths' high bytes, often) skipped: the order as before.
	m_quadsort[0].resize(count);
	m_quadsort[1].resize(count);
	sort_item *from = m_quadsort[0].data(), *to = m_quadsort[1].data();
	std::array<std::array<uint32_t, 512>, 4> counts{};
	for (int i = 0; i < count; i++) {
		const quad_t &q = m_quadbase[i];
		const uint32_t k = key(&q), fg = q.foreground ? 1u : 0u;
		from[i] = { k, uint32_t(i) | (fg << 31) };
		counts[0][k & 255]++;
		counts[1][(k >> 8) & 255]++;
		counts[2][(k >> 16) & 255]++;
		counts[3][(k >> 24) | (fg << 8)]++;
	}
	for (int pass = 0; pass < 4; pass++) {
		auto &offsets = counts[pass];
		const int shift = pass * 8;
		const auto bucket = [&](const sort_item &s) {
			return ((s.key >> shift) & 255) | (pass == 3 ? (s.index >> 31) << 8 : 0);
		};
		if (offsets[bucket(from[0])] == uint32_t(count)) continue;
		uint32_t next = 0;
		for (auto &offset : offsets) {
			const uint32_t size = offset;
			offset = next;
			next += size;
		}
		for (int i = 0; i < count; i++) to[offsets[bucket(from[i])]++] = from[i];
		std::swap(from, to);
	}
	for (int i = 0; i < count; i++) m_quadind[i] = &m_quadbase[from[i].index & 0x7fffffffu];
	order_object_parts();
}

void model1::order_object_parts() const
{
	if (!m_video->occlusion_group) return;
	std::map<uint16_t, std::vector<int>> groups;
	for (int i = 0; i < m_quadpt - m_quadbase; i++) {
		const quad_t &q = *m_quadind[i];
		if (q.occlusion_group && !q.foreground && !(q.col & MOIRE)) groups[q.occlusion_group].push_back(i);
	}
	struct face {
		quad_t *quad;
		glm::vec3 normal{};
		float distance = 0;
		glm::vec2 minimum, maximum;
		bool planar = false;
	};
	const auto position = [](const point_t *p) { return glm::vec3(p->x, p->y, p->z); };
	const auto screen = [](const point_t *p) { return glm::vec2(p->fx, p->fy); };
	const auto overlaps = [&](const face &a, const face &b) {
		if (a.minimum.x >= b.maximum.x || b.minimum.x >= a.maximum.x ||
			a.minimum.y >= b.maximum.y || b.minimum.y >= a.maximum.y) return false;
		for (const face *f : {&a, &b}) {
			for (int edge = 0; edge < 4; edge++) {
				const glm::vec2 d = screen(f->quad->p[(edge + 1) % 4]) - screen(f->quad->p[edge]);
				const glm::vec2 axis(-d.y, d.x);
				if (glm::dot(axis, axis) < 1e-12f) continue;
				float amin = glm::dot(axis, screen(a.quad->p[0])), amax = amin;
				float bmin = glm::dot(axis, screen(b.quad->p[0])), bmax = bmin;
				for (int k = 1; k < 4; k++) {
					const float av = glm::dot(axis, screen(a.quad->p[k]));
					const float bv = glm::dot(axis, screen(b.quad->p[k]));
					amin = std::min(amin, av); amax = std::max(amax, av);
					bmin = std::min(bmin, bv); bmax = std::max(bmax, bv);
				}
				if (amax <= bmin || bmax <= amin) return false;
			}
		}
		return true;
	};
	const auto side = [&](const face &a, const face &plane) {
		if (!plane.planar) return 0;
		float lo = std::numeric_limits<float>::max(), hi = -lo;
		for (const point_t *p : a.quad->p) {
			const float distance = glm::dot(plane.normal, position(p)) - plane.distance;
			lo = std::min(lo, distance); hi = std::max(hi, distance);
		}
		const float epsilon = 1e-4f * std::max(1.0f, plane.distance);
		if (lo >= -epsilon && hi > epsilon) return 1;
		if (hi <= epsilon && lo < -epsilon) return -1;
		return 0;
	};
	const auto make_face = [&](quad_t *q) {
		face f{q, {}, 0, screen(q->p[0]), screen(q->p[0])};
		for (int k = 1; k < 4; k++) {
			f.minimum = glm::min(f.minimum, screen(q->p[k]));
			f.maximum = glm::max(f.maximum, screen(q->p[k]));
		}
		const glm::vec3 origin = position(q->p[0]);
		f.normal = glm::cross(position(q->p[1]) - origin, position(q->p[2]) - origin);
		if (glm::length(f.normal) < 1e-6f)
			f.normal = glm::cross(position(q->p[2]) - origin, position(q->p[3]) - origin);
		const float length = glm::length(f.normal);
		if (std::isfinite(length) && length > 1e-6f) {
			f.normal /= length;
			f.distance = glm::dot(f.normal, origin);
			if (f.distance < 0) { f.normal = -f.normal; f.distance = -f.distance; }
			f.planar = f.distance > 1e-6f;
			for (const point_t *p : q->p)
				f.planar &= std::abs(glm::dot(f.normal, position(p)) - f.distance) <= 1e-4f;
		}
		return f;
	};
	for (const auto &[group, indices] : groups) {
		if (indices.size() < 2) continue;
		std::vector<face> faces;
		faces.reserve(indices.size());
		for (int i : indices) faces.push_back(make_face(m_quadind[i]));
		std::vector<std::vector<size_t>> after(faces.size());
		std::vector<int> incoming(faces.size());
		for (size_t i = 0; i < faces.size(); i++) {
			for (size_t j = i + 1; j < faces.size(); j++) {
				if (!overlaps(faces[i], faces[j])) continue;
				if (faces[i].quad->obj == faces[j].quad->obj) {
					after[i].push_back(j);
					incoming[j]++;
					continue;
				}
				const int a = side(faces[i], faces[j]), b = side(faces[j], faces[i]);
				if ((!a && !b) || (a && a == b)) continue;
				const bool i_first = a ? a > 0 : b < 0;
				after[i_first ? i : j].push_back(i_first ? j : i);
				incoming[i_first ? j : i]++;
			}
		}
		// Extended panels can have a nearer flat-Z key than a part in front of them.
		// Keep arcade order unless overlapping parts' planes establish an occlusion.
		std::priority_queue<size_t, std::vector<size_t>, std::greater<size_t>> ready;
		for (size_t i = 0; i < incoming.size(); i++) if (!incoming[i]) ready.push(i);
		std::vector<quad_t *> ordered;
		while (!ready.empty()) {
			const size_t i = ready.top();
			ready.pop();
			ordered.push_back(faces[i].quad);
			for (size_t j : after[i]) if (!--incoming[j]) ready.push(j);
		}
		// Intersecting parts can have cyclic visibility; retain their original ordering.
		if (ordered.size() != faces.size()) {
			M1_LOG(LOG_TGP, "VIDEO: cyclic part ordering for group %u\n", unsigned(group));
			continue;
		}
		for (size_t i = 0; i < indices.size(); i++) m_quadind[indices[i]] = ordered[i];
	}
	// A surface's flat depth key can sort it after a car resting on it: a road face that ends
	// under the car, keyed by its far end, painted over the body and its shadow. Such a surface is
	// drawn earlier, passing only faces it can't cover, so it stays after anything it may hide.
	const int count = int(m_quadpt - m_quadbase);
	struct bounds { glm::vec2 minimum, maximum; };
	const auto bounds_of = [&](const quad_t *q) {
		bounds b{screen(q->p[0]), screen(q->p[0])};
		for (int k = 1; k < 4; k++) { b.minimum = glm::min(b.minimum, screen(q->p[k])); b.maximum = glm::max(b.maximum, screen(q->p[k])); }
		return b;
	};
	const auto apart = [](const bounds &a, const bounds &b) {
		return a.minimum.x >= b.maximum.x || b.minimum.x >= a.maximum.x ||
			a.minimum.y >= b.maximum.y || b.minimum.y >= a.maximum.y;
	};
	struct car { bounds extent; std::vector<int> faces; std::vector<bounds> face_bounds; };
	std::map<uint16_t, car> cars;
	for (int i = 0; i < count; i++) {
		const quad_t &q = *m_quadind[i];
		if (!q.occlusion_group || q.foreground || !q.p[0]) continue;
		const bounds b = bounds_of(&q);
		auto [it, added] = cars.try_emplace(q.occlusion_group, car{b, {}, {}});
		it->second.extent = {glm::min(it->second.extent.minimum, b.minimum), glm::max(it->second.extent.maximum, b.maximum)};
		it->second.faces.push_back(i);
		it->second.face_bounds.push_back(b);
	}
	if (cars.empty()) return;
	int first = count;
	bounds all = cars.begin()->second.extent;
	for (const auto &[group, c] : cars) {
		first = std::min(first, c.faces.front());
		all = {glm::min(all.minimum, c.extent.minimum), glm::max(all.maximum, c.extent.maximum)};
	}
	// Screen overlap needs only the outline, not the face's plane.
	const auto outline = [](quad_t *q, const bounds &b) { return face{q, {}, 0, b.minimum, b.maximum}; };
	// The planes of the surface's corner triangles, each facing away from the camera: a part on
	// the camera's side of (or on) every one can't be covered, however the (not quite planar)
	// quad is split. Shadows and markings lie on it.
	struct plane { glm::vec3 normal; float distance, epsilon; };
	std::array<plane, 4> planes;
	int plane_count = 0;
	const auto not_behind = [&](const quad_t *part) {
		for (int k = 0; k < plane_count; k++)
			for (const point_t *p : part->p)
				if (glm::dot(planes[k].normal, position(p)) - planes[k].distance > planes[k].epsilon) return false;
		return true;
	};
	for (int j = first + 1; j < count; j++) {
		quad_t *q = m_quadind[j];
		if (q->occlusion_group || q->foreground || !q->p[0]) continue;
		const bounds extent = bounds_of(q);
		if (apart(extent, all)) continue;
		const face surface = outline(q, extent);
		bool planes_ready = false;
		int covered = j;
		for (const auto &[group, c] : cars) {
			if (apart(extent, c.extent)) continue;
			for (size_t k = 0; k < c.faces.size() && c.faces[k] < covered; k++) {
				if (apart(extent, c.face_bounds[k])) continue;
				if (!planes_ready) {
					planes_ready = true;
					plane_count = 0;
					bool through_camera = false;
					for (int corner = 0; corner < 4; corner++) {
						const glm::vec3 a = position(q->p[corner]), b = position(q->p[(corner + 1) % 4]),
							d = position(q->p[(corner + 3) % 4]);
						glm::vec3 normal = glm::cross(b - a, d - a);
						const float length = glm::length(normal);
						if (!std::isfinite(length) || length <= 1e-6f) continue;
						normal /= length;
						float distance = glm::dot(normal, a);
						if (distance < 0) { normal = -normal; distance = -distance; }
						through_camera |= distance <= 1e-6f;
						planes[plane_count++] = {normal, distance, 1e-4f * std::max(1.0f, distance)};
					}
					if (through_camera) plane_count = 0;
					if (!plane_count) break;
				}
				quad_t *part = m_quadind[c.faces[k]];
				if (overlaps(outline(part, c.face_bounds[k]), surface) && not_behind(part)) { covered = c.faces[k]; break; }
			}
			if (planes_ready && !plane_count) break;
		}
		if (covered == j) continue;
		int to = j;
		while (to > covered) {
			quad_t *other = m_quadind[to - 1];
			if (!other->p[0]) { --to; continue; }
			const bounds b = bounds_of(other);
			if (!apart(b, extent) && overlaps(outline(other, b), surface) && !not_behind(other)) break;
			--to;
		}
		if (to == j) continue;
		std::rotate(m_quadind.get() + to, m_quadind.get() + j, m_quadind.get() + j + 1);
		for (auto &[group, c] : cars)
			for (int &i : c.faces) if (i >= to && i < j) ++i;
	}
}

void model1::unsort_quads() const
{
	const int count = m_quadpt - m_quadbase;
	for (int i = 0; i < count; i++)
	{
		m_quadind[i] = &m_quadbase[i];
	}
}


void model1::draw_quads(bitmap_rgb32 &bitmap, const rectangle &cliprect)
{
	view_t *view = m_view.get();
	int count = m_quadpt - m_quadbase;
#if defined(__ANDROID__) && defined(M1_ALWAYS_FRAME_TIMINGS)
	if (benchmark_geometry && !m_probing) benchmark_geometry->quads += count;
#endif
	m_frame_quads += count;
	if (count > 0) {                                 // the rows the 3D may draw in (the GPU's parts)
		m_d3_y0 = std::min(m_d3_y0, std::max(view->y1, cliprect.min_y));
		m_d3_y1 = std::max(m_d3_y1, std::min(view->y2, cliprect.max_y));
	}

	/* clip to the cliprect */
	int save_x1 = view->x1;
	int save_x2 = view->x2;
	int save_y1 = view->y1;
	int save_y2 = view->y2;
	view->x1 = std::max(view->x1, cliprect.min_x);
	view->x2 = std::min(view->x2, cliprect.max_x);
	view->y1 = std::max(view->y1, cliprect.min_y);
	view->y2 = std::min(view->y2, cliprect.max_y);

	// The clipped view bounds every pixel this batch can draw, including wireframes.
	if (m_overlay_separate && !m_rec && count > 0 && view->x1 <= view->x2 && view->y1 <= view->y2) {
		if (m_overlay_bounds.max_x < m_overlay_bounds.min_x)
			m_overlay_bounds = rectangle(view->x1, view->x2, view->y1, view->y2);
		else {
			m_overlay_bounds.min_x = std::min(m_overlay_bounds.min_x, view->x1);
			m_overlay_bounds.max_x = std::max(m_overlay_bounds.max_x, view->x2);
			m_overlay_bounds.min_y = std::min(m_overlay_bounds.min_y, view->y1);
			m_overlay_bounds.max_y = std::max(m_overlay_bounds.max_y, view->y2);
		}
	}

	if (m_rec) { if (count > 0) record_quads(view, count); }
	else {
		const uint64_t t0 = trace_ns();
		// Shadows can depend on the picture beneath the overlay, which is on the GPU.
		if (m_overlay_separate && std::any_of(m_quadind.get(), m_quadind.get() + count,
			[](const quad_t *q) { return q->col & MOIRE; }))
			m_parts_whole = true;
		else if (!m_overlay_separate || !m_parts_whole)
			raster_quads(bitmap, view, count);
		m_raster_ms += (trace_ns() - t0) / 1e6;
	}

	view->x1 = save_x1;
	view->x2 = save_x2;
	view->y1 = save_y1;
	view->y2 = save_y2;
}

glm::vec3 model1::rt_light(view_t *view) const
{
	glm::vec3 light = view->light;
	if (m_regions.replay_presentation && m_replaying && m_replay_world_turn &&
		(!m_replay_older || m_replay_extra)) {
		// The list's light is in its recorded camera frame; shadow casters are in the
		// interpolated frame. Transport the light with them before changing replay views.
		const auto &recorded = m_logic[m_replay_older ? 0 : 1].camera;
		const glm::mat3 source(recorded[0], recorded[1], recorded[2], recorded[3], recorded[4], recorded[5],
			recorded[6], recorded[7], recorded[8]);
		const auto &blended = *m_replay_world_turn;
		const glm::mat3 destination(blended[0], blended[1], blended[2], blended[3], blended[4], blended[5],
			blended[6], blended[7], blended[8]);
		light = destination * glm::inverse(source) * light;
	}
	glm::vec3 rt_light(-(view->ayyc * light.x - view->ayys * light.z),
		-light.y, -(view->ayys * light.x + view->ayyc * light.z));
	if (m_replay_camera_active) {
		const auto &m = m_replay_camera_matrix;
		const glm::vec3 local(view->ayyc * rt_light.x + view->ayys * rt_light.z,
			rt_light.y, -view->ayys * rt_light.x + view->ayyc * rt_light.z);
		const glm::vec3 turned(m[0] * local.x + m[1] * local.y + m[2] * local.z,
			m[3] * local.x + m[4] * local.y + m[5] * local.z,
			m[6] * local.x + m[7] * local.y + m[8] * local.z);
		rt_light = {view->ayyc * turned.x - view->ayys * turned.z, turned.y,
			view->ayys * turned.x + view->ayyc * turned.z};
	} else if (rear_view())
		rt_light = 2.0f * glm::dot(rt_light, m_rear_view_up) * m_rear_view_up - rt_light;
	if (m_free_cam) {
		const auto &m = m_free_cam_matrix;
		rt_light = {m[0] * rt_light.x + m[1] * rt_light.y + m[2] * rt_light.z,
			m[3] * rt_light.x + m[4] * rt_light.y + m[5] * rt_light.z,
			m[6] * rt_light.x + m[7] * rt_light.y + m[8] * rt_light.z};
	}
	const float light_length = glm::length(rt_light);
	return std::isfinite(light_length) && light_length > 1e-6f ? rt_light / light_length : glm::vec3(0);
}

model1_raytrace::bvh &model1::rt_scene(std::optional<model1_raytrace::bvh> &temporary)
{
	constexpr size_t max_cached_scenes = 4;
	const size_t index = m_rt_scene_index++;
	if (index >= max_cached_scenes) {
		temporary.emplace(m_rt_triangles);
		return *temporary;
	}
	if (index == m_rt_scenes.size()) m_rt_scenes.emplace_back(m_rt_triangles);
	else m_rt_scenes[index].update(m_rt_triangles);
	return m_rt_scenes[index];
}

// The CPU's drawing of the list (m_quadind's first `count`) within the view's clip
void model1::raster_quads(bitmap_rgb32 &bitmap, view_t *view, int count, const glm::vec3 *light_override)
{
	std::optional<model1_raytrace::bvh> temporary_scene;
	model1_raytrace::bvh *scene = nullptr;
	const glm::vec3 light = light_override ? *light_override : rt_light(view);
	const bool needs_scene = rt_shadows_enabled() || (rt_reflections_enabled() &&
		std::any_of(m_quadind.get(), m_quadind.get() + count, [](const quad_t *q) {
			return q->rt_reflection && q->rt_source != UINT32_MAX && !(q->col & MOIRE);
		}));
	if (needs_scene && !m_rt_triangles.empty()) {
		scene = &rt_scene(temporary_scene);
	}
	const auto local_lights = model1_raytrace::local_lights(m_rt_triangles);
	const auto draw_quad = [&](view_t *v, const quad_t &q) {
		if (!scene || q.rt_source == UINT32_MAX || (q.col & MOIRE) ||
			(!rt_shadows_enabled() && !q.rt_reflection)) {
			fill_quad(bitmap, v, q);
			return;
		}
		if (!m_gameplay.wireframe) {
			bool above = true, below = true;
			for (const point_t *p : q.p) {
				above &= p->s.y < v->y1 && p->fy < float(v->y1) - 1;
				below &= p->s.y > v->y2 && p->fy > float(v->y2) + 1;
			}
			if (above || below) return;
		}
		std::array<glm::vec3, 4> points;
		std::array<glm::vec2, 4> screen;
		for (int k = 0; k < 4; k++) {
			points[k] = {q.p[k]->x, q.p[k]->y, q.p[k]->z};
			screen[k] = {q.p[k]->fx, q.p[k]->fy};
		}
		const model1_raytrace::receiver receiver(points, screen, light, q.rt_source, q.rt_reflection_normal);
		std::optional<model1_raytrace::half_reflection_cache> reflection_cache;
		std::optional<model1_raytrace::half_shadow_cache> shadow_cache;
		std::optional<model1_raytrace::half_light_cache> light_cache;
		if (m_rt_reflections_half && q.rt_reflection) reflection_cache.emplace(bitmap.width());
		if (m_rt_shadows_half && rt_shadows_enabled()) shadow_cache.emplace(bitmap.width());
		if (m_rt_shadows_half && !local_lights.empty()) light_cache.emplace(bitmap.width());
		t_rt_scene = scene;
		t_rt_receiver = &receiver;
		t_rt_local_lights = &local_lights;
		t_rt_light_cache = light_cache ? &*light_cache : nullptr;
		t_rt_flags = (rt_shadows_enabled() ? RT_SHADOW : 0) | q.rt_reflection;
		t_rt_reflection_cache = reflection_cache ? &*reflection_cache : nullptr;
		t_rt_shadow_cache = shadow_cache ? &*shadow_cache : nullptr;
		fill_quad(bitmap, v, q);
		t_rt_reflection_cache = nullptr;
		t_rt_shadow_cache = nullptr;
		t_rt_receiver = nullptr;
		t_rt_local_lights = nullptr;
		t_rt_light_cache = nullptr;
		t_rt_scene = nullptr;
	};
	// debug: M1_PICK=x,y,frame prints every polygon that writes that pixel on that frame
	static int pick_x = -1, pick_y = -1, pick_f = -1;
	static const char *pick_env = getenv("M1_PICK");
	if (pick_x < 0 && pick_env) sscanf(pick_env, "%d,%d,%d", &pick_x, &pick_y, &pick_f);
	const bool picking = pick_x >= 0 && int(m_frame) == pick_f && pick_x < bitmap.width() && pick_y < bitmap.height();
	// Above 1x (with the blended shadows): the polygons paint in the arcade's order, noting which
	// painted each pixel, and a moving model's shadow doesn't shade a model (the arcade's
	// one-depth-per-polygon sort let it paint over one lying on the floor). VF's shadows sit off
	// the floor, so depth can't tell floor from fighter; the model can: the scenery comes first in
	// the polygon data (VF's stages; the fighters from 80000 on: video_traits::scenery_polys_end).
	static const bool no_depth = getenv("M1_NO_SHADOW_DEPTH") != nullptr;   // testing: the arcade's order
	const bool depth = s_hd_raster && s_moire_blend && !no_depth && m_video->scenery_polys_end;
	if (depth) {
		// the owners: numbered above every earlier pass's (and the buffer cleared when they run out),
		// instead of clearing the picture's worth each time
		const size_t n = size_t(bitmap.width()) * bitmap.height();
		if (bitmap.width() != s_depth_w || s_owner.size() < n || int64_t(s_owner_base) + s_last_count + count + 2 >= INT32_MAX) {
			s_depth_w = bitmap.width();
			s_owner.assign(std::max(n, s_owner.size()), 0);
			s_owner_base = 0;
		} else
			s_owner_base += s_last_count + 1;
		s_last_count = count;
		s_qscenery.resize(count);
		for (int i = 0; i < count; i++) s_qscenery[i] = scenery_model(m_quadind[i]->obj);
		s_depth_pass = 1;
	}
	struct pass_end { int &depth; ~pass_end() { depth = 0; s_cur_mshadow = false; } } pass_end_{s_depth_pass};
	// Above 1x: the rows in bands, a thread each, every band drawing all the polygons in order
	// within its rows: the same picture, several times faster. (Picking prints, so stays serial.)
	static const bool serial = getenv("M1_SERIAL_POLYS") != nullptr;   // testing: the one-thread path
	if ((s_hd_raster || scene) && !picking && !serial && count > 0 && view->y2 >= view->y1) {
		const rectangle full(view->x1, view->x2, view->y1, view->y2);
		const view_t vbase = *view;
		std::mutex marks;
		parallel_rows(view->y2 - view->y1 + 1, [&](int r0, int r1) {
			view_t v = vbase;
			v.y1 = vbase.y1 + r0;
			v.y2 = vbase.y1 + r1 - 1;
			t_banded = true; t_full_clip = full; t_band_y1 = v.y1; t_band_y2 = v.y2;
			t_mark_y1 = 1 << 30; t_mark_y2 = -1;
			s_cur_mshadow = false;
			for (int i = 0; i < count; i++) {
				s_cur_quad = i;
				s_cur_mshadow = depth && model_shadow(*m_quadind[i]);
				draw_quad(&v, *m_quadind[i]);
			}
			s_cur_mshadow = false;
			t_banded = false; t_band_y1 = -(1 << 30); t_band_y2 = 1 << 30;
			std::lock_guard<std::mutex> lk(marks);
			s_mark_y1 = std::min(s_mark_y1, t_mark_y1);
			s_mark_y2 = std::max(s_mark_y2, t_mark_y2);
		}, 4);                        // 4 bands a thread, taken as threads free up: the floor rows are heavy
		count = 0;                    // drawn: skip the serial loop below
	}
	t_mark_y1 = 1 << 30; t_mark_y2 = -1;
	struct merge_marks {
		int &lo, &hi;
		~merge_marks() { lo = std::min(lo, t_mark_y1); hi = std::max(hi, t_mark_y2); }
	} merge_marks_{s_mark_y1, s_mark_y2};
	for (int i = 0; i < count; i++)
	{
		s_cur_quad = i;
		s_cur_mshadow = depth && model_shadow(*m_quadind[i]);
		uint32_t before = picking ? bitmap.pix(pick_y, pick_x) : 0;
		draw_quad(view, *m_quadind[i]);
		if (picking && bitmap.pix(pick_y, pick_x) != before) {
			const quad_t &q = *m_quadind[i];
			fprintf(stderr, "pick: quad %d/%d obj %06x col %06x z %.2f:", i, count, q.obj, q.col & 0xffffff, q.z);
			for (int k = 0; k < 4; k++)
				fprintf(stderr, " (%d,%d z%.2f)", q.p[k]->s.x, q.p[k]->s.y, q.p[k]->z);
			fprintf(stderr, "\n");
		}
#if 0
		quad_t *q = m_quadind[i];
		draw_line(bitmap, m_palette->black_pen(), q.p[0]->s.x, q.p[0]->s.y, q.p[1]->s.x, q.p[1]->s.y);
		draw_line(bitmap, m_palette->black_pen(), q.p[1]->s.x, q.p[1]->s.y, q.p[2]->s.x, q.p[2]->s.y);
		draw_line(bitmap, m_palette->black_pen(), q.p[2]->s.x, q.p[2]->s.y, q.p[3]->s.x, q.p[3]->s.y);
		draw_line(bitmap, m_palette->black_pen(), q.p[3]->s.x, q.p[3]->s.y, q.p[0]->s.x, q.p[0]->s.y);
#endif
	}

}
#if 0
uint16_t model1::scale_color(uint16_t color, float level) const
{
	int r = ((color >> 10) & 31) * level;
	int g = ((color >>  5) & 31) * level;
	int b =         (color & 31) * level;
	return (r << 10) | (g << 5) | b;
}
#endif
// xe = xc + (x/z * zm + tx)
// xe < x1 => xc + (x/z * zm + tx) < x1
//         => x/z < (x1-xc-tx)/zm
//         => x < z*(x1-xc-tx)/zm

// ye = yc - (y/z * zm + ty)
// ye < y1 => yc - (y/z * zm + ty) < y1
//         => -y/z < (y1-yc+ty)/zm
//         => y > -z*(y1-yc+ty)/zm

// xf = zf*a
// xx = x1*t+x2(1-t); zz = z1*t+z2(1-t)
// => x1*t+x2(1-t) = z1*t*a+z2*(1-t)*a
// => t*(x1-x2+a*(z2-z1) = -x2+a*z2
// => t = (z2*a-x2)/((z2-z1)*a-(x2-x1))

void model1::view_t::recompute_frustum()
{
	// MAME's frustum runs through the last pixel's corner; the crack-free filler samples pixel
	// centres, so above 1x it reaches the far edge of the last row and column
	const float edge = hd_raster ? 1.0f : 0.0f;
	a_left   = ( lx1 - xc - viewx) / zoomx;
	a_right  = ( lx2 + edge - xc - viewx) / zoomx;
	a_bottom = (-ly1 + yc - viewy) / zoomy;
	a_top    = (-(ly2 + edge) + yc - viewy) / zoomy;
}

bool model1::fclip_isc_bottom(view_t *view, point_t *p)
{
	return p->y > (p->z * view->a_bottom);
}

void model1::fclip_clip_bottom(view_t *view, point_t *pt, point_t *p1, point_t *p2)
{
	// Horizon-sized faces can cancel large coordinates at the viewport; interpolate in double.
	double t = (double(p2->z) * view->a_bottom-p2->y) /
		((double(p2->z) - p1->z) * view->a_bottom - (double(p2->y) - p1->y));
	pt->x = p1->x * t + p2->x * (1 - t);
	pt->y = p1->y * t + p2->y * (1 - t);
	pt->z = p1->z * t + p2->z * (1 - t);
	view->project_point(pt);
}

bool model1::fclip_isc_top(view_t *view, point_t *p)
{
	return p->y < (p->z * view->a_top);
}

void model1::fclip_clip_top(view_t *view, point_t *pt, point_t *p1, point_t *p2)
{
	double t = (double(p2->z) * view->a_top - p2->y) /
		((double(p2->z) - p1->z) * view->a_top - (double(p2->y) - p1->y));
	pt->x = p1->x * t + p2->x * (1 - t);
	pt->y = p1->y * t + p2->y * (1 - t);
	pt->z = p1->z * t + p2->z * (1 - t);
	view->project_point(pt);
}

bool model1::fclip_isc_left(view_t *view, point_t *p)
{
	return p->x < (p->z * view->a_left);
}

void model1::fclip_clip_left(view_t *view, point_t *pt, point_t *p1, point_t *p2)
{
	double t = (double(p2->z) * view->a_left - p2->x) /
		((double(p2->z) - p1->z) * view->a_left - (double(p2->x) - p1->x));
	pt->x = p1->x * t + p2->x * (1 - t);
	pt->y = p1->y * t + p2->y * (1 - t);
	pt->z = p1->z * t + p2->z * (1 - t);
	view->project_point(pt);
}

bool model1::fclip_isc_right(view_t *view, point_t *p)
{
	return p->x > (p->z * view->a_right);
}

void model1::fclip_clip_right(view_t *view, point_t *pt, point_t *p1, point_t *p2)
{
	double t = (double(p2->z) * view->a_right - p2->x) /
		((double(p2->z) - p1->z) * view->a_right - (double(p2->x) - p1->x));
	pt->x = p1->x * t + p2->x * (1 - t);
	pt->y = p1->y * t + p2->y * (1 - t);
	pt->z = p1->z * t + p2->z * (1 - t);
	view->project_point(pt);
}

void model1::fclip_push_quad_next(int level, quad_t& q, point_t *p1, point_t *p2, point_t *p3, point_t *p4)
{
	quad_t cquad(q);
	cquad.p[0] = p1;
	cquad.p[1] = p2;
	cquad.p[2] = p3;
	cquad.p[3] = p4;
	fclip_push_quad(level+1, cquad);
}

void model1::require_geometry_space(int points, int quads) const
{
	if (m_pointpt - m_pointdb.get() + points > GEOMETRY_POINTS ||
		m_quadpt - m_quaddb.get() + quads > GEOMETRY_QUADS) {
		fprintf(stderr, "Model 1 renderer: geometry capacity exceeded (%td points, %td quads)\n",
			m_pointpt - m_pointdb.get(), m_quadpt - m_quaddb.get());
		std::abort();
	}
}

unsigned model1::fclip_classify(int &level, const quad_t &q) const
{
	view_t *view = m_view.get();
	unsigned out = 0;
	auto classify = [&]<auto outside> {
		return unsigned(outside(view, q.p[0])) | (unsigned(outside(view, q.p[1])) << 1) |
			(unsigned(outside(view, q.p[2])) << 2) | (unsigned(outside(view, q.p[3])) << 3);
	};
	// Most faces pass each plane intact. Classify them inline without an indirect call per vertex
	// or a recursive call per plane; only a crossing needs the intersection routine.
	for (; level < 4; ++level) {
		switch (level) {
		case 0: out = classify.operator()<fclip_isc_bottom>(); break;
		case 1: out = classify.operator()<fclip_isc_top>(); break;
		case 2: out = classify.operator()<fclip_isc_left>(); break;
		case 3: out = classify.operator()<fclip_isc_right>(); break;
		}
		M1_LOG(LOG_TGP, "VIDEOCQ %d", level);
		for (int i = 0; i < 4; i++)
			M1_LOG(LOG_TGP, " (%f, %f, %f, %d)", q.p[i]->x, q.p[i]->y, q.p[i]->z, int(out >> i & 1));
		M1_LOG(LOG_TGP, "\n");
		if (out) break;
	}

	return out;
}

void model1::fclip_push_quad(int level, quad_t& q, unsigned out)
{
	view_t *view = m_view.get();
	if (!out) out = fclip_classify(level, q);
	if (level == 4)
	{
		require_geometry_space(0, 1);
		M1_LOG(LOG_TGP, "VIDEOCQ %d", level);
		for (int i = 0; i < 4; i++)
			M1_LOG(LOG_TGP, " (%f, %f, %f)", q.p[i]->x, q.p[i]->y, q.p[i]->z);
		M1_LOG(LOG_TGP, "\n");
		*m_quadpt = q;
		m_quadpt++;
		return;
	}

	if (out == 15) return;
#if defined(__ANDROID__) && defined(M1_ALWAYS_FRAME_TIMINGS)
	if (benchmark_geometry && !m_probing) ++benchmark_geometry->clip_crossings;
#endif
	static constexpr auto clips = std::array{ fclip_clip_bottom, fclip_clip_top, fclip_clip_left, fclip_clip_right };
	const auto clip = clips[level];

	// Find n so that point n is clipped and n-1 isn't
	int i;
	for (i = 0; i < 4; i++)
		if ((out & (1u << i)) && !(out & (1u << ((i - 1) & 3))))
			break;

	point_t* pt[4];
	require_geometry_space(4, 0);
	bool is_out2[4];
	for (int j = 0; j < 4; j++)
	{
		pt[j] = q.p[(i + j) & 3];
		is_out2[j] = (out >> ((i + j) & 3)) & 1;
	}

	// At this point, pt[0] is clipped out and pt[3] isn't.  Test for the 4 possible cases
	if (is_out2[1])
	{
		if (is_out2[2])
		{
			// pt 0,1,2 clipped out, one triangle left
			clip(view, m_pointpt, pt[2], pt[3]);
			point_t* pi1 = m_pointpt++;
			clip(view, m_pointpt, pt[3], pt[0]);
			point_t* pi2 = m_pointpt++;
			fclip_push_quad_next(level, q, pi1, pt[3], pi2, pi2);
		}
		else
		{
			// pt 0,1 clipped out, one quad left
			clip(view, m_pointpt, pt[1], pt[2]);
			point_t* pi1 = m_pointpt++;
			clip(view, m_pointpt, pt[3], pt[0]);
			point_t* pi2 = m_pointpt++;
			fclip_push_quad_next(level, q, pi1, pt[2], pt[3], pi2);
		}
	}
	else
	{
		if (is_out2[2])
		{
			// pt 0,2 clipped out, shouldn't happen, two triangles
			clip(view, m_pointpt, pt[0], pt[1]);
			point_t* pi1 = m_pointpt++;
			clip(view, m_pointpt, pt[1], pt[2]);
			point_t* pi2 = m_pointpt++;
			fclip_push_quad_next(level, q, pi1, pt[1], pi2, pi2);
			clip(view, m_pointpt, pt[2], pt[3]);
			pi1 = m_pointpt++;
			clip(view, m_pointpt, pt[3], pt[0]);
			pi2 = m_pointpt++;
			fclip_push_quad_next(level, q, pi1, pt[3], pi2, pi2);
		}
		else
		{
			// pt 0 clipped out, one decagon left, split in quad+tri
			clip(view, m_pointpt, pt[0], pt[1]);
			point_t* pi1 = m_pointpt++;
			clip(view, m_pointpt, pt[3], pt[0]);
			point_t* pi2 = m_pointpt++;
			fclip_push_quad_next(level, q, pi1, pt[1], pt[2], pt[3]);
			fclip_push_quad_next(level, q, pt[3], pi2, pi1, pi1);
		}
	}
}

float model1::min4f(float a, float b, float c, float d)
{
	float m = a;
	if(b<m)
		m = b;
	if(c<m)
		m = c;
	if(d<m)
		m = d;
	return m;
}

float model1::max4f(float a, float b, float c, float d)
{
	float m = a;
	if (b > m)
		m = b;
	if (c > m)
		m = c;
	if (d > m)
		m = d;
	return m;
}

#ifdef UNUSED_DEFINITION
static const uint8_t num_of_times[]={1,1,1,1,2,2,2,3};
#endif
float model1::compute_specular(glm::vec3& normal, glm::vec3& light, float diffuse, int lmode)
{
	if (!m_view->spec_enable || diffuse <= 0.0f)
		return 0.0f;

	const lightparam_t &lp = m_view->lightparams[lmode];
	if (lp.p == 0 || lp.s <= 0.0f)
		return 0.0f;

	// z component of the reflected light vector, as computed by the Model 2
	// GEO program: R.z = 2*(N.L)*N.z - L.z, raised to a power of two selected
	// by the power field and scaled by the specular scale.
	float s = (2.0f * diffuse * normal.z) - light.z;
	if (s <= 0.0f)
		return 0.0f;
	if (lp.p >= 2)
		s *= s;
	if (lp.p >= 4)
		s *= s;
	if (lp.p >= 7)
		s *= s;
	return std::min(s * lp.s, 1.0f);
}

bool model1::view_t::outside(const game::model_bounds &bounds) const
{
	const auto beyond = [&](float x, float y, float z) {
		float distance = x * translation[9] + y * translation[10] + z * translation[11];
		float support = 0;
		for (int c = 0; c < 3; c++) {
			const float v = x * translation[3 * c] + y * translation[3 * c + 1] + z * translation[3 * c + 2];
			distance += v * bounds.center[c];
			support += std::fabs(v) * bounds.extent[c];
		}
		return distance + support < -1;
	};
	return beyond(0, 0, 1) || beyond(1, 0, -a_left) || beyond(-1, 0, a_right) ||
		beyond(0, -1, a_bottom) || beyond(0, 1, -a_top);
}

// Smooth motion: steps left open. SWA's Death Star surface blocks step from one top to another,
// inside a block or from one block to the next, often with no face between: the camera of the
// game's lists sees such an edge only side-on or off the screen. A picture between two lists, the
// eye between theirs, can look into the step and see the backdrop through it, a black wedge for
// one picture at the screen's edge. A model's open edges: its tops' edges that no other face of
// it shares and no wall of it stands on. Worked out once per model from its polygon data.
constexpr float open_slack = 2;   // model units (the data's coordinates differ in their last bits)
// Past this many model units (eight cells) the gap a step shows between two lists' eyes is under a
// pixel or two, and the steps of a whole low flight's cells (50,000 edges) took 25ms a picture.
constexpr float step_reach = 16000;

const std::vector<model1::open_edge> &model1::open_edges(const float *poly_data, uint32_t poly_adr, size_t polygon_words, uint32_t size, uint32_t object_polygon)
{
	const auto found = m_open_edges.find(object_polygon);
	if (found != m_open_edges.end()) return found->second;
	auto &edges = m_open_edges[object_polygon];
	struct face { glm::vec3 p[4], n; uint32_t index; };
	std::vector<face> faces;
	const auto at = [&](uint32_t a) { return glm::vec3(poly_data[a], poly_data[a + 1], poly_data[a + 2]); };
	glm::vec3 old0 = at(poly_adr), old1 = at(poly_adr + 3);
	poly_adr += 6;
	for (uint32_t i = 0; i < size && poly_adr + 10 <= polygon_words; i++, poly_adr += 10) {
		const uint32_t flags = std::bit_cast<uint32_t>(poly_data[poly_adr]);
		const int type = flags & 3, link = (flags >> 8) & 3;
		if (!type) break;
		const glm::vec3 p0 = at(poly_adr + 4), p1 = type == 2 ? p0 : at(poly_adr + 7);
		if (link) faces.push_back({ { old1, old0, p0, p1 }, at(poly_adr + 1), i });
		if (link == 0 || link == 2) old0 = p0, old1 = p1;
		else if (link == 1) old1 = p0;
		else old0 = p1;
	}
	const auto same_point = [](glm::vec3 a, glm::vec3 b) { return glm::length(a - b) < open_slack; };
	const auto shared = [&](const face &f, glm::vec3 a, glm::vec3 b) {
		for (const face &g : faces)
			if (&g != &f)
				for (int k = 0; k < 4; k++) {
					const glm::vec3 c = g.p[k], d = g.p[(k + 1) & 3];
					if ((same_point(a, c) && same_point(b, d)) || (same_point(a, d) && same_point(b, c))) return true;
				}
		return false;
	};
	// the edge's stretches no face of the model's stands on (a wall in its upright plane, at its height)
	const auto unwalled = [&](glm::vec3 a, glm::vec3 b, const face &f, glm::vec3 centre) {
		const float length = glm::length(b - a);
		const glm::vec3 along = (b - a) / length, across = glm::normalize(glm::cross(along, glm::vec3(0, 1, 0)));
		std::vector<std::pair<float, float>> walls;
		for (const face &g : faces) {
			if (&g == &f) continue;
			bool in = true, touches = false;
			float from = length, to = 0;
			for (const glm::vec3 &q : g.p) {
				in &= std::fabs(glm::dot(q - a, across)) < open_slack;
				touches |= std::fabs(q.y - a.y) < open_slack;
				const float t = glm::dot(q - a, along);
				from = std::min(from, t), to = std::max(to, t);
			}
			if (in && touches && to > from) walls.push_back({ from, to });
		}
		std::sort(walls.begin(), walls.end());
		float at = 0;
		const auto open_from = [&](float from, float to) {
			if (to - from > open_slack) edges.push_back({ a + along * from, a + along * to, centre, f.n / glm::length(f.n), f.index });
		};
		for (const auto &w : walls) {
			if (w.first > at) open_from(at, std::min(w.first, length));
			at = std::max(at, w.second);
		}
		if (at < length) open_from(at, length);
	};
	for (const face &f : faces) {
		const float len = glm::length(f.n);
		if (len <= 0 || std::fabs(f.n.y) < 0.95f * len) continue;   // tops only
		const glm::vec3 centre = (f.p[0] + f.p[1] + f.p[2] + f.p[3]) * 0.25f;
		for (int k = 0; k < 4; k++) {
			const glm::vec3 a = f.p[k], b = f.p[(k + 1) & 3];
			if (!same_point(a, b) && !shared(f, a, b)) unwalled(a, b, f, centre);
		}
	}
	return edges;
}

// The batch's open edges (push_object) paired: two level edges on one line in plan, one above the
// other, of different tops, nothing between. Seen from the lower top's side, the step between them
// is closed where they overlap, by a face from the lower edge up to the higher in the lower top's
// colour (as the lists show the step side-on). Sorted behind everything: it only fills where
// nothing else is drawn, so a pair that a wall of another model already closes changes nothing.
void model1::close_steps()
{
	std::vector<seen_edge> &edges = m_seen_edges;
	const size_t n = edges.size();
	// each edge's line in plan, by direction and offset, and the stretches of it the edge covers, for
	// finding the edges it overlaps without trying every edge on its line (a grid line runs through
	// many cells). A line's direction is folded into half a turn: one near the fold is filed both ways.
	std::vector<std::pair<int64_t, uint32_t>> lines;
	std::vector<std::array<int32_t, 2>> line_of(n);
	std::vector<std::array<int32_t, 2>> stretch_of(n);
	std::vector<bool> level(n);
	const auto key = [](int32_t angle, int32_t offset, int32_t stretch) {
		return (int64_t(angle) << 48) ^ (int64_t(uint32_t(offset) & 0xffffff) << 24) ^ int64_t(uint32_t(stretch) & 0xffffff);
	};
	constexpr float fold = 0.01f;   // radians a line's direction is filed by
	for (size_t i = 0; i < n; i++) {
		const seen_edge &e = edges[i];
		level[i] = std::fabs(glm::dot(e.b - e.a, e.up)) < e.slack && glm::length(e.b - e.a) > e.slack;
		if (!level[i]) continue;
		glm::vec3 side = glm::cross(e.up, glm::vec3(0, 0, 1));
		if (glm::length(side) < 0.1f) side = glm::cross(e.up, glm::vec3(1, 0, 0));
		side = glm::normalize(side);
		const glm::vec3 ahead = glm::cross(side, e.up);
		glm::vec2 d(glm::dot(e.b - e.a, side), glm::dot(e.b - e.a, ahead));
		d = glm::normalize(d);
		if (d.x < 0 || (d.x == 0 && d.y < 0)) d = -d;
		const glm::vec2 a(glm::dot(e.a, side), glm::dot(e.a, ahead)), b(glm::dot(e.b, side), glm::dot(e.b, ahead));
		const float stretch = 512 * e.slack;
		const auto file = [&](glm::vec2 d, bool primary) {
			const int32_t angle = int32_t(std::lround(std::atan2(d.y, d.x) / fold)), offset = int32_t(std::lround((d.x * a.y - d.y * a.x) / (4 * e.slack)));
			const float sa = glm::dot(d, a), sb = glm::dot(d, b);
			const int32_t from = int32_t(std::floor((std::min(sa, sb) - e.slack) / stretch)), to = int32_t(std::floor((std::max(sa, sb) + e.slack) / stretch));
			if (primary) line_of[i] = { angle, offset }, stretch_of[i] = { from, to };
			for (int32_t k = from; k <= to; k++) lines.push_back({ key(angle, offset, k), uint32_t(i) });
		};
		file(d, true);
		if (std::fabs(d.x) < 2 * fold) file(-d, false);
	}
	std::sort(lines.begin(), lines.end());
	// o against e: the rise from e up to o and where along e they overlap, if o is on e's line
	struct overlap { size_t other; float rise, from, to; };
	const auto against = [&](size_t i, size_t j, overlap &r) {
		const seen_edge &e = edges[i], &o = edges[j];
		if ((e.object == o.object && e.face == o.face) || glm::dot(e.up, o.up) < 0.999f) return false;
		const float slack = std::max(e.slack, o.slack), length = glm::length(e.b - e.a);
		const glm::vec3 along = (e.b - e.a) / length;
		const auto plan = [&](glm::vec3 p) { p -= e.a; return p - e.up * glm::dot(p, e.up); };
		const glm::vec3 pa = plan(o.a), pb = plan(o.b);
		const float sa = glm::dot(pa, along), sb = glm::dot(pb, along);
		if (glm::length(pa - along * sa) >= slack || glm::length(pb - along * sb) >= slack) return false;
		r = { j, glm::dot(o.a - e.a, e.up), std::max(0.0f, std::min(sa, sb)), std::min(length, std::max(sa, sb)) };
		return r.to - r.from > slack && std::fabs(r.rise) > slack;
	};
	std::vector<overlap> near;
	std::vector<uint32_t> candidates;
	for (size_t i = 0; i < n; i++) {
		if (!level[i]) continue;
		near.clear();
		candidates.clear();
		for (int da = -1; da <= 1; da++)
			for (int doff = -1; doff <= 1; doff++)
				for (int32_t k = stretch_of[i][0]; k <= stretch_of[i][1]; k++) {
					const int64_t want = key(line_of[i][0] + da, line_of[i][1] + doff, k);
					for (auto at = std::lower_bound(lines.begin(), lines.end(), std::pair<int64_t, uint32_t>(want, 0)); at != lines.end() && at->first == want; ++at)
						if (at->second != i) candidates.push_back(at->second);
				}
		std::sort(candidates.begin(), candidates.end());
		candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());
		overlap r;
		for (uint32_t j : candidates)
			if (against(i, j, r)) near.push_back(r);
		for (const overlap &m : near) {
			if (m.other < i) continue;   // (the pair's done from the other edge)
			// nothing on the line between the two where they overlap
			bool between = false;
			for (const overlap &k : near)
				between |= &k != &m && (k.rise > 0) == (m.rise > 0) && std::fabs(k.rise) < std::fabs(m.rise) && k.to > m.from && k.from < m.to;
			if (between) continue;
			const seen_edge &e = edges[i], &o = edges[m.other];
			const seen_edge &low = m.rise > 0 ? e : o, &high = m.rise > 0 ? o : e;
			const int64_t col = low.col >= 0 ? low.col : high.col;
			if (col < 0) continue;
			const glm::vec3 along = glm::normalize(e.b - e.a), up = e.up * m.rise;
			const glm::vec3 from = e.a + along * m.from, to = e.a + along * m.to;
			const glm::vec3 v[4] = { from, to, to + up, from + up };
			const glm::vec3 nv = glm::cross(v[1] - v[0], v[3] - v[0]);
			if (glm::dot(nv, -v[0]) * glm::dot(nv, low.centre - v[0]) <= 0) continue;   // seen from the higher top's side: hidden by it
			require_geometry_space(4, 0);
			point_t *q[4];
			unsigned clipped = 31;
			for (int k = 0; k < 4; k++) {
				q[k] = m_pointpt++;
				q[k]->x = v[k].x, q[k]->y = v[k].y, q[k]->z = v[k].z;
				unsigned code = 0;
				if (v[k].x < v[k].z * m_view->a_left) code |= 1;
				if (v[k].x > v[k].z * m_view->a_right) code |= 2;
				if (v[k].y > v[k].z * m_view->a_bottom) code |= 4;
				if (v[k].y < v[k].z * m_view->a_top) code |= 8;
				if (v[k].z <= 0) code |= 16;
				clipped &= code;
			}
			if (clipped) { m_pointpt -= 4; continue; }
			for (point_t *p : q) {
				if (p->z > 0) m_view->project_point(p);
				else { p->s.x = p->s.y = 0; p->fx = p->fy = 0; }
			}
			quad_t step(int(col), std::numeric_limits<float>::max(), q[0], q[1], q[2], q[3]);
			step.foreground = low.foreground;
			fclip_push_quad(0, step);
		}
	}
	edges.clear();
}

void model1::free_cam_point(point_t *p, bool rear, bool world) const
{
	if (world && m_replay_camera_active) {
		const auto &m = m_replay_camera_matrix;
		// The anchor is in display-list space, before the viewport's extra translation/yaw.
		const float x = m_view->ayyc * p->x + m_view->ayys * p->z - m_view->vxx;
		const float y = p->y - m_view->vyy;
		const float z = -m_view->ayys * p->x + m_view->ayyc * p->z - m_view->vzz;
		const float xx = m[0] * x + m[1] * y + m[2] * z + m[9] + m_view->vxx;
		p->y = m[3] * x + m[4] * y + m[5] * z + m[10] + m_view->vyy;
		const float zz = m[6] * x + m[7] * y + m[8] * z + m[11] + m_view->vzz;
		p->x = m_view->ayyc * xx - m_view->ayys * zz;
		p->z = m_view->ayys * xx + m_view->ayyc * zz;
	} else if (rear) {
		const glm::vec3 origin(m_rear_view_origin[0], m_rear_view_origin[1], m_rear_view_origin[2]);
		const glm::vec3 relative = glm::vec3(p->x, p->y, p->z) - origin;
		const glm::vec3 turned = origin + 2.0f * glm::dot(relative, m_rear_view_up) * m_rear_view_up - relative;
		p->x = turned.x;
		p->y = turned.y;
		p->z = turned.z;
	}
	if (!m_free_cam) return;
	const auto &m = m_free_cam_matrix;
	const float x = p->x, y = p->y, z = p->z;
	p->x = m[0] * x + m[1] * y + m[2] * z + m[9];
	p->y = m[3] * x + m[4] * y + m[5] * z + m[10];
	p->z = m[6] * x + m[7] * y + m[8] * z + m[11];
}

// old_z is the flat-z "reuse" register (poly zmode 0 = keep previous poly's
// sort z). It persists ACROSS objects within a display-list walk: NetMerc's
// garage door wings (all-zmode-0 dynamic objects) must inherit the ~325k z of
// the preceding object so the z~40k wall occludes them (real-hardware
// capture); resetting per object made them sort at z=0 (nearest) and paint
// through the wall.
namespace {
void compose_transform(const float *parent, const float *pose, float *out);
}

void model1::push_object(uint32_t tex_adr, uint32_t poly_adr, uint32_t size, float &old_z, uint32_t owner, const game::model_bounds *bounds, bool rear, bool world)
{
	const bool foreground = std::find(m_video->foreground_objects.begin(), m_video->foreground_objects.end(), poly_adr) != m_video->foreground_objects.end();
	world = world && !foreground;
	if (m_regions.replay_presentation && !world) return;
	if (world && m_replay_camera_active && m_gameplay.replay_camera_parts) {
		const auto parts = m_gameplay.replay_camera_parts(owner, poly_adr);
		if (!parts.empty()) {
			std::array<float, 12> parent;
			std::copy_n(m_view->translation, 12, parent.begin());
			const auto *shade_from = m_shade_from, *shade_to = m_shade_to, *shade_light = m_shade_light;
			const auto &slots = m_logic[m_replaying && m_replay_older ? 0 : 1].slots;
			for (const auto &part : parts) {
				const bool captured = std::any_of(slots.begin(), slots.end(), [&](const auto &slot) {
					if (slot.screen_space || slot.above_hud) return false;
					return (slot.owner == owner &&
						std::find(slot.polys.begin(), slot.polys.end(), part.polygon) != slot.polys.end()) ||
						std::any_of(slot.extra.begin(), slot.extra.end(), [&](const auto &extra) {
							return extra.owner == owner && extra.polygon == part.polygon;
						});
				});
				if (captured || !part.transform) continue;
				float transform[12];
				compose_transform(parent.data(), part.transform->data(), transform);
				m_view->set_translation_matrix(transform);
				m_shade_from = m_shade_to = m_shade_light = nullptr;
				push_object(part.texture, part.polygon, part.size, old_z, owner, nullptr, rear, world);
			}
			m_view->set_translation_matrix(parent.data());
			m_shade_from = shade_from; m_shade_to = shade_to; m_shade_light = shade_light;
		}
	}
	if (world && m_replay_camera_active && m_gameplay.replay_camera_model &&
		!m_gameplay.replay_camera_model(owner, tex_adr, poly_adr, size)) return;
	if (m_replay_camera_active) rear = false;
	rear = rear && !foreground;
	if (rear && m_gameplay.rear_view_model)
		m_gameplay.rear_view_model(owner, tex_adr, poly_adr, size);
	if (m_gameplay.object_model) m_gameplay.object_model(owner, tex_adr, poly_adr, size);
#if defined(__ANDROID__) && defined(M1_ALWAYS_FRAME_TIMINGS)
	auto *counts = m_probing ? nullptr : benchmark_geometry;
	if (counts) ++counts->objects;
#endif
	const uint32_t object_texture = tex_adr, object_polygon = poly_adr, object_size = size;
	const uint32_t emissive_group = uint32_t(m_rt_triangles.size() / 2);
	auto invalid = [&](const char *reason, uint32_t polygon) {
		fprintf(stderr, "Model 1 renderer: %s (frame %llu, object texture %08x polygon %08x size %08x, cursor texture %08x polygon %08x)\n",
			reason, (unsigned long long)m_frame, object_texture, object_polygon, object_size, tex_adr, polygon);
	};
	// Some objects seed the cursor one word before texture RAM, then increment it.
	if (tex_adr < 0x3ffff || tex_adr >= 0x100000 || size >= 0x1000000) {
		invalid("invalid object request", poly_adr);
		return;
	}
	// a texture block the game leaves unset, coloured as the cabinet shows it (game::video_traits)
	int unset_pen = 0;
	for (const auto &u : m_video->unset_texture_pens)
		if (poly_adr >= u.poly_first && poly_adr <= u.poly_last && tex_adr == u.texture) unset_pen = u.pen;

#if 0
	int dump;
#endif

	float *poly_data;
	if (poly_adr & 0x800000)
		poly_data = (float *)m_poly_ram.get();
	else
		poly_data = (float *)m_poly_rom;

	const size_t polygon_words = poly_adr & 0x800000 ? 0x400000 : m_regions.polygons.size() / sizeof(uint32_t);
	poly_adr &= 0x7fffff;
	if (poly_adr > polygon_words || polygon_words - poly_adr < 6) {
		invalid("truncated object vertices", poly_adr);
		return;
	}
	if (m_free_cam && foreground) return;
	game::object_effects effect;
	if (m_gameplay.object && !m_probing) effect = m_gameplay.object(owner, tex_adr, poly_adr, size, poly_data);
	if (effect.hidden) return;
	const uint16_t occlusion_group = m_video->occlusion_group ? m_video->occlusion_group(owner) : 0;
	const bool clipped_object = bounds && !(world && m_replay_camera_active) && !rear && !effect.point && m_view->outside(*bounds);
	std::vector<uint32_t> *colours = nullptr;
	// Periodic copies share their rotation and lighting; translation and distance fade do not affect this colour.
	if (bounds && !clipped_object && !effect.point && !effect.normal && !effect.polygon && !effect.material && !effect.surface && !effect.colour && effect.lightmode < 0) {
		std::array<uint32_t, 12> key{ tex_adr, poly_adr, size };
		for (int i = 0; i < 9; i++) key[i + 3] = std::bit_cast<uint32_t>(m_view->translation[i]);
		colours = &m_extra_colours[key];
	}
	const float original_viewx = m_view->viewx;
	const bool pin_object = hud_edge_pinning_active() &&
		std::find(m_video->right_edge_objects.begin(), m_video->right_edge_objects.end(), poly_adr) != m_video->right_edge_objects.end();
	if (pin_object) {
		m_view->viewx += m_ext;
		m_view->recompute_frustum();
	}
#if 0
	dump = poly_adr == 0x944ea;
	dump = 0;
#endif

#if 0
	if (poly_adr < 0x10000 || poly_adr >= 0x80000)
		return;

	if (poly_adr < 0x40000 || poly_adr >= 0x50000)
		return;

	if (poly_adr == 0x4c7db || poly_adr == 0x4cdaa || poly_adr == 0x4d3e7)
		return;

	if (poly_adr != 0x483e5)
		return;
#endif

	if (true) {
		M1_LOG(LOG_TGP, "XVIDEO:   draw object (%x, %x, %x)\n", tex_adr, poly_adr, size);
	}

	if (!size)
		size = 0xffffffff;

	// Smooth motion: a still surface model's open edges (open_edges), for close_steps.
	// Camera anchors are stationary too, but their hulls' intentional gaps are not surface steps.
	const std::vector<open_edge> *open = nullptr;
	std::vector<std::pair<uint32_t, uint32_t>> top_colours;   // (face, colour) as drawn in this picture
	if (m_replaying && m_alpha < 1 && !m_probing && !clipped_object && !effect.point && !(object_polygon & 0x800000) &&
		m_video->step_model(object_polygon) &&
		std::find(m_video->camera_anchors.begin(), m_video->camera_anchors.end(), object_polygon) == m_video->camera_anchors.end()) {
		open = &open_edges(poly_data, poly_adr, polygon_words, size, object_polygon);
		if (open->empty()) open = nullptr;
	}

	// (A part blended between two lists, the camera passing through it (SWA's asteroids beside the
	// camera's path): a corner of a face behind the eye in one list, in front in the other, passed
	// just by the eye in the pictures between, and the face, cut by the view's sides there, filled
	// half the screen for a picture; the game's lists never draw it so near. Such a face is left
	// out between the lists. The surface's cells, carried by the camera's move, cross the eye's
	// plane every list: left as they are. So does a face wider than its corner's move: the Super
	// Star Destroyer's hull, flown low over at the start of its stage, faces 2000 units across
	// moving 880 a list, spans the eye's plane rather than passing by the eye; left out, its
	// near side went black. The asteroid's faces were 0.4-0.6 of their move.)
	const float *eye_from = nullptr, *eye_to = nullptr;
	if (m_replaying && m_video->separate_parts && m_shade_from && m_shade_to && m_alpha < 1 && !m_video->still_model(object_polygon) &&
		size_t(m_replay_slot) < m_blend.size() && std::equal(m_view->translation, m_view->translation + 12, m_blend[m_replay_slot].begin()))
		eye_from = m_shade_from, eye_to = m_shade_to;   // (drawn by its slot's matrix: not a copy hung on it)
	// (A list carried on past its frame into a cut (render_smooth's probe): the eye where list a
	// drew it, as this picture places the object. A face between there and the eye, the camera
	// that the game stopped against a wall carried on through it, is m_extra_crossed.)
	bool extra_check = false;
	glm::vec3 extra_eye(0);
	if (m_probing && !m_extra_crossed && size_t(m_replay_slot) < m_blend.size() && m_blend_ok[m_replay_slot] &&
		std::equal(m_view->translation, m_view->translation + 12, m_blend[m_replay_slot].begin())) {
		const float *t = m_blend_to[m_replay_slot].data();
		const glm::mat3 at(t[0], t[1], t[2], t[3], t[4], t[5], t[6], t[7], t[8]);
		if (std::fabs(glm::determinant(at)) > 1e-12f) {
			point_t e;
			const glm::vec3 p = glm::inverse(at) * -glm::vec3(t[9] + m_view->vxx, t[10] + m_view->vyy, t[11] + m_view->vzz);
			e.x = p.x, e.y = p.y, e.z = p.z;
			m_view->transform_point(&e);
			free_cam_point(&e, rear, world);
			extra_eye = glm::vec3(e.x, e.y, e.z);
			extra_check = glm::length(extra_eye) > 0;
		}
	}
	if (m_probing && !extra_check) {
		if (pin_object) { m_view->viewx = original_viewx; m_view->recompute_frustum(); }
		return;
	}
	const auto eye_through = [&](const quad_t &q) {
		glm::vec3 v[4];
		for (int k = 0; k < 4; k++) v[k] = glm::vec3(q.p[k]->x, q.p[k]->y, q.p[k]->z);
		glm::vec3 n(0);
		for (int k = 0; k < 4; k++) n += glm::cross(v[k], v[(k + 1) & 3]);   // (Newell's: a quad or a triangle)
		const float d_eye = glm::dot(n, extra_eye - v[0]), d_now = glm::dot(n, -v[0]);
		if ((d_eye > 0) == (d_now > 0) || d_eye == d_now) return false;
		const glm::vec3 x = extra_eye * (1 - d_eye / (d_eye - d_now));
		for (int k = 0; k < 4; k++)
			if (glm::dot(n, glm::cross(v[(k + 1) & 3] - v[k], x - v[k])) < 0) return false;
		return true;
	};
	// (A corner far off to the side crosses the eye's plane as the view turns: a big backdrop face
	// (the Death Star's far ground) swinging past the eye, its corner 80 times as far as it moves a
	// list, is left as it is. The asteroid's corners passed within 2 to 8 times their move.)
	const auto pose_depths = [&](point_t *p) {
		if (!eye_from) return;
		const auto pose = [&](const float *t) {
			const glm::vec3 v(t[0] * p->x + t[3] * p->y + t[6] * p->z + t[9] + m_view->vxx,
				t[1] * p->x + t[4] * p->y + t[7] * p->z + t[10] + m_view->vyy,
				t[2] * p->x + t[5] * p->y + t[8] * p->z + t[11] + m_view->vzz);
			return std::pair(v, m_view->ayys * v.x + m_view->ayyc * v.z);
		};
		const auto [from, z_from] = pose(eye_from);
		const auto [to, z_to] = pose(eye_to);
		p->passes_eye = false;
		if ((z_from > 0) == (z_to > 0)) return;
		const glm::vec3 crossing = from + (to - from) * (z_from / (z_from - z_to));
		p->eye_move = glm::length(to - from);
		p->passes_eye = glm::length(crossing) < 16 * p->eye_move;
	};
	const auto transform_uncached = [&](point_t *p) {
		pose_depths(p);
		m_view->transform_point(p);
		free_cam_point(p, rear, world);
	};
#if !defined(__ANDROID__) || defined(M1_ALWAYS_FRAME_TIMINGS)
	// Scope view-space coordinates to this object invocation; keep each point's
	// projection and clipping state in its original, separate storage.
	struct transformed_vertex {
		std::array<uint32_t, 3> key;
		std::array<float, 3> xyz;
	};
	std::array<transformed_vertex, 64> transformed;
	uint64_t occupied_vertices = 0;
	const bool reuse_vertices = benchmark_vertex_reuse && !(object_polygon & 0x800000) &&
		!effect.point && !eye_from && !m_probing && !m_free_cam && !m_replay_camera_active && !rear;
	const auto transform = [&](point_t *p) {
		if (!reuse_vertices) {
			transform_uncached(p);
			return;
		}
		const std::array key{std::bit_cast<uint32_t>(p->x), std::bit_cast<uint32_t>(p->y),
			std::bit_cast<uint32_t>(p->z)};
		uint32_t hash = key[0] ^ std::rotl(key[1], 11) ^ std::rotl(key[2], 22);
		hash ^= hash >> 16;
		hash *= 0x9e3779b1u;
		const unsigned slot = hash >> 26;
		const uint64_t bit = uint64_t{1} << slot;
		auto &entry = transformed[slot];
		if ((occupied_vertices & bit) && entry.key == key) {
			p->x = entry.xyz[0]; p->y = entry.xyz[1]; p->z = entry.xyz[2];
		} else {
			m_view->transform_point(p);
			entry = {key, {p->x, p->y, p->z}};
			occupied_vertices |= bit;
		}
	};
#else
	const auto &transform = transform_uncached;
#endif
	require_geometry_space(2, 0);
	point_t *old_p0 = m_pointpt++;
	point_t *old_p1 = m_pointpt++;

	old_p0->x = poly_data[poly_adr + 0];
	old_p0->y = poly_data[poly_adr + 1];
	old_p0->z = poly_data[poly_adr + 2];
	old_p1->x = poly_data[poly_adr + 3];
	old_p1->y = poly_data[poly_adr + 4];
	old_p1->z = poly_data[poly_adr + 5];
	if (effect.point) {
		effect.point(old_p0->x, old_p0->y, old_p0->z);
		effect.point(old_p1->x, old_p1->y, old_p1->z);
	}
	transform(old_p0);
	transform(old_p1);

	const auto project = [&](point_t *p) {
		if (p->z > 0)
			m_view->project_point(p);
		else {
			p->s.x = p->s.y = 0; p->fx = p->fy = 0;
		}
	};
	bool old_p0_projected = false, old_p1_projected = false;

	poly_adr += 6;
#if defined(__ANDROID__) && defined(M1_ALWAYS_FRAME_TIMINGS)
	const uint32_t first_face = poly_adr;
#endif

	for (int i = 0; i < size; i++)
	{
		if (poly_adr >= polygon_words) {
			invalid("unterminated object", poly_adr);
			break;
		}
#if 0
		M1_LOG(LOG_TGP, "VIDEO:     %08x (%f, %f, %f) (%f, %f, %f) (%f, %f, %f)\n",
			*(uint32_t *)(poly_data + poly_adr) & ~(0x01800303),
			poly_data[poly_adr + 1], poly_data[poly_adr + 2], poly_data[poly_adr + 3],
			poly_data[poly_adr + 4], poly_data[poly_adr + 5], poly_data[poly_adr + 6],
			poly_data[poly_adr + 7], poly_data[poly_adr + 8], poly_data[poly_adr + 9]);
#endif
		uint32_t flags = *reinterpret_cast<uint32_t*>(poly_data + poly_adr);

		int type = flags & 3;
		if (!type)
			break;

		if (polygon_words - poly_adr < 10) {
			invalid("truncated object polygon", poly_adr);
			break;
		}
		if (flags & 0x00001000)
			tex_adr++;
		if (tex_adr >= 0x100000) {
			invalid("object texture address out of range", poly_adr);
			break;
		}
		// Flags bit 22 selects the second light parameter bank. netmerc uploads
		// two banks (0x00-0x0c organic/terrain, 0x80-0x9e metal) and mixes
		// polygons from both within a single display list; the other games
		// never set the bit. In the Model 2 GEO attribute word this same bit
		// is the top bit of the texture parameter index.
		int lightmode = ((flags >> 17) & 15) | ((flags & 0x00400000) ? 0x80 : 0);

		require_geometry_space(2, 0);
		point_t *p0 = m_pointpt++;
		point_t *p1 = m_pointpt++;

		glm::vec3 vn(poly_data[poly_adr + 1], poly_data[poly_adr + 2], poly_data[poly_adr + 3]);
		p0->x = poly_data[poly_adr + 4];
		p0->y = poly_data[poly_adr + 5];
		p0->z = poly_data[poly_adr + 6];
		p1->x = poly_data[poly_adr + 7];
		p1->y = poly_data[poly_adr + 8];
		p1->z = poly_data[poly_adr + 9];
		if (effect.normal) effect.normal(vn.x, vn.y, vn.z);
		if (effect.point) {
			effect.point(p0->x, p0->y, p0->z);
			effect.point(p1->x, p1->y, p1->z);
		}
		const glm::vec3 vn_model = vn;
		if (effect.lightmode >= 0) lightmode = effect.lightmode;

		int link = (flags >> 8) & 3;

		transform(p0);

		if (type == 2) {
			// This triangle duplicates the first vertex. Keep separate storage for later clipping.
			*p1 = *p0;
		} else {
			transform(p1);
		}

#if 0
		if (dump) {
			M1_LOG(LOG_TGP, "VIDEO:     %08x (%f, %f, %f) (%f, %f, %f)\n",
				*(uint32_t *)(poly_data + poly_adr),
				p0->x, p0->y, p0->z,
				p1->x, p1->y, p1->z);
		}
#endif

		quad_t cquad;
		cquad.foreground = foreground;
		cquad.motion_world = m_motion_enabled && m_motion_world_pass && !foreground && !rear &&
			!occlusion_group && m_video->motion_world(owner);
		cquad.occlusion_group = occlusion_group;
		int appearance = 0;
		int clip_level = 0;
		unsigned clip_out = 0;
		bool projected = false;
		game::surface_effects surface{0};
		const auto surface_of = [&](uint16_t material) {
			game::surface_effects result{effect.material ? effect.material(material) : material};
			if (effect.surface && !foreground)
				effect.surface(i, flags, {vn_model.x, vn_model.y, vn_model.z}, m_rt_collect, result);
			return result;
		};
#if defined(__ANDROID__) && defined(M1_ALWAYS_FRAME_TIMINGS)
		unsigned lighting_evaluations = 0;
#endif

		if (!link)
			goto next;

		cquad.p[0] = old_p1;
		cquad.p[1] = old_p0;
		cquad.p[2] = p0;
		cquad.p[3] = p1;
		if (extra_check && eye_through(cquad)) { m_extra_crossed = true; extra_check = false; }
		if (m_probing) goto next;
		surface = surface_of(tex_adr >= 0x40000 ? m_tgp_ram[tex_adr - 0x40000] : 0);

		if (m_rt_collect && effect.raytrace && surface.raytrace && !foreground && !(flags & 0x00002000)) {
			const auto point = [](const point_t *p) { return glm::vec3(p->x, p->y, p->z); };
			glm::vec3 a = point(cquad.p[0]), b = point(cquad.p[1]);
			glm::vec3 c = point(cquad.p[2]), d = point(cquad.p[3]);
			if (surface.reflection_decal) {
				glm::vec3 normal = glm::cross(b - a, c - a);
				if (glm::dot(normal, normal) < 1e-12f) normal = glm::cross(c - a, d - a);
				const float length = glm::length(normal);
				if (std::isfinite(length) && length > 1e-6f) {
					if (glm::dot(normal, -a) < 0) normal = -normal;
					// Lift only the traced decal, so the road cannot hide its coplanar paint.
					const glm::vec3 offset = normal * (0.002f / length);
					a += offset; b += offset; c += offset; d += offset;
				}
			}
			cquad.rt_source = uint32_t(m_rt_triangles.size() / 2);
			uint32_t rt_colour = 0;
			if (rt_reflections_enabled() && tex_adr >= 0x40000) {
				const uint16_t rt_pen = surface.material & 0x3ff;
				const int raw = m_paletteram16[0x1000 | rt_pen];
				rt_colour = uint32_t(pal5bit(raw & 31) << 16) |
					uint32_t(pal5bit((raw >> 5) & 31) << 8) | uint32_t(pal5bit((raw >> 10) & 31));
				switch (surface.reflection) {
					case game::reflection_surface::water: cquad.rt_reflection = RT_WATER; break;
					case game::reflection_surface::paint: cquad.rt_reflection = RT_CAR; break;
					case game::reflection_surface::none: break;
				}
				if (cquad.rt_reflection && surface.reflection_normal) {
					const auto &n = *surface.reflection_normal;
					cquad.rt_reflection_normal = {n[0], n[1], n[2]};
					m_view->transform_vector(cquad.rt_reflection_normal);
				}
			}
			const bool single_sided = !(flags & 0x00004000);
			const uint32_t group = surface.emissive_cluster ? emissive_group : UINT32_MAX;
			m_rt_triangles.push_back({a, b, c, cquad.rt_source, rt_colour, single_sided, surface.reflection_decal, surface.emissive, group});
			m_rt_triangles.push_back({a, c, d, cquad.rt_source, rt_colour, single_sided, surface.reflection_decal, surface.emissive, group});
		}

		if (!(flags & 0x00004000) && view_determinant(old_p1, old_p0, p0) > 0)
			goto next;

		switch ((flags >> 10) & 3)
		{
			case 0:
				cquad.z = old_z;
				break;
			case 1:
				cquad.z = old_z = min4f(old_p1->z, old_p0->z, p0->z, p1->z);
				break;
			case 2:
				cquad.z = old_z = max4f(old_p1->z, old_p0->z, p0->z, p1->z);
				break;
			case 3:
			default:
				cquad.z = 0.0;
				break;
		}
		if (surface.depth_bias != 0) {
			// Bias only the drawn face, leaving the inherited flat-depth register intact.
			glm::vec3 offset = glm::normalize(vn_model) * surface.depth_bias;
			m_view->transform_vector(offset);
			cquad.z -= std::copysign(glm::length(offset), surface.depth_bias);
		}
		if (surface.hidden) goto next;

		if (eye_from) {
			float move = 0;
			for (const point_t *p : cquad.p) if (p->passes_eye) move = std::max(move, p->eye_move);
			if (move > 0 && std::max(glm::distance(glm::vec3(cquad.p[0]->x, cquad.p[0]->y, cquad.p[0]->z), glm::vec3(cquad.p[2]->x, cquad.p[2]->y, cquad.p[2]->z)),
				glm::distance(glm::vec3(cquad.p[1]->x, cquad.p[1]->y, cquad.p[1]->z), glm::vec3(cquad.p[3]->x, cquad.p[3]->y, cquad.p[3]->z))) < move)
				goto next;
		}
		if (bounds) {
			// Preserve the sort-depth update above even when no pixels can survive clipping.
			if (clipped_object) goto next;
			unsigned clipped = 15;
			unsigned crossing = 0;
			for (const point_t *p : cquad.p) {
				unsigned code = 0;
				if (p->x < p->z * m_view->a_left) code |= 1;
				if (p->x > p->z * m_view->a_right) code |= 2;
				if (p->y > p->z * m_view->a_bottom) code |= 4;
				if (p->y < p->z * m_view->a_top) code |= 8;
				clipped &= code;
				crossing |= code;
			}
			if (clipped) goto next;
			if (!crossing) clip_level = 4;
		}
		if (colours && size_t(i) < colours->size() && (*colours)[i] != UINT32_MAX)
			cquad.col = (*colours)[i];
		else {
			if (effect.polygon) {
				appearance = effect.polygon(i);
				if (appearance < 0) goto next;
			}
			// bits [11:10] of the tile word select a colour mode: bit 10 marks a
			// flat UI element (radar blips, HUD text) drawn unlit, and mode 01
			// additionally blinks by rotating the BGR channels on alternate frames.
			if (tex_adr < 0x40000) {
				invalid("object texture address out of range", poly_adr);
				break;
			}
			uint16_t tex_data = surface.material;
			if (unset_pen && m_tgp_ram[tex_adr - 0x40000] == 0xffff)
				tex_data = surface_of(uint16_t(0xfc00 | unset_pen)).material;
			// Unlit materials use full intensity; an interpolated face only needs its two endpoint shades.
			int lumval = 255, lum_from = -1, lum_to = -1;
			if (!(tex_data & 0x400)) {
				if (early_face_rejection && !colours && !open && !effect.colour) {
					clip_out = fclip_classify(clip_level, cquad);
					if (clip_out == 15) goto next;
				}
				auto lum_of = [&](glm::vec3 n, glm::vec3 light) {
#if defined(__ANDROID__) && defined(M1_ALWAYS_FRAME_TIMINGS)
					if (benchmark_face_lighting) ++lighting_evaluations;
#endif
					float dif = glm::dot(n, light);
					float spec = compute_specular(n, light, dif, lightmode);
					float ln = m_view->lightparams[lightmode].a + m_view->lightparams[lightmode].d * std::max(0.0f, dif) + spec;
					return int(255.0f * std::min(1.0f, ln));
				};
				if (m_shade_from && m_alpha < 1) {
					auto turned = [&](const float *t) {
						const glm::vec3 r1(t[0], t[3], t[6]), r2(t[1], t[4], t[7]), r3(t[2], t[5], t[8]);
						return glm::normalize(glm::vec3(glm::dot(vn_model, r1), glm::dot(vn_model, r2), glm::dot(vn_model, r3)));
					};
					const glm::vec3 light_from = m_shade_light[3] > 0 ? glm::vec3(m_shade_light[0], m_shade_light[1], m_shade_light[2]) : m_view->light;
					lum_from = lum_of(turned(m_shade_from), light_from);
					if (lum_from >= 0)
						lum_to = lum_of(turned(m_shade_to), m_view->light);
				}
				if (lum_from < 0) {
					m_view->transform_vector(vn);
					lumval = lum_of(glm::normalize(vn), m_view->light);
				}
			}
			int color = m_paletteram16[0x1000 | (tex_data & 0x3ff)];
			int r = (color >> 0x0) & 0x1f;
			int g = (color >> 0x5) & 0x1f;
			int b = (color >> 0xA) & 0x1f;
			if (((tex_data >> 10) & 3) == 1 && (m_screen->frame_number() & 1))
			{
				// rotate b -> g -> r -> b
				int tmp = b;
				b = r;
				r = g;
				g = tmp;
			}

			if (effect.colour) effect.colour(poly_adr, appearance, r, g, b);
			auto colour_of = [&](int lum) {
				lum >>= 2; //there must be a luma translation table somewhere
				if (lum > 0x3f)
					lum = 0x3f;
				else if (lum < 0)
					lum = 0;

				const int rr = (m_color_xlat[(r << 8) | lum | 0x0] >> 3) & 0x1f;
				const int gg = (m_color_xlat[(g << 8) | lum | 0x2000] >> 3) & 0x1f;
				const int bb = (m_color_xlat[(b << 8) | lum | 0x4000] >> 3) & 0x1f;
				return uint32_t(pal5bit(rr) << 16) | (pal5bit(gg) << 8) | (pal5bit(bb) << 0);
			};
			if (lum_from >= 0) {
				const uint32_t c0 = colour_of(lum_from), c1 = colour_of(lum_to);
				uint32_t c = 0;
				for (int sh = 0; sh <= 16; sh += 8) {
					const float v0 = float((c0 >> sh) & 0xff), v1 = float((c1 >> sh) & 0xff);
					c |= uint32_t(std::lround(v0 + (v1 - v0) * m_alpha)) << sh;
				}
				cquad.col = c;
			} else
				cquad.col = colour_of(lumval);
			if (colours) {
				if (size_t(i) >= colours->size()) colours->resize(i + 1, UINT32_MAX);
				(*colours)[i] = cquad.col;
			}
		}
		if (m_object_fade < 1) {
			uint32_t c = cquad.col & ~0xffffffu;
			for (int sh = 0; sh <= 16; sh += 8)
				c |= uint32_t(std::lround(float((cquad.col >> sh) & 0xff) * m_object_fade)) << sh;
			cquad.col = c;
		}
		if (cquad.rt_source != UINT32_MAX && rt_reflections_enabled()) {
			m_rt_triangles[cquad.rt_source * 2].color = uint32_t(cquad.col);
			m_rt_triangles[cquad.rt_source * 2 + 1].color = uint32_t(cquad.col);
		}

		if (open) top_colours.push_back({ uint32_t(i), uint32_t(cquad.col) });
		if (flags & 0x00002000)
			cquad.col |= MOIRE;

		// Early rejection only uses view-space coordinates. A skipped face can still
		// supply either vertex to the next face, so carry projection state with each link.
		if (!old_p0_projected) project(old_p0);
		if (!old_p1_projected) project(old_p1);
		old_p0_projected = old_p1_projected = true;
		project(p0);
		if (type == 2) {
			p1->xx = p0->xx; p1->yy = p0->yy;
			p1->fx = p0->fx; p1->fy = p0->fy;
			p1->s = p0->s;
		} else {
			project(p1);
		}
		projected = true;
		{
#if defined(__ANDROID__) && defined(M1_ALWAYS_FRAME_TIMINGS)
		const auto before_clip = m_quadpt;
#endif
		fclip_push_quad(clip_level, cquad, clip_out);
#if defined(__ANDROID__) && defined(M1_ALWAYS_FRAME_TIMINGS)
		if (lighting_evaluations) {
			auto &counts = *benchmark_face_lighting;
			++counts.lit;
			counts.evaluations += lighting_evaluations;
			if (m_quadpt == before_clip) {
				++counts.rejected;
				counts.rejected_evaluations += lighting_evaluations;
				static constexpr auto planes = std::array{fclip_isc_bottom, fclip_isc_top, fclip_isc_left, fclip_isc_right};
				bool crossing = false;
				for (const auto outside : planes) {
					int n = 0;
					for (auto *p : cquad.p) n += outside(m_view.get(), p);
					if (n == 4) {
						++counts.shared_plane;
						counts.before_crossing += !crossing;
						break;
					}
					crossing |= n != 0;
				}
			}
		}
#endif
		}

	next:
		poly_adr += 10;
		switch (link) {
			case 0:
			case 2:
				old_p0 = p0;
				old_p1 = p1;
				old_p0_projected = old_p1_projected = projected;
				break;
			case 1:
				old_p1 = p0;
				old_p1_projected = projected;
				break;
			case 3:
				old_p0 = p1;
				old_p0_projected = projected;
				break;
		}
	}
#if defined(__ANDROID__) && defined(M1_ALWAYS_FRAME_TIMINGS)
	// Each completed face advances the ROM cursor even when it emits no geometry.
	if (counts) counts->faces += (poly_adr - first_face) / 10;
#endif
	if (open) {
		const auto view_of = [&](glm::vec3 m) {
			point_t p;
			p.x = m.x, p.y = m.y, p.z = m.z;
			m_view->transform_point(&p);
			free_cam_point(&p, rear, world);
			return glm::vec3(p.x, p.y, p.z);
		};
		const glm::vec3 origin = view_of(glm::vec3(0));
		const float scale = glm::length(view_of(glm::vec3(1, 0, 0)) - origin);
		const uint32_t object = m_seen_objects++;
		if (glm::length(origin) <= step_reach * scale)
		for (const open_edge &e : *open) {
			int64_t col = -1;
			for (const auto &t : top_colours) if (t.first == e.face) col = t.second;
			const glm::vec3 up = view_of(-e.n) - origin;   // (the models' normals point into them: a top's, down)
			m_seen_edges.push_back({ view_of(e.a), view_of(e.b), view_of(e.centre), glm::normalize(up), open_slack * scale, col, object, e.face, foreground });
		}
	}
	if (pin_object) {
		m_view->viewx = original_viewx;
		m_view->recompute_frustum();
	}
}


int model1::push_direct(int list_offset) {
	uint32_t tex_adr = readi(list_offset + 2);
	point_t *const first_point = m_pointpt;
	quad_t *const first_quad = m_quadpt;
	//  v1      = readi(list_offset+2+2);
	//  v2      = readi(list_offset+2+10);

	require_geometry_space(2, 0);
	point_t *old_p0 = m_pointpt++;
	point_t *old_p1 = m_pointpt++;

	old_p0->x = readf(list_offset + 2 + 4);
	old_p0->y = readf(list_offset + 2 + 6);
	old_p0->z = readf(list_offset + 2 + 8);
	old_p1->x = readf(list_offset + 2 + 12);
	old_p1->y = readf(list_offset + 2 + 14);
	old_p1->z = readf(list_offset + 2 + 16);

	M1_LOG(LOG_TGP, "VIDEOD start direct\n");
	M1_LOG(LOG_TGP, "VIDEOD (%f, %f, %f) (%f, %f, %f)\n",
		old_p0->x, old_p0->y, old_p0->z,
		old_p1->x, old_p1->y, old_p1->z);

	// Direct (2D-projected) polys are screen-space: project_point_direct only
	// offsets x/y by the viewport centre and ignores z, so project every vertex
	// unconditionally.  Guarding on z > 0 and snapping behind-"camera" vertices
	// to (0,0) spawns huge spurious triangles radiating from the screen origin
	// (the bogus red cross over the SWA cockpit once direct polys draw on top).
	m_view->project_point_direct(old_p0);
	m_view->project_point_direct(old_p1);

	list_offset += 18;

#if defined(__ANDROID__) && defined(M1_ALWAYS_FRAME_TIMINGS)
	uint64_t direct_faces = 0;
#endif
	for (;;) {
		uint32_t flags = readi(list_offset + 2);

		int type = flags & 3;
		if (!type)
			break;

#if defined(__ANDROID__) && defined(M1_ALWAYS_FRAME_TIMINGS)
		++direct_faces;
#endif
		if (flags & 0x00001000)
			tex_adr++;

		// list+2+2 is luminosity
		// list+2+4 is 0?
		// list+2+12 is z?

		require_geometry_space(2, 1);
		point_t *p0 = m_pointpt++;
		point_t *p1 = m_pointpt++;

		uint32_t lum = readi(list_offset + 2 + 2);
		//      v1    = readi(list_offset+2+4);

		float z = 0;
		if (type == 2)
		{
			p0->x = readf(list_offset + 2 + 6);
			p0->y = readf(list_offset + 2 + 8);
			p0->z = readf(list_offset + 2 + 10);
			z = p0->z;
			M1_LOG(LOG_TGP, "VIDEOD %08x %08x (%f, %f, %f)\n",
				flags, lum,
				p0->x, p0->y, p0->z);
			*p1 = *p0;
			list_offset += 12;
		}
		else
		{
			p0->x = readf(list_offset + 2 + 6);
			p0->y = readf(list_offset + 2 + 8);
			p0->z = readf(list_offset + 2 + 10);
			p1->x = readf(list_offset + 2 + 14);
			p1->y = readf(list_offset + 2 + 16);
			p1->z = readf(list_offset + 2 + 18);
			z = readf(list_offset + 2 + 12);
			M1_LOG(LOG_TGP, "VIDEOD %08x %08x (%f, %f, %f) (%f, %f, %f)\n",
				flags, lum,
				p0->x, p0->y, p0->z,
				p1->x, p1->y, p1->z);
			list_offset += 20;
		}

		int link = (flags >> 8) & 3;

		//m_view->transform_point(p0);
		//m_view->transform_point(p1);
		m_view->project_point_direct(p0);
		m_view->project_point_direct(p1);

		if (old_p0 && old_p1)
			M1_LOG(LOG_TGP, "VIDEOD:     %08x (%d, %d) (%d, %d) (%d, %d) (%d, %d)\n",
				flags,
				old_p0->s.x, old_p0->s.y,
				old_p1->s.x, old_p1->s.y,
				p0->s.x, p0->s.y,
				p1->s.x, p1->s.y);
		else
			M1_LOG(LOG_TGP, "VIDEOD:     %08x (%d, %d) (%d, %d)\n",
				flags,
				p0->s.x, p0->s.y,
				p1->s.x, p1->s.y);

		quad_t cquad;
		if (!link)
			goto next;

		cquad.p[0] = old_p1;
		cquad.p[1] = old_p0;
		cquad.p[2] = p0;
		cquad.p[3] = p1;
		cquad.z = z;
		{
			int lumval = ((float)(lum >> 24)) * 2.0f;
			int color = m_paletteram16[0x1000 | (m_tgp_ram[tex_adr - 0x40000] & 0x3ff)];
			int r = (color >> 0x0) & 0x1f;
			int g = (color >> 0x5) & 0x1f;
			int b = (color >> 0xA) & 0x1f;
			lumval >>= 2; //there must be a luma translation table somewhere
			if (lumval > 0x3f) lumval = 0x3f;
			else if (lumval < 0) lumval = 0;
			r = (m_color_xlat[(r << 8) | lumval | 0x0] >> 3) & 0x1f;
			g = (m_color_xlat[(g << 8) | lumval | 0x2000] >> 3) & 0x1f;
			b = (m_color_xlat[(b << 8) | lumval | 0x4000] >> 3) & 0x1f;
			cquad.col = (pal5bit(r) << 16) | (pal5bit(g) << 8) | (pal5bit(b) << 0);
		}
		//cquad.col  = scale_color(m_pens[0x1000|(m_tgp_ram[tex_adr-0x40000] & 0x3ff)],((float) (lum>>24)) / 128.0);
		if (flags & 0x00002000)
		{
			cquad.col |= MOIRE;
			// A moiré (stipple-translucent) direct poly whose flat colour resolves
			// to the transparent texture pen (index 0x1000 -> black) is a "fade
			// toward backdrop" overlay, not a black fill.  Painting the pen
			// literally gives a black/scene checkerboard (the Star Wars Arcade
			// gunner 2nd-viewport overlay); the arcade alternates backdrop/scene.
			// Paint the backdrop pen (palette[0]) so the stipple reads
			// backdrop/scene.
			if ((m_tgp_ram[tex_adr - 0x40000] & 0x3ff) == 0)
				cquad.col = MOIRE | (m_palette->pen(0) & 0xffffff);

			// wingwar's display list carries a constant degenerate moiré record
			// (all four vertices on one point) that the flat-quad filler would
			// paint as a stray dot at the viewport centre; not seen on hardware.
			if (cquad.p[0]->s.x == cquad.p[1]->s.x && cquad.p[1]->s.x == cquad.p[2]->s.x && cquad.p[2]->s.x == cquad.p[3]->s.x &&
				cquad.p[0]->s.y == cquad.p[1]->s.y && cquad.p[1]->s.y == cquad.p[2]->s.y && cquad.p[2]->s.y == cquad.p[3]->s.y)
				goto next;
		}

		// Direct polys are screen-space - project_point_direct only offsets x/y by
		// the viewport centre and ignores z.  fclip_push_quad's frustum clip tests
		// vertices against z-scaled planes (y > z*a_bottom, ...), which for a direct
		// poly with small/zero z collapses every plane onto the origin and culls the
		// whole poly (e.g. the SWA FIGHTER CONTROL console moiré rect, all z = 0).
		// Skip the frustum clip and queue the quad directly; fill_quad still scissors
		// it to the viewport rectangle.
		*m_quadpt++ = cquad;

	next:
		switch (link) {
		case 0:
		case 2:
			old_p0 = p0;
			old_p1 = p1;
			break;
		case 1:
			old_p1 = p0;
			break;
		case 3:
			old_p0 = p1;
			break;
		}
	}
#if defined(__ANDROID__) && defined(M1_ALWAYS_FRAME_TIMINGS)
	if (benchmark_geometry && !m_probing) benchmark_geometry->direct_faces += direct_faces;
#endif
	widen_direct(first_point, first_quad);
	pin_hud_direct(first_point, first_quad);
	list_offset += 4;
	return list_offset;
}

// Each point's group: the points the quads join together (a direct poly's strip).
std::vector<size_t> model1::direct_groups(point_t *points, quad_t *quads) const
{
	const size_t count = size_t(m_pointpt - points);
	std::vector<size_t> parent(count);
	for (size_t i = 0; i < count; i++) parent[i] = i;
	auto root = [&](size_t i) {
		while (parent[i] != i) {
			parent[i] = parent[parent[i]];
			i = parent[i];
		}
		return i;
	};
	for (quad_t *q = quads; q < m_quadpt; q++)
		for (int i = 1; i < 4; i++)
			parent[root(size_t(q->p[i] - points))] = root(size_t(q->p[0] - points));
	for (size_t i = 0; i < count; i++) parent[i] = root(i);
	return parent;
}

void model1::pin_hud_direct(point_t *points, quad_t *quads)
{
	if (!hud_edge_pinning_active()) return;
	const size_t count = size_t(m_pointpt - points);
	const std::vector<size_t> group = direct_groups(points, quads);
	std::vector<float> left(count, float(SCREEN_W)), right(count, 0);
	for (size_t i = 0; i < count; i++) {
		const float x = points[i].fx / m_view->scale - m_view->ext;
		left[group[i]] = std::min(left[group[i]], x);
		right[group[i]] = std::max(right[group[i]], x);
	}
	for (size_t i = 0; i < count; i++)
		pin_hud_point(&points[i], hud_edge_offset(left[group[i]], right[group[i]]));
}

// Widescreen: a direct poly reaching both edges of the arcade's screen covers the whole picture (SWA's
// flash when the player's ship is hit); its points on those edges move out to the wide picture's.
void model1::widen_direct(point_t *points, quad_t *quads)
{
	if (!m_ext || !m_wide_frame || quads == m_quadpt) return;
	const size_t count = size_t(m_pointpt - points);
	const std::vector<size_t> group = direct_groups(points, quads);
	std::vector<float> left(count, float(SCREEN_W)), right(count, 0);
	auto x_of = [&](size_t i) { return points[i].fx / m_view->scale - m_view->ext; };
	for (size_t i = 0; i < count; i++) {
		left[group[i]] = std::min(left[group[i]], x_of(i));
		right[group[i]] = std::max(right[group[i]], x_of(i));
	}
	for (size_t i = 0; i < count; i++) {
		if (left[group[i]] > 0.5f || right[group[i]] < SCREEN_W - 0.5f) continue;
		const float x = x_of(i);
		if (x <= 0.5f) pin_hud_point(&points[i], -m_view->ext);
		else if (x >= SCREEN_W - 0.5f) pin_hud_point(&points[i], m_view->ext);
	}
}

int model1::skip_direct(int list_offset) const
{
	list_offset += 18;

	while (true) {
		uint32_t flags = readi(list_offset + 2);

		int type = flags & 3;
		if (!type)
			break;

		if (type == 2)
			list_offset += 12;
		else
			list_offset += 20;
	}
	list_offset += 4;
	return list_offset;
}

// The objects in the list tgp_render would draw (as index_objects counts them), without drawing
int model1::list_objects()
{
	if ((m_listctl[1] & 0x1f) != 0x1f) return 0;
	set_current_render_list();
	int objects = 0, off = 0;
	for (int guard = 0; guard < 0x10000; guard++) {
		switch (readi(off)) {
		case 0: off += 2; break;
		case 1: case 0x41: objects++; off += 8; break;
		case 2: off = skip_direct(off); break;
		case 3: off += 16; break;
		case 4: off += 6 + (readi(off + 4) + 1) * 2; break;
		case 5: case 6: off += 6 + readi(off + 4) * 2; break;
		case 7: case 8: off += 4; break;
		case 9: case 0xc: off += 6; break;
		case 0xa: off += 8; break;
		case 0xb: off += 26; break;
		default: return objects;
		}
	}
	return objects;
}

void model1::draw_objects(bitmap_rgb32 &bitmap, const rectangle &cliprect)
{
	if (m_probing) {
		m_quadpt = m_quadbase;
		m_pointpt = m_pointbase;
		return;
	}
	if (!m_seen_edges.empty()) {
		if (m_replaying) close_steps();
		else m_seen_edges.clear();
	}
	if (m_quadpt != m_quadbase)
	{
		M1_LOG(LOG_TGP, "VIDEO: sort&draw\n");
		sort_quads();
		draw_quads(bitmap, cliprect);
	}

	next_batch();
}


int model1::draw_direct(bitmap_rgb32 &bitmap, const rectangle &cliprect, int list_offset)
{
	M1_LOG(LOG_TGP, "VIDEO:   draw direct %x\n", readi(list_offset + 2));

	draw_objects(bitmap, cliprect);

	list_offset = push_direct(list_offset);

	unsort_quads();
	draw_quads(bitmap, cliprect);

	next_batch();

	return list_offset;
}

// A batch drawn: its storage taken again for the next, or kept, recorded for the GPU, till the
// picture ends (gpu3d_end), its replay reading the quads and points where they are.
void model1::next_batch()
{
	m_rt_triangles.clear();
	if (m_rec) {
		m_quadbase = m_quadpt;
		m_pointbase = m_pointpt;
	} else {
		m_quadpt = m_quadbase;
		m_pointpt = m_pointbase;
	}
}


void model1::set_current_render_list()
{
	if(!(m_listctl[0] & 4))
		m_listctl[0] = (m_listctl[0] & ~0x40) | (m_listctl[0] & 8 ? 0x40 : 0);
	m_display_list_current = m_listctl[0] & 0x40 ? m_display_list1 : m_display_list0;
}

// The list to show (smooth motion keeps a copy of it to draw from). The name entry flips the
// selection every frame but only ever writes list 1, so every other frame showed list 0's
// long-gone picture: the ring and the fighter flashing. A selected list the game hasn't touched in
// a while, when the other was just written: the other is the picture. (In play the two are written
// in turn and neither is ever more than a few frames old.) Only the picture: the lists' uploads,
// which the game's own maths goes on, are still made from the selected one (tgp_scan).
const uint16_t *model1::picture_list()
{
	set_current_render_list();
	int cur = m_display_list_current == m_display_list1 ? 1 : 0;
	auto age = [&](int b) { return m_list_written[b] == ~0ull ? ~0ull : m_frame - m_list_written[b]; };
	static const bool as_selected = getenv("M1_LIST_AS_SELECTED") != nullptr;   // testing: the old way
	if (!as_selected && age(cur) > 8 && age(cur ^ 1) <= 2) cur ^= 1;
	m_picture_buffer = cur;
	return cur ? m_display_list1 : m_display_list0;
}

int model1::get_list_number()
{
	if(!(m_listctl[0] & 4))
		m_listctl[0] = (m_listctl[0] & ~0x40) | (m_listctl[0] & 8 ? 0x40 : 0);
	return m_listctl[0] & 0x40 ? 0 : 1;
}

void model1::end_frame()
{
	if((m_listctl[0] & 4) && (m_screen->frame_number() & 1))
		m_listctl[0] ^= 0x40;
}

u16 model1::model1_listctl_r(offs_t offset)
{
	if(!offset)
		return m_listctl[0] | 0x30;
	else
		return m_listctl[1];
}

void model1::model1_listctl_w(offs_t offset, u16 data, u16 mem_mask)
{
	COMBINE_DATA(m_listctl + offset);
	M1_LOG(LOG_TGP, "VIDEO: control=%08x\n", (m_listctl[1] << 16) | m_listctl[0]);
}

void model1::model1_paletteram_w(offs_t offset, u16 data, u16 mem_mask)
{
	COMBINE_DATA(&m_paletteram16[offset]);
	u16 const v = m_paletteram16[offset];
	int r = pal5bit((v >> 0) & 0x1f);
	int g = pal5bit((v >> 5) & 0x1f);
	int b = pal5bit((v >> 10) & 0x1f);
	// Bit 15 is an intensity/shade bit, not unused as the plain xBGR_555 decode
	// assumes.  Almost every entry has it set (full brightness); a handful clear
	// it to render dimmed (e.g. Star Wars Arcade's grey menu backdrop pen 0x7777).
	// Halve the channels when it is clear so those pens stop reading too bright.
	if (!BIT(v, 15))
	{
		r >>= 1;
		g >>= 1;
		b >>= 1;
	}
	m_palette->set_pen_color(offset, r, g, b);
}

void model1::view_t::init_translation_matrix()
{
	memset(translation, 0, sizeof(translation));
	translation[0] = 1.0;
	translation[4] = 1.0;
	translation[8] = 1.0;
}

void model1::view_t::set_viewport(float xcenter, float ycenter, float xl, float xr, float yb, float yt)
{
	static const bool log_viewport = getenv("M1_LOG_VIEWPORT") != nullptr;
	if (log_viewport) {
		static std::set<std::array<int, 6>> seen;
		std::array<int, 6> k{int(xcenter), int(ycenter), int(xl), int(xr), int(yb), int(yt)};
		if (seen.insert(k).second)
			fprintf(stderr, "viewport c=(%g,%g) x=%g..%g y=%g..%g\n", xcenter, ycenter, xl, xr, yb, yt);
	}
	xc = xcenter;
	yc = ycenter;
	lx1 = xl;
	lx2 = xr;
	ly1 = yb;
	ly2 = yt;
	// widescreen: a full-width view (the fight) opens out to the sides; smaller windows stay put
	if (ext > 0 && xl <= 1 && xr >= SCREEN_W - 2) {
		lx1 -= ext;
		lx2 += ext;
	}
	// the clip rectangle in render pixels: logical pixel n covers n*scale .. (n+1)*scale-1
	x1 = int((lx1 + ext) * scale);
	x2 = int((lx2 + ext + 1) * scale) - 1;
	y1 = int(ly1 * scale);
	y2 = int((ly2 + 1) * scale) - 1;

	recompute_frustum();
}

void model1::view_t::set_lightparam(int index, float diffuse, float ambient, float specular, int power)
{
	lightparams[index].d = diffuse;
	lightparams[index].a = ambient;
	lightparams[index].s = specular;
	lightparams[index].p = power;
}

void model1::view_t::set_zoom(float x, float y)
{
	zoomx = x;
	zoomy = y;

	recompute_frustum();
}

// MAME normalizes the light vector. Sarah's stage lights the fighters from below (y > 0, the only
// light from below in the game) and pulses it by its length, 0.5 to 1.7 and back every 256 frames,
// with the floor; normalized, that pulse is lost and the undersides stay at one shade. The cabinet
// shows them brighter: kept at its length there (as the Model 2 GEO uses its light vector).
glm::vec3 model1::view_t::light_vector(float x, float y, float z)
{
	const glm::vec3 v(x, y, z);
	return y > 0 ? v : glm::normalize(v);
}

void model1::view_t::set_light_direction(float x, float y, float z)
{
	light = light_vector(x, y, z);
}

void model1::view_t::set_translation_matrix(const float *mat)
{
	for (int i = 0; i < 12; i++)
	{
		translation[i] = mat[i];
	}
}

void model1::view_t::set_view_translation(float x, float y)
{
	viewx = x;
	viewy = y;

	recompute_frustum();
}



void model1::update_rear_view_origin()
{
	m_rear_view_origin = {};
	m_rear_view_up = {0, 1, 0};
	if (!rear_view()) return;
	if (m_replaying) {
		const auto &slots = m_logic[m_replay_older ? 0 : 1].slots;
		for (size_t i = 0; i < slots.size(); i++) {
			const auto &part = slots[i];
			if (!part.rear_view_pivot) continue;
			float blended[12];
			m_replay_slot = int(i);
			const float *mat = smooth_matrix(0, blended) ? blended : part.mat;
			std::copy_n(mat + 9, 3, m_rear_view_origin.begin());
			m_rear_view_up = glm::normalize(glm::vec3(mat[3], mat[4], mat[5]));
			m_replay_slot = 0;
			m_shade_from = m_shade_to = m_shade_light = nullptr;
			break;
		}
	} else {
		const int buffer = m_display_list_current == m_display_list1 ? 1 : 0;
		if (const auto offset = m_list_rear_target[buffer]) {
			for (int i = 0; i < 3; i++)
				m_rear_view_origin[i] = readf(*offset + 20 + i * 2);
			m_rear_view_up = glm::normalize(glm::vec3(readf(*offset + 8), readf(*offset + 10), readf(*offset + 12)));
		}
	}
}

namespace {
void compose_transform(const float *parent, const float *pose, float *out)
{
	for (int c = 0; c < 3; c++)
		for (int r = 0; r < 3; r++)
			out[c * 3 + r] = parent[r] * pose[c * 3] +
				parent[3 + r] * pose[c * 3 + 1] + parent[6 + r] * pose[c * 3 + 2];
	for (int r = 0; r < 3; r++)
		out[9 + r] = parent[9 + r] + parent[r] * pose[9] +
			parent[3 + r] * pose[10] + parent[6 + r] * pose[11];
}
}

bool model1::replay_scene_ready() const
{
	if ((m_listctl[1] & 0x1f) != 0x1f) return false;
	const int select = m_listctl[0] & 4 ? 0x40 : 8;
	const int buffer = m_listctl[0] & select ? 1 : 0;
	return m_list_replay_camera_target[buffer].has_value() &&
		!m_list_replay_camera_rigs[buffer].empty();
}

std::vector<uint32_t> model1::replay_camera_targets() const
{
	std::vector<uint32_t> owners;
	const auto &slots = m_logic[1].slots;
	for (const auto &part : slots) {
		if (part.screen_space || part.above_hud) continue;
		if (part.replay_camera_target || (m_gameplay.replay_camera_anchor_model &&
			std::any_of(part.polys.begin(), part.polys.end(), [&](uint32_t polygon) {
				return m_gameplay.replay_camera_anchor_model(part.owner, polygon);
			}))) owners.push_back(part.owner);
		if (m_gameplay.replay_camera_anchor_model)
			for (const auto &object : part.extra)
				if (object.transform && m_gameplay.replay_camera_anchor_model(object.owner, object.polygon))
					owners.push_back(object.owner);
	}
	if (m_gameplay.replay_camera_anchor_model)
		for (const auto &rig : m_logic[1].replay_camera_rigs)
			if (rig.anchor && m_gameplay.replay_camera_anchor_model(rig.owner, rig.polygon))
				owners.push_back(rig.owner);
	std::sort(owners.begin(), owners.end());
	owners.erase(std::unique(owners.begin(), owners.end()), owners.end());
	return owners;
}

const game::replay_camera_rig *model1::replay_camera_rig(uint32_t owner) const
{
	const auto &rigs = m_logic[1].replay_camera_rigs;
	const auto rig = std::find_if(rigs.begin(), rigs.end(), [&](const auto &r) { return r.owner == owner; });
	return rig == rigs.end() ? nullptr : &*rig;
}

bool model1::replay_camera_anchor(uint32_t owner, std::array<float, 12> &anchor, bool model_only)
{
	const auto &slots = m_logic[m_replaying && m_replay_older ? 0 : 1].slots;
	const int saved_slot = m_replay_slot;
	for (size_t i = 0; i < slots.size(); ++i) {
		const auto &part = slots[i];
		if (part.screen_space || part.above_hud) continue;
		const auto model = std::find_if(part.polys.begin(), part.polys.end(), [&](uint32_t polygon) {
			return part.owner == owner && m_gameplay.replay_camera_anchor_model &&
				m_gameplay.replay_camera_anchor_model(part.owner, polygon);
		});
		m_replay_slot = int(i);
		if (part.owner == owner && ((!model_only && part.replay_camera_target) || model != part.polys.end())) {
			if (!m_replaying || !smooth_matrix(model == part.polys.end() ? 0 : *model, anchor.data()))
				std::copy_n(part.mat, 12, anchor.begin());
			m_replay_slot = saved_slot;
			m_shade_from = m_shade_to = m_shade_light = nullptr;
			return true;
		}
		for (size_t n = 0; n < part.extra.size(); ++n) {
			const auto &object = part.extra[n];
			if (object.owner != owner || !object.transform || !m_gameplay.replay_camera_anchor_model ||
				!m_gameplay.replay_camera_anchor_model(owner, object.polygon)) continue;
			float parent[12], local[12];
			if (!m_replaying || !smooth_matrix(object.polygon, parent)) std::copy_n(part.mat, 12, parent);
			if (m_replaying) smooth_extra(n, *object.transform, local);
			else std::copy_n(object.transform->data(), 12, local);
			compose_transform(parent, local, anchor.data());
			m_replay_slot = saved_slot;
			m_shade_from = m_shade_to = m_shade_light = nullptr;
			return true;
		}
	}
	m_replay_slot = saved_slot;
	m_shade_from = m_shade_to = m_shade_light = nullptr;
	return false;
}

void model1::update_replay_camera()
{
	m_replay_camera_active = false;
	m_replay_camera_available.store(false, std::memory_order_relaxed);
	m_replay_camera_sky_shift = {};
	m_replay_camera_sky_scroll.reset();
	m_replay_camera_zoom.reset();
	m_replay_camera_missing_model.reset();
	if (!m_regions.replay_presentation || !m_replay_camera || m_free_cam) return;
	if (m_replaying) m_display_list_current = m_logic[m_replay_older ? 0 : 1].list.data();
	else {
		if ((m_listctl[1] & 0x1f) != 0x1f) return;
		set_current_render_list();
	}
	std::array<float, 12> anchor{};
	uint32_t owner = m_replay_camera->owner;
	const bool model_only = m_replay_camera->cockpit || m_replay_camera->native_view;
	bool found = false;
	if (m_replay_camera->owner) found = replay_camera_anchor(m_replay_camera->owner, anchor, model_only);
	else if (m_replaying) {
		const auto &slots = m_logic[m_replay_older ? 0 : 1].slots;
		for (size_t i = 0; i < slots.size(); i++) {
			const auto &part = slots[i];
			if (!part.replay_camera_target) continue;
			owner = part.owner;
			m_replay_slot = int(i);
			if (!smooth_matrix(0, anchor.data())) std::copy_n(part.mat, 12, anchor.begin());
			m_replay_slot = 0;
			m_shade_from = m_shade_to = m_shade_light = nullptr;
			found = true;
			// The tagged player target can be the offset external driver, not the car body.
			if (model_only) found = replay_camera_anchor(part.owner, anchor, true);
			break;
		}
	} else {
		const int buffer = m_display_list_current == m_display_list1 ? 1 : 0;
		if (const auto offset = m_list_replay_camera_target[buffer]) {
			for (int i = 0; i < 12; i++) anchor[i] = readf(*offset + 2 + i * 2);
			found = true;
			const auto &owners = m_list_owner[buffer];
			if (*offset < owners.size()) owner = owners[*offset];
			if (model_only) {
				found = *offset < owners.size() && replay_camera_anchor(owners[*offset], anchor, true);
			}
		}
	}
	const int buffer = m_display_list_current == m_display_list1 ? 1 : 0;
	const auto &rigs = m_replaying ? m_logic[m_replay_older ? 0 : 1].replay_camera_rigs :
		m_list_replay_camera_rigs[buffer];
	const auto rig = std::find_if(rigs.begin(), rigs.end(), [&](const auto &r) { return r.owner == owner; });
	if (m_replay_camera->native_view && rig == rigs.end()) return;
	if (!found && m_replay_camera->native_view && rig->anchor) {
		anchor = *rig->anchor;
		m_replay_camera_missing_model = game::render_object{rig->texture, rig->polygon, 0, owner, anchor};
		found = true;
	}
	if (!found) return; // Menus and transitions have no tracked car.
	auto pose = m_replay_camera->pose;
	if (rear_view()) {
		pose.yaw += 3.14159265358979323846f;
		if (!m_replay_camera->cockpit) {
			pose.position[0] = -pose.position[0];
			pose.position[2] = -pose.position[2];
		}
	}
	const float cy = std::cos(pose.yaw), sy = std::sin(pose.yaw);
	const float cp = std::cos(pose.pitch), sp = std::sin(pose.pitch);
	glm::mat3 desired(cy, -sp * sy, cp * sy, 0, cp, sp, -sy, -sp * cy, cp * cy);
	const glm::vec3 eye(pose.position[0], pose.position[1], pose.position[2]);
	glm::vec3 target = -desired * eye;
	std::optional<glm::mat3> world_turn;
	if (m_replay_camera->native_view) {
		const int view = m_replay_camera->view + (rear_view() ? game::replay_camera_rig::VIEW_COUNT : 0);
		auto matrix = rig->views[view];
		auto sky = rig->sky_scroll[view];
		auto zoom = rig->zoom[view];
		if (m_replaying && !m_replay_older && !m_blend_cut) {
			const auto &previous = m_logic[0].replay_camera_rigs;
			const auto older = std::find_if(previous.begin(), previous.end(), [&](const auto &r) { return r.owner == owner; });
			if (older != previous.end()) {
				if (m_replay_camera_missing_model && older->anchor) {
					for (size_t i = 0; i < anchor.size(); ++i)
						anchor[i] = (*older->anchor)[i] + (anchor[i] - (*older->anchor)[i]) * m_alpha;
					m_replay_camera_missing_model->transform = anchor;
				}
				if (older->cut[view] == rig->cut[view]) {
					for (size_t i = 0; i < matrix.size(); ++i)
						matrix[i] = older->views[view][i] + (matrix[i] - older->views[view][i]) * m_alpha;
					// Interpolating model-to-view rotations mixes the car's turn into the
					// camera's, shearing static scenery. Interpolate the eye's own rotation.
					if (m_replay_world_turn && older->eye_turns && rig->eye_turns) {
						const auto rotation = [](const std::array<float, 9> &t) {
							return glm::mat3(t[0], t[1], t[2], t[3], t[4], t[5], t[6], t[7], t[8]);
						};
						const glm::mat3 from = rotation((*older->eye_turns)[view]), to = rotation((*rig->eye_turns)[view]);
						const glm::quat eye_turn = glm::slerp(glm::normalize(glm::quat_cast(from)),
							glm::normalize(glm::quat_cast(to)), m_alpha);
						world_turn = glm::mat3_cast(eye_turn) * glm::transpose(rotation(*m_replay_world_turn));
					}
					float yaw = sky[0] - older->sky_scroll[view][0];
					yaw -= 2048 * std::round(yaw / 2048);
					sky[0] = older->sky_scroll[view][0] + yaw * m_alpha;
					sky[1] = older->sky_scroll[view][1] + (sky[1] - older->sky_scroll[view][1]) * m_alpha;
					for (size_t i = 0; i < zoom.size(); ++i)
						zoom[i] = older->zoom[view][i] + (zoom[i] - older->zoom[view][i]) * m_alpha;
				}
			}
		}
		desired = glm::mat3(matrix[0], matrix[1], matrix[2], matrix[3], matrix[4], matrix[5],
			matrix[6], matrix[7], matrix[8]);
		target = glm::vec3(matrix[9], matrix[10], matrix[11]);
		if (!m_replay_camera->owner && m_replay_camera->view < 4 && m_frame &&
			m_sky_hist[(m_frame - 1) % SKY_HIST].frame == int(m_frame) - 1 &&
			m_sky_hist[(m_frame - 1) % SKY_HIST].replay_sky) {
			float dx = 0, dy = 0;
			smooth_sky_shift(dx, dy, m_replay_camera->view);
			float correction = float(m_tiles.tile_r(0x5002) & 0x1ff) - dx - sky[0];
			correction -= 512 * std::round(correction / 512);
			sky[0] += correction;
			sky[1] = float(m_tiles.tile_r(0x5006) & 0x3ff) + dy;
		}
		m_replay_camera_sky_scroll = sky;
		if (zoom[0] > 0 && zoom[1] > 0) m_replay_camera_zoom = zoom;
	}
	const glm::mat3 basis(anchor[0], anchor[1], anchor[2], anchor[3], anchor[4], anchor[5],
		anchor[6], anchor[7], anchor[8]);
	const float determinant = glm::determinant(basis);
	if (!std::all_of(anchor.begin(), anchor.end(), [](float v) { return std::isfinite(v); }) ||
		!std::isfinite(determinant) || std::fabs(determinant) < 1e-12f) {
		fprintf(stderr, "Replay camera: invalid car matrix\n");
		return;
	}
	const glm::mat3 turn = world_turn ? *world_turn : desired * glm::inverse(basis);
	const glm::vec3 translation = target - turn * glm::vec3(anchor[9], anchor[10], anchor[11]);
	for (int r = 0; r < 3; r++) {
		for (int c = 0; c < 3; c++) m_replay_camera_matrix[r * 3 + c] = turn[c][r];
		m_replay_camera_matrix[9 + r] = translation[r];
	}
	m_replay_camera_sky_shift = {
		std::atan2(-turn[2][0], turn[0][0]) * (2048.0f / 6.283185307179586f),
		-256.0f * turn[2][1]
	};
	m_replay_camera_active = true;
	m_replay_camera_available.store(true, std::memory_order_relaxed);
}

void model1::tgp_render(bitmap_rgb32 &bitmap, const rectangle &cliprect, render_pass pass)
{
	android_frame_trace trace(m_probing ? nullptr : "M1 3D display list");
	if (pass == RENDER_BELOW_HUD && !m_probing) {
		m_rt_scene_index = 0;
		if (!rt_shadows_enabled() && !rt_reflections_enabled()) m_rt_scenes.clear();
	}
	m_render_done = 1;
	if (m_replaying || (m_listctl[1] & 0x1f) == 0x1f)
	{
		// smooth motion draws the kept list (model1_interp.cpp)
		if (m_replaying) { m_display_list_current = m_logic[m_replay_older ? 0 : 1].list.data(); m_replay_slot = 0; }
		else set_current_render_list();
		if (m_motion_enabled && !m_replaying) {
			const int buffer = m_display_list_current == m_display_list1 ? 1 : 0;
			m_motion_camera_valid = m_list_has_camera[buffer];
			if (m_motion_camera_valid) m_motion_camera = motion_blur::camera(m_list_camera[buffer].data());
		}
		update_rear_view_origin();
		if (m_regions.replay_presentation) update_replay_camera();
		M1_LOG(LOG_TGP, "VIDEO: render list %d\n", get_list_number());

		m_view->init_translation_matrix();
		float old_z = 0;
		uint32_t owner = 0;
		if (m_gameplay.render_begin && !m_probing) m_gameplay.render_begin();
		struct render_scope {
			std::function<void()> &end;
			bool probing;
			~render_scope() { if (end && !probing) end(); }
		} scope{m_gameplay.render_end, m_probing};

		int list_offset = 0;
		projection_view viewport{};
		bool hud_view = false, hud_viewport = false;
		std::optional<std::array<float, 2>> zoom;
		auto apply_zoom = [&] {
			if (!zoom) return;
			float x = (*zoom)[0], y = (*zoom)[1];
			smooth_zoom(viewport, x, y);
			if (m_replay_camera_active && m_replay_camera_zoom && !hud_view && !hud_viewport) {
				x = (*m_replay_camera_zoom)[0];
				y = (*m_replay_camera_zoom)[1];
			}
			m_view->set_zoom(x * 4, y * 4);
		};
		bool retained_drawn = false, missing_model_drawn = false;
		for (;;) {
			int type = readi(list_offset + 0);
			m_rt_collect = (rt_shadows_enabled() || rt_reflections_enabled()) &&
				pass == RENDER_BELOW_HUD && !hud_view && !hud_viewport && !m_probing;
			m_motion_world_pass = pass == RENDER_BELOW_HUD && !hud_view && !hud_viewport && !m_probing;

			switch (type)
			{
			case 0:
				list_offset += 2;
				break;
			case 1:
				// command 0x01 = object drawn below the cat1 HUD tilemaps
				if (pass == RENDER_BELOW_HUD) {
					if (!missing_model_drawn && !hud_view && !hud_viewport &&
						m_replay_camera_active && m_replay_camera_missing_model) {
						const auto &model = *m_replay_camera_missing_model;
						std::array<float, 12> current;
						std::copy_n(m_view->translation, 12, current.begin());
						m_view->set_translation_matrix(model.transform->data());
						const auto *from = m_shade_from, *to = m_shade_to, *light = m_shade_light;
						m_shade_from = m_shade_to = m_shade_light = nullptr;
						push_object(model.texture, model.polygon, model.size, old_z, model.owner);
						m_view->set_translation_matrix(current.data());
						m_shade_from = from; m_shade_to = to; m_shade_light = light;
						missing_model_drawn = true;
					}
					quad_t *const first_quad = m_quadpt;
					struct stamp_t { model1 *m; quad_t *from; uint32_t adr; ~stamp_t() { for (quad_t *q = from; q < m->m_quadpt; q++) q->obj = adr; } }
						stamp{ this, first_quad, readi(list_offset + 4) };
					float blended[12], current[12];
					if (m_replaying && smooth_matrix(readi(list_offset + 4), blended)) {
						memcpy(current, m_view->translation, sizeof current);
						m_view->set_translation_matrix(blended);
						push_object(readi(list_offset + 2), readi(list_offset + 4), readi(list_offset + 6), old_z, owner, nullptr, rear_view() && !hud_view && !hud_viewport, !hud_view && !hud_viewport);
						m_view->set_translation_matrix(current);
						m_shade_from = m_shade_to = m_shade_light = nullptr;
					} else
						push_object(readi(list_offset + 2), readi(list_offset + 4), readi(list_offset + 6), old_z, owner, nullptr, rear_view() && !hud_view && !hud_viewport, !hud_view && !hud_viewport);
				}
				list_offset += 8;
				break;
			case 0x41:
				// command 0x41 = object drawn above the HUD (e.g. SWA radar blips)
				if (!m_free_cam && !m_regions.replay_presentation) {
					m_above_hud_seen = true;
					if (pass == RENDER_ABOVE_HUD)
						push_object(readi(list_offset + 2), readi(list_offset + 4), readi(list_offset + 6), old_z, owner, nullptr, false, false);
				}
				list_offset += 8;
				break;
			case 2:
			{
				// direct (2D-projected) polys; push them in the below-HUD pass so
				// they share the per-viewport z-sort with the 0x01 objects
				if (pass == RENDER_BELOW_HUD && !(m_regions.replay_presentation && (hud_view || hud_viewport)))
					list_offset = push_direct(list_offset);
				else
					list_offset = skip_direct(list_offset);
				break;
			}
			case 3:
			{
				for (int i = 0; i < 6; i++) viewport[i] = uint32_t(readi(list_offset + 4 + 2 * i));
				M1_LOG(LOG_TGP, "VIDEO:   viewport (%d, %d, %d, %d, %d, %d, %d)\n",
					readi(list_offset + 2),
					readi16(list_offset + 4), readi16(list_offset + 6), readi16(list_offset + 8),
					readi16(list_offset + 10), readi16(list_offset + 12), readi16(list_offset + 14));

				draw_objects(bitmap, cliprect);

				float xc = readi16(list_offset + 4);
				float yc = 383 - (readi16(list_offset + 6) - 39);
				float x1 = readi16(list_offset + 8);
				float y2 = 383 - (readi16(list_offset + 10) - 39);
				float x2 = readi16(list_offset + 12);
				float y1 = 383 - (readi16(list_offset + 14) - 39);

				hud_viewport = std::any_of(m_video->edge_viewports.begin(), m_video->edge_viewports.end(),
					[&](const auto &view) { return xc == view.x && yc == view.y; });
				const float offset = hud_view_offset(xc, yc, true);
				m_view->set_viewport(xc + offset, yc, x1 + offset, x2 + offset, y1, y2);
				apply_zoom();

				list_offset += 16;
				break;
			}
			case 4:
			{
				int adr = readi(list_offset + 2);
				int len = readi(list_offset + 4) + 1;
				M1_LOG(LOG_TGP, "ZVIDEO:   color write, adr=%x, len=%x\n", adr, len);
				for (int i = 0; i < len && !m_replaying; i++)   // (a kept copy's: made already, at its vblank)
				{
					m_tgp_ram[adr - 0x40000 + i] = readi16(list_offset + 6 + 2 * i);
				}
				list_offset += 6 + len * 2;
				break;
			}
			case 5:
			{
				int adr = readi(list_offset + 2);
				int len = readi(list_offset + 4);
				for (int i = 0; i < len && !m_replaying; i++)   // (a kept copy's: made already, at its vblank)
				{
					m_poly_ram[adr - 0x800000 + i] = readi(list_offset + 2 * i + 6);
				}
				list_offset += 6 + len * 2;
				break;
			}
			case 6:
			{
				int adr = readi(list_offset + 2);
				int len = readi(list_offset + 4);
				M1_LOG(LOG_TGP, "VIDEO:   upload data, adr=%x, len=%x\n", adr, len);
				for (int i = 0; i < len; i++)
				{
					int v = readi(list_offset + 6 + i * 2);
					float diffuse = (float(v & 0xff)) / 255.0f;
					float ambient = (float((v >> 8) & 0xff)) / 255.0f;
					float specular = (float((v >> 16) & 0xff)) / 255.0f;
					int power = (v >> 24) & 0xff;
					m_view->set_lightparam(i + adr, diffuse, ambient, specular, power);
				}
				list_offset += 6 + len * 2;
				break;
			}
			case 7:
				// Mode word, as in the Model 2 GEO command 7: bit 0 enables the
				// specular term (netmerc toggles it mid-list, on for the enemy
				// mechs and off for terrain/cockpit); bit 1 tracks the display
				// list double buffer parity.
				M1_LOG(LOG_TGP, "VIDEO:   mode word (%d)\n", readi(list_offset + 2));
				m_view->spec_enable = BIT(readi(list_offset + 2), 0);
				list_offset += 4;
				break;
			case 8:
				M1_LOG(LOG_TGP, "VIDEO:   select mode %08x\n", readi(list_offset + 2));
				list_offset += 4;
				break;
			case 9:
				M1_LOG(LOG_TGP, "VIDEO:   zoom (%f, %f)\n", readf(list_offset + 2), readf(list_offset + 4));
				zoom = {readf(list_offset + 2), readf(list_offset + 4)};
				apply_zoom();
				list_offset += 6;
				break;
			case 0xa:
				M1_LOG(LOG_TGP, "VIDEO:   light vector (%f, %f, %f)\n", readf(list_offset + 2), readf(list_offset + 4), readf(list_offset + 6));
				m_view->set_light_direction(readf(list_offset + 2), readf(list_offset + 4), readf(list_offset + 6));
				list_offset += 8;
				break;
			case 0xb:
			{
				M1_LOG(LOG_TGP, "VIDEO:   matrix (%f, %f, %f, %f, %f, %f, %f, %f, %f, %f, %f, %f)\n",
					readf(list_offset + 2), readf(list_offset + 4), readf(list_offset + 6),
					readf(list_offset + 8), readf(list_offset + 10), readf(list_offset + 12),
					readf(list_offset + 14), readf(list_offset + 16), readf(list_offset + 18),
					readf(list_offset + 20), readf(list_offset + 22), readf(list_offset + 24));
				float mat[12];
				for (int i = 0; i < 12; i++)
				{
					mat[i] = readf(list_offset + 2 + 2 * i);
				}
				m_view->set_translation_matrix(mat);
				if (m_replaying) m_replay_slot++;
				owner = 0;
				if (m_replaying) {
					const auto &slots = m_logic[m_replay_older ? 0 : 1].slots;
					if (m_replay_slot >= 0 && size_t(m_replay_slot) < slots.size()) owner = slots[m_replay_slot].owner;
				} else {
					const int buffer = m_display_list_current == m_display_list1 ? 1 : 0;
					if (!m_list_owner[buffer].empty()) owner = m_list_owner[buffer][list_offset & 0x7fff];
				}
				if (m_replaying && pass == RENDER_BELOW_HUD && !retained_drawn) {
					const auto &slots = m_logic[m_replay_older ? 0 : 1].slots;
					if (m_replay_slot >= 0 && size_t(m_replay_slot) < slots.size() && slots[m_replay_slot].visibility) {
						retained_drawn = true;
						const int saved_slot = m_replay_slot;
						const auto saved_light = m_view->light;
						float retained_z = old_z;
						for (size_t i = 0; i < slots.size(); i++) {
							const auto &part = slots[i];
							if (!part.retained) continue;
							m_replay_slot = int(i);
							if (part.has_light) m_view->light = glm::vec3(part.light[0], part.light[1], part.light[2]);
							for (const auto &object : part.objects) {
								float blended[12];
								m_view->set_translation_matrix(smooth_matrix(object.polygon, blended) ? blended : part.mat);
								quad_t *first = m_quadpt;
								push_object(object.texture, object.polygon, object.size, retained_z, part.owner, nullptr,
									rear_view() && !part.screen_space, !part.screen_space);
								for (quad_t *q = first; q < m_quadpt; q++) q->obj = object.polygon;
								m_shade_from = m_shade_to = m_shade_light = nullptr;
							}
						}
						m_replay_slot = saved_slot;
						m_view->light = saved_light;
						m_view->set_translation_matrix(mat);
					}
				}
				if (pass == RENDER_BELOW_HUD) {
					const std::vector<game::render_object> *extra = nullptr;
					if (m_replaying) {
						const auto &slots = m_logic[m_replay_older ? 0 : 1].slots;
						if (m_replay_slot >= 0 && size_t(m_replay_slot) < slots.size()) extra = &slots[m_replay_slot].extra;
					} else {
						const int buffer = m_display_list_current == m_display_list1 ? 1 : 0;
						if (auto it = m_list_extra[buffer].find(list_offset); it != m_list_extra[buffer].end()) extra = &it->second;
					}
					float extra_z = old_z;
					m_extra_colours.clear();   // light, palette and smooth shading stay fixed within this batch
					if (extra)
						for (size_t n = 0; n < extra->size(); n++) {
							const auto &object = (*extra)[n];
							float blended[12];
							float shade_from[12], shade_to[12];
							const auto saved_light = m_view->light;
							float object_light[4];
							if (m_replaying && smooth_matrix(object.polygon, blended)) m_view->set_translation_matrix(blended);
							if (object.transform) {
								float local[12];
								smooth_extra(n, *object.transform, local);
								compose_transform(m_view->translation, local, blended);
								if (m_shade_from && m_shade_to) {
									const float *previous = object.transform->data();
									if (size_t(m_replay_slot) < m_extra_pair.size() && n < m_extra_pair[m_replay_slot].size() &&
										m_extra_pair[m_replay_slot][n] >= 0)
										previous = (*m_extra_from[m_replay_slot])[m_extra_pair[m_replay_slot][n]].transform->data();
									compose_transform(m_shade_from, previous, shade_from);
									compose_transform(m_shade_to, object.transform->data(), shade_to);
									m_shade_from = shade_from;
									m_shade_to = shade_to;
								}
								m_view->set_translation_matrix(blended);
							}
							const game::render_object *previous = nullptr;
							if (m_shade_from && size_t(m_replay_slot) < m_extra_pair.size() &&
								n < m_extra_pair[m_replay_slot].size() && m_extra_pair[m_replay_slot][n] >= 0)
								previous = &(*m_extra_from[m_replay_slot])[m_extra_pair[m_replay_slot][n]];
							const bool object_lighting = object.light || (previous && previous->light);
							if (object_lighting && object.bounds) m_extra_colours.clear();
							if (object.light) {
								const auto &light = *object.light;
								m_view->set_light_direction(light[0], light[1], light[2]);
							}
							if (object_lighting && m_shade_from) {
								glm::vec3 previous_light = m_view->light;
								if (previous && previous->light) {
									const auto &l = *previous->light;
									previous_light = view_t::light_vector(l[0], l[1], l[2]);
								} else if (previous && m_shade_light && m_shade_light[3] > 0)
									previous_light = glm::vec3(m_shade_light[0], m_shade_light[1], m_shade_light[2]);
								object_light[0] = previous_light.x; object_light[1] = previous_light.y;
								object_light[2] = previous_light.z; object_light[3] = 1;
								m_shade_light = object_light;
							}
							quad_t *first = m_quadpt;
							m_object_fade = object.fade;
							push_object(object.texture, object.polygon, object.size, extra_z, object.owner ? object.owner : owner,
								object.bounds ? &*object.bounds : nullptr, rear_view() && !hud_view && !hud_viewport, !hud_view && !hud_viewport);
							m_object_fade = 1;
							for (quad_t *q = first; q < m_quadpt; q++) q->obj = object.polygon;
							if (object_lighting && object.bounds) m_extra_colours.clear();
							m_view->light = saved_light;
							m_view->set_translation_matrix(mat);
							m_shade_from = m_shade_to = m_shade_light = nullptr;
						}
				}
				list_offset += 26;
				break;
			}
			case 0xc:
				M1_LOG(LOG_TGP, "VIDEO:   trans (%f, %f)\n", readf(list_offset + 2), readf(list_offset + 4));
				{
					const float x = readf(list_offset + 2), y = readf(list_offset + 4);
					hud_view = std::any_of(m_video->edge_views.begin(), m_video->edge_views.end(),
						[&](const auto &view) { return x == view.x && y == view.y; });
					viewport[6] = uint32_t(readi(list_offset + 2));
					viewport[7] = uint32_t(readi(list_offset + 4));
					m_view->set_view_translation(x + hud_view_offset(x, y), y);
					apply_zoom();
				}
				list_offset += 6;
				break;
			case 0xf:
				//case -1:
				goto end;
			default:
				M1_LOG(LOG_TGP, "VIDEO:   unknown type %d\n", type);
				goto end;
			}
		}
	end:
		draw_objects(bitmap, cliprect);
		m_rt_collect = false;
	}
	if (pass == RENDER_BELOW_HUD && !m_probing && m_rt_scenes.size() > m_rt_scene_index)
		m_rt_scenes.erase(m_rt_scenes.begin() + m_rt_scene_index, m_rt_scenes.end());
}


void model1::tgp_scan()
{
#if 0
	if (machine().input().code_pressed_once(KEYCODE_F)) {
		FILE *fp;
		fp = fopen("tgp-ram.bin", "w+b");
		if (fp) {
			fwrite(m_tgp_ram, (0x100000 - 0x40000) * 2, 1, fp);
			fclose(fp);
		}
		exit(0);
	}
#endif
	if (!m_render_done && (m_listctl[1] & 0x1f) == 0x1f)
	{
		set_current_render_list();
		// Skip everything but the data uploads
		M1_LOG(LOG_TGP, "VIDEO: scan list %d\n", get_list_number());

		int list_offset = 0;
		for (;;)
		{
			int type = readi(list_offset + 0);
			switch (type) {
				case 0:
					list_offset += 2;
					break;
				case 1:
				case 0x41:
					list_offset += 8;
					break;
				case 2:
					list_offset = skip_direct(list_offset);

					break;
				case 3:
					list_offset += 16;
					break;
				case 4:
				{
					int adr = readi(list_offset + 2);
					int len = readi(list_offset + 4) + 1;
					M1_LOG(LOG_TGP, "ZVIDEO:   scan color write, adr=%x, len=%x\n", adr, len);
					for (int i = 0; i<len; i++)
					{
						m_tgp_ram[adr - 0x40000 + i] = readi16(list_offset + 6 + 2 * i);
					}
					list_offset += 6 + len * 2;
					break;
				}
				case 5:
				{
					int adr = readi(list_offset + 2);
					int len = readi(list_offset + 4);
					for (int i = 0; i < len; i++)
					{
						m_poly_ram[adr - 0x800000 + i] = readi(list_offset + 2 * i + 6);
					}
					list_offset += 6 + len * 2;
					break;
				}
				case 6:
				{
					int adr = readi(list_offset + 2);
					int len = readi(list_offset + 4);
					//M1_LOG(LOG_TGP, "VIDEO:   upload data, adr=%x, len=%x\n", adr, len);
					for (int i = 0; i<len; i++)
					{
						int v = readi(list_offset + 6 + i * 2);
						m_view->lightparams[i + adr].d = (float(v & 0xff)) / 255.0f;
						m_view->lightparams[i + adr].a = (float((v >> 8) & 0xff)) / 255.0f;
						m_view->lightparams[i + adr].s = (float((v >> 16) & 0xff)) / 255.0f;
						m_view->lightparams[i + adr].p = (v >> 24) & 0xff;
						//M1_LOG(LOG_TGP, "         %02X\n",v);
					}
					list_offset += 6 + len * 2;
					break;
				}
				case 7:
					list_offset += 4;
					break;
				case 8:
					list_offset += 4;
					break;
				case 9:
					list_offset += 6;
					break;
				case 0xa:
					list_offset += 8;
					break;
				case 0xb:
					list_offset += 26;
					break;
				case 0xc:
					list_offset += 6;
					break;
				case 0xf:
				case -1:
					goto end;
				default:
					M1_LOG(LOG_TGP, "VIDEO:   unknown type %d\n", type);
					goto end;
			}
		}
	end:
		;
	}
	m_render_done = 0;
}

void model1::video_start()
{
	m_view = std::make_unique<view_t>();

	m_poly_ram = make_unique_clear<uint32_t[]>(0x400000);
	m_tgp_ram = make_unique_clear<uint16_t[]>(0x100000-0x40000);
	m_pointdb = std::make_unique<point_t[]>(GEOMETRY_POINTS);
	m_quaddb  = std::make_unique<quad_t[]>(GEOMETRY_QUADS);
	m_quadind = make_unique_clear<quad_t *[]>(GEOMETRY_QUADS);
	m_overlay_stride = m_bitmap.width();   // the overlay buffers: made when first needed

	m_pointpt = &m_pointdb[0];
	m_quadpt = &m_quaddb[0];
	m_pointbase = m_pointpt;
	m_quadbase = m_quadpt;
	m_listctl[0] = m_listctl[1] = 0;

}

static bool overlay_blocked(uint32_t argb)
{
	constexpr int feature_level = 8;
	return argb != model1::KEY && (((argb >> 16) & 0xff) > feature_level ||
		((argb >> 8) & 0xff) > feature_level || (argb & 0xff) > feature_level);
}

// Only cat1 HUD features can mask the above-HUD pass. Sampling the whole picture
// also masks SWA's name-entry letters with the photograph in the cat0 backdrop.
void model1::build_overlay_mask(bitmap_rgb32 &bitmap, const rectangle &cliprect)
{
	parts_composite(m_top, m_top_key, m_top_gen, { 7, 5, 3, 1 });
	if (!m_overlay_block) {
		m_overlay_block = std::make_unique<uint8_t[]>(size_t(bitmap.width()) * bitmap.height());
		m_overlay_hud_snapshot = std::make_unique<uint32_t[]>(size_t(bitmap.width()) * bitmap.height());
	}
	parallel_rows(cliprect.max_y - cliprect.min_y + 1, [&](int begin, int end) {
		for (int y = cliprect.min_y + begin; y < cliprect.min_y + end; y++) {
			const uint32_t *const hud = &m_top.pix(y / m_scale);
			for (int x = cliprect.min_x; x <= cliprect.max_x; x++) {
				int i = y * m_overlay_stride + x;
				m_overlay_block[i] = overlay_blocked(hud[x / m_scale]);
				m_overlay_hud_snapshot[i] = bitmap.pix(y, x);
			}
		}
	});
}

void model1::add_overlay_parts(const rectangle &cliprect)
{
	android_frame_trace trace("M1 overlay mask");
	const int x0 = std::max(cliprect.min_x, m_overlay_bounds.min_x);
	const int x1 = std::min(cliprect.max_x, m_overlay_bounds.max_x);
	const int y0 = std::max(cliprect.min_y, m_overlay_bounds.min_y);
	const int y1 = std::min(cliprect.max_y, m_overlay_bounds.max_y);
	if (x0 <= x1 && y0 <= y1) parallel_rows(y1 - y0 + 1, [&](int begin, int end) {
		for (int y = y0 + begin; y < y0 + end; y++) {
			const uint32_t *hud = &m_top.pix(y / m_scale);
			uint32_t *dst = &m_overlay.pix(y);
			for (int x = x0; x <= x1; x++)
				if (overlay_blocked(hud[x / m_scale])) dst[x] = KEY;
		}
	});
	m_parts->img[TEX_OVERLAY] = { m_overlay.data(), m_overlay.width(), m_overlay.height(),
		size_t(m_overlay.width()), ++m_overlay_gen };
	gpu_op o;
	o.tex = TEX_OVERLAY;
	o.sw = o.dw = float(m_overlay.width());
	o.sh = o.dh = float(m_overlay.height());
	m_parts->ops.push_back(o);
}

// Restore the bright HUD features over the above-HUD blip pass, so blips only
// remain where the HUD pixel was transparent / near-black.
void model1::apply_overlay_stencil(bitmap_rgb32 &bitmap, const rectangle &cliprect)
{
	parallel_rows(cliprect.max_y - cliprect.min_y + 1, [&](int begin, int end) {
		for (int y = cliprect.min_y + begin; y < cliprect.min_y + end; y++) {
			uint32_t *const dst = &bitmap.pix(y);
			for (int x = cliprect.min_x; x <= cliprect.max_x; x++) {
				int i = y * m_overlay_stride + x;
				if (m_overlay_block[i])
					dst[x] = m_overlay_hud_snapshot[i];
			}
		}
	});
}

void model1::screen_vblank_model1(int state)
{
	// on rising edge
	if (state)
	{
		tgp_scan();
		end_frame();
		M1_LOG(LOG_TGP, "TGP: vsync\n");
	}
}

// ---- the 3D on the GPU (src/gpu/gpu3d.h) ----

// draw_quads in GPU mode: the list as it would be drawn, recorded (and kept, to be drawn by the CPU
// if the GPU can't)
void model1::record_quads(view_t *view, int count)
{
	android_frame_trace trace("M1 3D record");
#if defined(__ANDROID__) && defined(M1_ALWAYS_FRAME_TIMINGS)
	const size_t spans_before = m_rec_spans.size();
	const auto rows_before = m_rec_rows;
#endif
	const uint64_t t0 = trace_ns();
	static const bool no_depth = getenv("M1_NO_SHADOW_DEPTH") != nullptr;
	const bool depth = s_hd_raster && s_moire_blend && !no_depth && m_video->scenery_polys_end;
	const uint32_t batch = uint32_t(m_rec_batches.size());
	m_rec_batches.push_back({ view->x1, view->x2, view->y1, view->y2, m_rec_quads.size(), size_t(count) });
	std::optional<model1_raytrace::bvh> temporary_scene;
	model1_raytrace::bvh *scene = nullptr;
	glm::vec3 light(0);
	if (m_rec_rt) {
		light = rt_light(view);
		m_rec_batches.back().rt_light = light;
		gpu3d_rt_batch data{};
		data.light[0] = light.x; data.light[1] = light.y; data.light[2] = light.z;
		data.node_base = uint32_t(m_rec_rt_nodes.size());
		data.triangle_base = uint32_t(m_rec_rt_triangles.size());
		const auto lights = model1_raytrace::local_lights(m_rt_triangles);
		data.local_light_count = uint32_t(lights.size());
		for (size_t i = 0; i < lights.size(); i++) {
			data.local_lights[i] = {{lights[i].position.x, lights[i].position.y, lights[i].position.z},
				lights[i].source, lights[i].intensity};
		}
		const bool needs_scene = rt_shadows_enabled() ||
			std::any_of(m_quadind.get(), m_quadind.get() + count, [](const quad_t *q) {
				return q->rt_reflection && q->rt_source != UINT32_MAX && !(q->col & MOIRE);
			});
		if (needs_scene && !m_rt_triangles.empty()) {
			m_rec_batches.back().rt_triangles = m_rt_triangles;
			scene = &rt_scene(temporary_scene);
			scene->append_gpu(m_rec_rt_nodes, m_rec_rt_triangles);
			data.node_count = uint32_t(m_rec_rt_nodes.size()) - data.node_base;
		}
		m_rec_rt_batches.push_back(data);
	}
	m_rec_quads.insert(m_rec_quads.end(), m_quadind.get(), m_quadind.get() + count);
	// Depth order visits quads and their points scattered across the picture's storage: fetch a
	// quad ahead, and its points once its pointers are in.
	constexpr int quad_ahead = 16, points_ahead = 8;
	for (int i = 0; i < count; i++) {
		if (i + quad_ahead < count) __builtin_prefetch(m_quadind[i + quad_ahead]);
		if (i + points_ahead < count)
			for (const point_t *p : m_quadind[i + points_ahead]->p) {
				__builtin_prefetch(p);
				__builtin_prefetch(reinterpret_cast<const char *>(p + 1) - 1);
			}
		const quad_t &q = *m_quadind[i];
		if (m_rec_bad || view->y2 < view->y1) continue;
		int color = q.col;
		if (color < 0) color = -1 - color;
		// a wireframe line (two distinct vertices, as fill_quad tells): its pixels worked out here, as
		// draw_wireframe_line plots them, each a span
		{
			const int ax = q.p[0]->s.x, ay = q.p[0]->s.y;
			int bx = ax, by = ay, ndist = 1;
			for (int k = 1; k < 4 && ndist < 3; k++) {
				const int vx = q.p[k]->s.x, vy = q.p[k]->s.y;
				if (vx == ax && vy == ay) continue;
				if (ndist == 1) { bx = vx; by = vy; ndist = 2; }
				else if (vx != bx || vy != by) ndist = 3;
			}
			if (ndist == 2) {
				gpu3d_poly g;
				g.flags = G3_LINE | ((color & MOIRE) ? G3_CHECKER : 0);
				g.colour = uint32_t(color & ~MOIRE);
				g.batch = batch;
				const uint32_t idx = uint32_t(m_rec_polys.size());
				const size_t from = m_rec_spans.size();
				// A row's run of the line's pixels, one span: the GPU fills a span's pixels (a moiré
				// line's every other one, by G3_CHECKER) as it did the pixels one by one
				const int step = (color & MOIRE) ? 2 : 1;
				line_pixels(rectangle(view->x1, view->x2, view->y1, view->y2), m_bitmap_rec_w, m_bitmap_rec_h, ax, ay, bx, by, (color & MOIRE) != 0,
							[&](int x, int y) {
								if (m_rec_spans.size() > from) {
									gpu3d_span &s = m_rec_spans.back();
									if (s.y == y && x == s.xb + step) { s.xb = x; return; }
									if (s.y == y && x == s.xa - step) { s.xa = x; return; }
								}
								m_rec_spans.push_back({ idx, y, x, x });
								m_rec_y0 = std::min(m_rec_y0, y); m_rec_y1 = std::max(m_rec_y1, y);
							});
				if (m_rec_spans.size() == from) continue;
				m_rec_polys.push_back(g);
				if (m_motion_enabled) m_motion_polys.emplace_back();
				if (m_rec_rt) m_rec_rt_indices.push_back(UINT32_MAX);
				continue;
			}
		}
		gpu3d_poly g;
		g.cx0 = view->x1; g.cx1 = view->x2; g.cy0 = view->y1; g.cy1 = view->y2;
		g.batch = batch;
		const bool mshadow = depth && model_shadow(q);
		if (mshadow) g.flags |= G3_MODEL_SHADOW | G3_SHADOW;
		else if (color & MOIRE) g.flags |= s_moire_blend ? G3_SHADOW : G3_CHECKER;
		if (scenery_model(q.obj)) g.flags |= G3_SCENERY;
		g.colour = (g.flags & G3_CHECKER) ? uint32_t(color) & 0xffffff : uint32_t(color);
		const uint32_t idx = uint32_t(m_rec_polys.size());
		int ya, yb;
		if (s_hd_raster) {
			bool ok = true;
			for (int k = 0; k < 4; k++) {
				g.x[k] = q.p[k]->fx; g.y[k] = q.p[k]->fy;
				ok = ok && std::fabs(g.x[k]) < 1e7f && std::fabs(g.y[k]) < 1e7f;   // (NaN fails too)
			}
			if (!ok) { if (!m_rec_bad && getenv("M1_LOG_GPU3D")) fprintf(stderr, "gpu3d: a vertex out of range (frame %llu, obj %06x: %g,%g %g,%g %g,%g %g,%g)\n", (unsigned long long)m_frame, q.obj, g.x[0], g.y[0], g.x[1], g.y[1], g.x[2], g.y[2], g.x[3], g.y[3]); m_rec_bad = true; continue; }
			const float ymin = std::min({ g.y[0], g.y[1], g.y[2], g.y[3] }), ymax = std::max({ g.y[0], g.y[1], g.y[2], g.y[3] });
			ya = std::max(view->y1, int(std::ceil(ymin - 0.5f)));
			yb = std::min(view->y2, int(std::ceil(ymax - 0.5f)) - 1);
			if (yb < ya) continue;
			g.flags |= G3_ROWS;
			g.y0 = ya; g.rows = yb - ya + 1;
			g.span0 = 2 * m_rec_rows;
			m_rec_rows += uint32_t(g.rows);
		} else {
			// 1x: the rasterizer's spans (fill_quad), kept
			const size_t from = m_rec_spans.size();
			static bitmap_rgb32 none;
			t_sink = &m_rec_spans; t_sink_poly = idx;
			fill_quad(none, view, q);
			t_sink = nullptr;
			if (m_rec_spans.size() == from) continue;
			ya = 1 << 30; yb = -1;
			for (size_t k = from; k < m_rec_spans.size(); k++) { ya = std::min(ya, m_rec_spans[k].y); yb = std::max(yb, m_rec_spans[k].y); }
		}
		m_rec_y0 = std::min(m_rec_y0, ya); m_rec_y1 = std::max(m_rec_y1, yb);
		if (g.flags & G3_SHADOW) { m_rec_m0 = std::min(m_rec_m0, ya); m_rec_m1 = std::max(m_rec_m1, yb); }
		m_rec_polys.push_back(g);
		if (m_motion_enabled) {
			gpu3d_motion_poly motion;
			const glm::vec4 projection(view->zoomx * view->scale, -view->zoomy * view->scale,
				(view->xc + view->viewx + view->ext) * view->scale, (view->yc - view->viewy) * view->scale);
			if (q.motion_world && !(color & MOIRE)) {
				if (m_motion_projection != projection) {
					m_motion_history.reset();
					m_motion_projection = projection;
				}
				motion.enabled = m_motion_camera_valid;
				for (int k = 0; k < 4; k++) {
					const auto &p = *q.p[k];
					motion.screen[k][0] = p.fx; motion.screen[k][1] = p.fy;
					if (p.z <= 0 || !std::isfinite(p.z)) motion.enabled = 0;
					motion.inverse_z[k] = p.z > 0 ? 1 / p.z : 0;
				}
			}
			m_motion_polys.push_back(motion);
		}
		if (m_rec_rt) {
			uint32_t receiver_index = UINT32_MAX;
			if (scene && q.rt_source != UINT32_MAX && !(q.col & MOIRE) &&
				(rt_shadows_enabled() || q.rt_reflection)) {
				std::array<glm::vec3, 4> points;
				std::array<glm::vec2, 4> screen;
				for (int k = 0; k < 4; k++) {
					points[k] = {q.p[k]->x, q.p[k]->y, q.p[k]->z};
					screen[k] = {q.p[k]->fx, q.p[k]->fy};
				}
				receiver_index = uint32_t(m_rec_rt_receivers.size());
				m_rec_rt_receivers.push_back(model1_raytrace::receiver(points, screen, light, q.rt_source, q.rt_reflection_normal).gpu_data(
					batch, (rt_shadows_enabled() ? RT_SHADOW : 0) | q.rt_reflection,
					m_rec_rt_batches[batch].local_light_count != 0));
			}
			m_rec_rt_indices.push_back(receiver_index);
		}
	}
#if defined(__ANDROID__) && defined(M1_ALWAYS_FRAME_TIMINGS)
	if (benchmark_geometry && !m_probing) {
		benchmark_geometry->spans += m_rec_spans.size() - spans_before;
		benchmark_geometry->rows += m_rec_rows - rows_before;
	}
#endif
	m_rec_ms += (trace_ns() - t0) / 1e6;
}

void model1::gpu3d_begin(const bitmap_rgb32 &bitmap)
{
	m_rt_scene_index = 0;
	m_bitmap_rec_w = bitmap.width(); m_bitmap_rec_h = bitmap.height();
	m_rec = true;
	m_rec_rt = rt_gpu_enabled();
	m_rec_bad = bool(m_gameplay.wireframe);
	m_rec_batches.clear(); m_rec_quads.clear(); m_rec_polys.clear(); m_rec_spans.clear();
	m_motion_polys.clear();
	if (!m_replaying) m_motion_camera_valid = false;
	m_rec_rt_indices.clear(); m_rec_rt_receivers.clear(); m_rec_rt_batches.clear(); m_rec_rt_nodes.clear(); m_rec_rt_triangles.clear();
	m_quadpt = m_quadbase = m_quaddb.get();
	m_pointpt = m_pointbase = m_pointdb.get();
	m_rec_rows = 0;
	m_rec_y0 = m_rec_m0 = 1 << 30;
	m_rec_y1 = m_rec_m1 = -1;
	m_rec_ms = 0;
}

// The recording drawn by the CPU, as draw_quads would have
void model1::rec_replay(bitmap_rgb32 &bitmap)
{
	m_rt_scene_index = 0;
	view_t *view = m_view.get();
	const int sx1 = view->x1, sx2 = view->x2, sy1 = view->y1, sy2 = view->y2;
	for (const rec_batch &b : m_rec_batches) {
		view->x1 = b.x1; view->x2 = b.x2; view->y1 = b.y1; view->y2 = b.y2;
		std::copy_n(m_rec_quads.begin() + b.first, b.count, m_quadind.get());
		if (m_rec_rt) m_rt_triangles = b.rt_triangles;
		raster_quads(bitmap, view, int(b.count), m_rec_rt ? &b.rt_light : nullptr);
	}
	if (m_rec_rt) m_rt_triangles.clear();
	view->x1 = sx1; view->x2 = sx2; view->y1 = sy1; view->y2 = sy2;
}

void model1::gpu3d_end(bitmap_rgb32 &bitmap)
{
	android_frame_trace trace("M1 3D draw submission");
	m_rec = false;
	struct rewind {   // (the picture's batches, kept for the replay, let go)
		model1 &m;
		~rewind() { m.m_rec_quads.clear(); m.m_quadpt = m.m_quadbase = m.m_quaddb.get(); m.m_pointpt = m.m_pointbase = m.m_pointdb.get(); }
	} rewind_{*this};
	const uint64_t t0 = trace_ns();
	bool ok = true;
	double gms = 0;
	const bool verify = m_gpu3d_verify > 0 && !m_rec_bad && m_rec_polys.size() >= 200 && (m_g3.pictures % 60) == 0;
	const bool check = verify || (m_gpu3d_check > 0 && !m_rec_bad && (m_g3.pictures % uint64_t(m_gpu3d_check)) == 0);
	if (check) {   // (tests: the picture before the 3D, for the CPU's)
		if (m_check_cpu.width() != bitmap.width() || m_check_cpu.height() != bitmap.height()) m_check_cpu.allocate(bitmap.width(), bitmap.height());
		memcpy(m_check_cpu.data(), bitmap.data(), size_t(bitmap.width()) * bitmap.height() * 4);
	}
	// Put together in parts on the 3D's own device: straight into the host's texture, nothing back
	// (but a picture checked against the CPU's, or Low's smoothing done by the CPU, which reads the
	// 3D's pixels, as before; the host's GPU does it after: set_gpu_edge). A failure there: the
	// usual way from now on.
	if ((!m_rec_rt || m_gpu3d->supports_raytrace_targets()) && m_g3_target && m_parts && !check && !m_rec_bad && (!m_edge_aa || m_gpu_edge) && !m_rec_polys.empty()) {
		const int t = m_g3_next;
		const gpu3d_raytrace rt{m_rec_rt_indices.data(), m_rec_rt_receivers.data(), m_rec_rt_receivers.size(),
			m_rec_rt_batches.data(), m_rec_rt_batches.size(), m_rec_rt_nodes.data(), m_rec_rt_nodes.size(),
			m_rec_rt_triangles.data(), m_rec_rt_triangles.size(), m_rt_reflections_half && rt_reflections_enabled(),
			m_rt_shadows_half && rt_shadows_enabled()};
		const bool made = m_gpu3d->make_targets(bitmap.width(), bitmap.height(), G3_TARGETS);
		gpu3d_motion motion;
		if (m_motion_enabled) {
			const double time = (m_replaying ? m_draw_time : double(m_picture_frame)) / 57.5;
			const double elapsed = m_motion_handoff_ns ? double(t0 - m_motion_handoff_ns) / 1e9 : 0;
			if (elapsed > 0.1) m_motion_history.reset();
			const bool valid = m_motion_camera_valid && m_motion_history.advance(m_motion_camera, time,
				bitmap.width(), bitmap.height(), m_motion_view, m_video->camera_cut_distance);
			if (!m_motion_camera_valid) m_motion_history.reset();
			const float strength = motion_blur::radial_strength(motion_blur_strength, m_motion_speed);
			if (valid && strength > 0) {
				motion = {m_motion_polys.data(), m_motion_polys.size(),
					strength,
					float(bitmap.width()) * (motion_blur_strength == 2 ? 0.025f : 0.0125f),
					{m_motion_projection.z, m_motion_projection.w}};
			}
			m_gpu3d->set_motion_blur(valid && strength > 0 ? &motion : nullptr);
		}
		const bool drawn = made && (m_rec_rt
			? m_gpu3d->draw_raytrace_target(m_rec_polys.data(), m_rec_polys.size(), m_rec_spans.data(), m_rec_spans.size(), size_t(m_rec_rows) * 2,
				bitmap.width(), bitmap.height(), m_rec_y0, m_rec_y1, t, rt)
			: m_gpu3d->draw_target(m_rec_polys.data(), m_rec_polys.size(), m_rec_spans.data(), m_rec_spans.size(), size_t(m_rec_rows) * 2,
				bitmap.width(), bitmap.height(), m_rec_y0, m_rec_y1, t));
		if (drawn) {
			if (m_motion_enabled) m_motion_handoff_ns = t0;
			m_g3_next = (t + 1) % G3_TARGETS;
			m_parts->d3_target = t;
			m_g3.pictures++;
			m_g3.gpu = true;
			m_g3.gpu_ms = 0;
			m_g3.rec_ms = m_rec_ms;
			m_g3.polys = int(m_rec_polys.size());
			m_g3.ms = m_rec_ms + (trace_ns() - t0) / 1e6;
			m_g3.handed++;
			return;
		}
		fprintf(stderr, "the 3D on the GPU: drawing into the renderer's texture failed: the pictures come back to the CPU from now on\n");
		m_g3_target = false;
	}
	if (m_motion_enabled) {
		m_motion_history.reset();
		m_gpu3d->set_motion_blur(nullptr);
		motion_blur_status = "GPU composition unavailable";
	}
	if (m_rec_bad) ok = false;
	else if (!m_rec_polys.empty()) {
		if (m_rec_rt) {
			const gpu3d_raytrace rt{m_rec_rt_indices.data(), m_rec_rt_receivers.data(), m_rec_rt_receivers.size(),
				m_rec_rt_batches.data(), m_rec_rt_batches.size(), m_rec_rt_nodes.data(), m_rec_rt_nodes.size(),
				m_rec_rt_triangles.data(), m_rec_rt_triangles.size(), m_rt_reflections_half && rt_reflections_enabled(),
				m_rt_shadows_half && rt_shadows_enabled()};
			ok = m_gpu3d->draw_raytrace(m_rec_polys.data(), m_rec_polys.size(), m_rec_spans.data(), m_rec_spans.size(), size_t(m_rec_rows) * 2,
				bitmap.data(), bitmap.bytes(), bitmap.width(), bitmap.height(), m_rec_y0, m_rec_y1, rt, &gms);
		} else {
			ok = m_gpu3d->draw(m_rec_polys.data(), m_rec_polys.size(), m_rec_spans.data(), m_rec_spans.size(), size_t(m_rec_rows) * 2,
				bitmap.data(), bitmap.bytes(), bitmap.width(), bitmap.height(), m_rec_y0, m_rec_y1, &gms);
		}
		if (!ok) { m_g3.failed++; fprintf(stderr, "the 3D on the GPU: a picture failed: drawn by the CPU\n"); }
	}
	double ms = m_rec_ms + (trace_ns() - t0) / 1e6;
	if (!ok) {
		m_g3.cpu_fallback++;
		rec_replay(bitmap);
		ms = m_rec_ms + (trace_ns() - t0) / 1e6;
	} else {
		m_g3.pictures++;
		// the rows a shadow may have marked (more than the CPU's own is no matter: elsewhere the
		// marks' clearing changes nothing)
		if (s_moire_blend && m_rec_m0 <= m_rec_m1) { s_mark_y1 = std::min(s_mark_y1, m_rec_m0); s_mark_y2 = std::max(s_mark_y2, m_rec_m1); }
		if (check) {
			rec_replay(m_check_cpu);
			const size_t n = size_t(bitmap.width()) * bitmap.height();
			const uint32_t *a = m_check_cpu.data(), *g = bitmap.data();
			gpu_diff dd = gpu_compare(a, g, n);
			if (verify) { const long long k = gpu_test_diff(dd.all, (long long)n) - dd.all; dd.all += k; dd.cover += k; }   // (tests: as drawn on one only)
			size_t diff = size_t(dd.all), first = dd.first;
			m_g3.checked++;
			if (diff) {
				m_g3.differ++;
				fprintf(stderr, "gpu3d check: frame %llu %dx%d: %zu pixels differ (first at %zu,%zu: cpu %08x gpu %08x)\n",
						(unsigned long long)m_picture_frame, bitmap.width(), bitmap.height(), diff, first % bitmap.width(), first / bitmap.width(), a[first], g[first]);
			}
			if (verify) {
				if (diff && gpu_diff_ok(dd, (long long)n)) {   // (rounding: the GPU's kept)
					fprintf(stderr, "the 3D on the GPU: %zu of %d x %d pixels differ by rounding (%lld drawn on one only, %lld by more than %d, colours by %d at most): keeping the GPU\n",
							diff, bitmap.width(), bitmap.height(), dd.cover, dd.big, GPU_ROUNDING_COLOUR, dd.most);
					if (--m_gpu3d_verify == 0) { fprintf(stderr, "the 3D on the GPU: the game's pictures checked against the CPU's\n"); cpu_3d_let_go(); }
				} else if (diff) {   // (not the CPU's: the CPU's picture shown, and the CPU's from now on)
					memcpy(bitmap.data(), m_check_cpu.data(), n * 4);
					m_g3.failed++; m_g3.wrong++;
					m_gpu3d_verify = 0;
					fprintf(stderr, "the 3D on the GPU: its picture isn't the CPU's (%zu pixels differ, %lld drawn on one only, %lld by more than %d): the CPU's 3D from now on\n",
							diff, dd.cover, dd.big, GPU_ROUNDING_COLOUR);
				} else if (--m_gpu3d_verify == 0) {
					fprintf(stderr, "the 3D on the GPU: the game's pictures checked against the CPU's, pixel for pixel\n");
					cpu_3d_let_go();
				}
			}
		}
	}
	m_g3.gpu = ok;
	m_g3.gpu_ms = gms;
	m_g3.rec_ms = m_rec_ms;
	m_g3.polys = int(m_rec_polys.size());
	m_g3.ms = ms;
}

void model1::recheck_gpu3d()
{
	m_gpu3d_verify = getenv("M1_G3_NO_VERIFY") ? 0 : 3;
}

// The GPU's pictures checked: release the CPU's drawing buffers until a fallback needs them.
void model1::cpu_3d_let_go()
{
	if (m_gpu3d_check > 0) return;
	const size_t bytes = m_check_cpu.bytes() + s_owner.capacity() * sizeof(int32_t);
	m_check_cpu = bitmap_rgb32();
	std::vector<int32_t>().swap(s_owner);
	fprintf(stderr, "the 3D on the GPU: the CPU's drawing buffers let go (%.1f MB; made again if it draws)\n", bytes / 1e6);
}

// Auto's measure (the host's Display > 3D renderer: Auto): a made-up picture the size of a fight's
// (a floor of large polygons, the backdrop's, two fighters' worth of small ones, their shadows)
// drawn unseen at the render scale by the CPU and by the GPU, `reps` times each; the median times
// (ms, the GPU's wall time: recorded, drawn and back). False: the GPU couldn't.
bool model1::bench3d(int reps, double &cpu_ms, double &gpu_ms, long long *differ)
{
	if (!m_gpu3d) return false;
	const int W = m_bitmap.width(), H = m_bitmap.height();
	bitmap_rgb32 scratch;   // (not kept: once at the start, the GPU's then or the CPU's into the frame)
	scratch.allocate(W, H);
	std::vector<point_t> pts;
	std::vector<quad_t> qs;
	uint32_t seed = 0x1234567;
	auto rnd = [&] { seed = seed * 1664525u + 1013904223u; return float(seed >> 8) / float(1 << 24); };
	auto quad = [&](float x, float y, float w, float h, float skew, uint32_t col, uint32_t obj) {
		const float xs[4] = { x, x + w, x + w + skew, x + skew }, ys[4] = { y, y, y + h, y + h };
		for (int k = 0; k < 4; k++) {
			point_t p;
			p.fx = xs[k]; p.fy = ys[k];
			p.s.x = int(xs[k]); p.s.y = int(ys[k]);
			pts.push_back(p);
		}
		qs.push_back(quad_t(int(col), 0, nullptr, nullptr, nullptr, nullptr));
		qs.back().obj = obj;
	};
	// the backdrop's and the floor's, far to near (a stage's model)
	for (int i = 0; i < 60; i++) quad(rnd() * W, H * 0.2f + rnd() * H * 0.2f, W * (0.05f + 0.1f * rnd()), H * 0.1f * rnd() + 4, 0, (seed & 0xffffff) & 0x7f7f7f, 0x10000);
	for (int r = 0; r < 8; r++)
		for (int c = 0; c < 8; c++) quad(-W * 0.2f + c * W * 0.18f, H * 0.4f + r * H * 0.075f, W * 0.18f, H * 0.075f, W * 0.02f * (c - 4), 0x405060 + r * 0x010101 + c, 0x10000);
	// the fighters' shadows, then the fighters (small polygons, about a thousand)
	for (int i = 0; i < 16; i++) quad(W * 0.3f + rnd() * W * 0.4f, H * 0.78f + rnd() * H * 0.05f, W * 0.03f, H * 0.02f, 0, 0x01000000 | 0x202020, 0x90000);
	for (int i = 0; i < 1000; i++) {
		const float cx = (i & 1) ? W * 0.4f : W * 0.6f;
		quad(cx + (rnd() - 0.5f) * W * 0.12f, H * 0.25f + rnd() * H * 0.55f, W * (0.004f + 0.012f * rnd()), H * (0.006f + 0.02f * rnd()), (rnd() - 0.5f) * 6, seed & 0x7f7f7f, 0x90000);
	}
	for (size_t i = 0; i < qs.size(); i++)
		for (int k = 0; k < 4; k++) qs[i].p[k] = &pts[i * 4 + k];
	view_t *view = m_view.get();
	const int sx1 = view->x1, sx2 = view->x2, sy1 = view->y1, sy2 = view->y2;
	const int mk1 = s_mark_y1, mk2 = s_mark_y2;
	view->x1 = 0; view->x2 = W - 1; view->y1 = 0; view->y2 = H - 1;
	auto setind = [&] { for (size_t i = 0; i < qs.size(); i++) m_quadind[i] = &qs[i]; };
	auto run_cpu = [&] {
		scratch.fill(KEY);
		setind();
		const uint64_t t0 = trace_ns();
		raster_quads(scratch, view, int(qs.size()));
		return (trace_ns() - t0) / 1e6;
	};
	auto run_gpu = [&]() -> double {
		scratch.fill(KEY);
		setind();
		const bool on = m_gpu3d_on;
		const uint64_t t0 = trace_ns();
		gpu3d_begin(scratch);
		record_quads(view, int(qs.size()));
		const uint64_t was = m_g3.failed;
		const int chk = m_gpu3d_check, ver = m_gpu3d_verify;
		m_gpu3d_check = m_gpu3d_verify = 0;
		gpu3d_end(scratch);
		m_gpu3d_check = chk; m_gpu3d_verify = ver;
		m_gpu3d_on = on;
		if (m_g3.gpu) m_g3.pictures--;
		return m_g3.failed != was || !m_g3.gpu ? -1.0 : (trace_ns() - t0) / 1e6;
	};
	std::vector<double> c, g;
	bool ok = run_gpu() >= 0;   // (its warm-up)
	for (int i = 0; i < reps && ok; i++) {
		c.push_back(run_cpu());
		const double t = run_gpu();
		if (t < 0) ok = false;
		g.push_back(t);
	}
	if (differ && ok) {   // (the picture each way, compared)
		run_cpu();
		std::vector<uint32_t> cpu(scratch.data(), scratch.data() + size_t(W) * H);
		ok = run_gpu() >= 0;
		m_bench_diff = gpu_compare(cpu.data(), scratch.data(), cpu.size());
		const long long actual_differ = m_bench_diff.all;
		const long long k = gpu_test_diff(m_bench_diff.all, (long long)cpu.size()) - m_bench_diff.all;   // (tests: as drawn on one only)
		m_bench_diff.all += k; m_bench_diff.cover += k;
		*differ = m_bench_diff.all;
		if (ok && !gpu_diff_ok(m_bench_diff, (long long)cpu.size())) {
			fprintf(stderr, "GPU startup mismatch samples: backend=%s size=%dx%d actual_differ=%lld injected=%lld\n",
				m_gpu3d->name(), W, H, actual_differ, k);
			// Spread at most eight samples across the mismatching pixels, including marker bytes.
			const long long step = std::max(1LL, (actual_differ + 7) / 8);
			long long mismatch = 0;
			int samples = 0;
			for (size_t i = 0; i < cpu.size() && samples < 8; i++) {
				const uint32_t a = cpu[i], g = scratch.data()[i];
				if (a == g) continue;
				if (mismatch++ % step) continue;
				const char *kind = (a ^ g) >> 24 ? "marker" :
					(!(a & 0xffffff) != !(g & 0xffffff)) ? "black/coverage" : "colour";
				fprintf(stderr, "GPU startup mismatch: sample=%d x=%zu y=%zu cpu=0x%08x gpu=0x%08x xor=0x%08x kind=%s\n",
					++samples, i % W, i / W, unsigned(a), unsigned(g), unsigned(a ^ g), kind);
			}
			fflush(stderr);
		}
	}
	view->x1 = sx1; view->x2 = sx2; view->y1 = sy1; view->y2 = sy2;
	s_mark_y1 = mk1; s_mark_y2 = mk2;
	m_g3 = gpu3d_stats{ 0, 0, 0, false, 0, m_g3.failed, m_g3.cpu_fallback, m_g3.checked, m_g3.differ, m_g3.pictures, 0, m_g3.wrong };
	if (!ok) return false;
	std::sort(c.begin(), c.end()); std::sort(g.begin(), g.end());
	cpu_ms = c[c.size() / 2]; gpu_ms = g[g.size() / 2];
	return true;
}
