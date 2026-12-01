// Virtua Racing's data the shared video code works from (game::video_traits).
#include "gameplay.h"
#include "../../machine/model1.h"

namespace game::vr {

namespace {

uint16_t car_group(uint32_t owner)
{
	return owner >= 0x400d00 && owner <= 0x403280 && (owner - 0x400d00) % 0x280 == 0
		? uint16_t((owner - 0x400d00) / 0x280 + 1) : 0;
}

bool water_surface(uint32_t object, uint16_t pen, const std::array<float, 3> &normal)
{
	return object < 0x80000 && ((pen >= 0x259 && pen <= 0x25b) ||
		pen == 0x275 || pen == 0x277 || pen == 0x278 ||
		(pen >= 0x315 && pen <= 0x317) ||
		(pen >= 0x2bb && pen <= 0x2be)) && normal[1] < 0 &&
		normal[1] * normal[1] >= 0.64f *
			(normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2]);
}

bool car_paint(uint16_t pen, uint16_t body_paint, bool rival_body)
{
	return pen == 0x1f || pen == 0x02 || pen == 0xee || pen == 0xf6 ||
		(body_paint != 0xffff && pen == body_paint) ||
		(rival_body && (pen == 0x104 || (pen >= 0x106 && pen <= 0x10f) ||
			pen == 0x07 || pen == 0x08 || pen == 0x13 || pen == 0x1f0));
}

reflection_classifier reflections(model1 &machine, uint32_t owner, uint32_t polygon)
{
	const bool car_owner = car_group(owner) != 0;
	bool car_body = false;
	bool rival_body = false;
	uint16_t body_paint = 0xffff;
	if (machine.maincpu_rom().size() >= 0xfd4a45 && car_owner) {
		const auto model_at = [&](uint32_t slot) {
			const uint32_t address = machine.read32(slot);
			return address >= 0x200000 && address <= 0x2ffff8 ? machine.read32(address) : UINT32_MAX;
		};
		const auto paint_at = [&](uint32_t body) {
			if (body < 0x200000 || body > 0x2ffff8) return uint16_t(0xffff);
			const uint32_t texture = machine.read32(body + 4);
			return texture >= 0x40000 && texture < 0xfffff
				? uint16_t(machine.texture_word(texture - 0x40000 + 1) & 0x3ff) : uint16_t(0xffff);
		};
		for (int i = 0; i < 8; i++) {
			const uint32_t body = machine.read32(0xfcd195 + i * 32 + 16);
			if (polygon == model_at(0xfcd195 + i * 32 + 16)) {
				car_body = true;
				body_paint = paint_at(body);
			}
		}
		car_body |= polygon == model_at(0xfcd395 + 4);
		for (int i = 0; i < 16; i++)
			car_body |= polygon == model_at(0xfd377a + i * 4);
		for (int i = 0; i < 3; i++)
			car_body |= polygon == model_at(0xfd4a39 + i * 4);
		// Rival liveries have separate near, medium and far body models.
		for (int i = 1; i < 16 && !rival_body; i++)
			for (int field : {0, 4, 12, 16})
				rival_body |= polygon == model_at(0xfcd395 + i * 32 + field);
		if (car_body && owner == machine.read32(0x501320)) {
			const uint8_t selected = machine.read8(0x40dca2);
			if (selected > 0 && selected < 8) {
				const uint32_t body = machine.read32(0xfcd195 + selected * 32 + 16);
				body_paint = paint_at(body);
			}
		}
	}
	return [polygon, car_owner, rival_body, body_paint](uint16_t pen, const std::array<float, 3> &normal) {
		if (water_surface(polygon, pen, normal)) return uint32_t(RT_WATER);
		if (car_owner && car_paint(pen, body_paint, rival_body)) return uint32_t(RT_CAR);
		return 0u;
	};
}

}

constexpr game::matrix_writer animated_scenery_writer(uint32_t caller)
{
	return { 0xff8500, 25, caller, 0, false, false };
}

// The 3D blended between its 30 game frames a second, each part paired by what the game says it
// is (a car's wheels change model as they turn and the trackside reuses its models along the
// track, so pairing parts by place in the list put tyres between wheels). Its routine at FF8500
// writes a matrix command for a car's part (body, livery, wheels) with the car's record in R19,
// FF85D8 the pit crew's with theirs in R25. The animated-scenery callers of FF8500 also use R25:
// R19 still holds the last car checked for a collision, not the palm being drawn. Car records
// lie at 400D00 on, 0x280 apart; non-RAM owners are the still world (the track, R19 pointing in ROM; the SEGA logo too, which is drawn
// without the camera: blend_by_records tells it by its place). The camera it drew with is at 501B00. No scenery split for the shadow fix, no hi-res skies.
const video_traits VIDEO{ .smooth_frames = true,
	.pin_hud_edges = true,
	.foreground_objects = { 0x1031c7 },   // the screen-space SEGA logo, also in close-up car views
	.right_edge_objects = { 0x1031c7 },
	.edge_views = { { -232, 134, -1 }, { 149, 12, 1 } },   // position pointer; circuit map and its cars
	.edge_viewports = { { 405, 59, 1 } },   // Live Monitor's commentator window
	.hud_tile_groups = { { 0x1180, 0x11bc } },   // position gauge, beside the large GO! tiles
	.wide_tile_slides = { { 0x07, 1, 480 }, { 0x1c, 1, 480 } },   // linked-play notice and results
	// FFE3C6/FFE444 average these whole-pixel scrolls on even video frames; odd frames
	// use the current pair directly. Keep the half-pixels lost by the tile-register writes.
	.sky_scroll = sky_camera{ 0x501408, 0x50140a, 0x501418, 0x50141a, 0x500501, sky_camera::format::tile_pair, 0x501420 },
	.records = draw_records{ {
		animated_scenery_writer(0xffab97), animated_scenery_writer(0xffb607), animated_scenery_writer(0xffb72c),
		animated_scenery_writer(0xffb254),
		animated_scenery_writer(0xffc0a1),
		animated_scenery_writer(0xffd19c),
		animated_scenery_writer(0xffcec9),
		animated_scenery_writer(0xffb81c), animated_scenery_writer(0xffb859),
		animated_scenery_writer(0xffc235), animated_scenery_writer(0xffc251),
		animated_scenery_writer(0xffd809), animated_scenery_writer(0xffd85a),
		animated_scenery_writer(0xffd9e8), animated_scenery_writer(0xffda21), animated_scenery_writer(0xffda67),
		animated_scenery_writer(0xffdb49), animated_scenery_writer(0xffdb9a), animated_scenery_writer(0xffdbd5),
		animated_scenery_writer(0xffddd4), animated_scenery_writer(0xffddeb),
		animated_scenery_writer(0xffde6e), animated_scenery_writer(0xffdedc), animated_scenery_writer(0xffdf42),
		{ 0xff8500, 19 }, { 0xff85d8, 25, 0, 0, false, false }
	}, 0x400000, 0x410000, 0x501b00 },
	.occlusion_group = car_group,
	.reflections = reflections };

}
