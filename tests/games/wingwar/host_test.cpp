#include "../../../src/host/game_host.h"
#include "../../../src/games/wingwar/profile.h"
#include "../../../src/games/wingwar/assignments.h"
#include "../../../src/games/wingwar/gameplay.h"
#include "../../../src/host/regions.h"
#include "../../../src/host/input_replay.h"
#include <cassert>
#include <cstdio>
#include <cstring>

int main(int argc, char **argv)
{
	model1::regions regions;
	regions.title = game::wingwar::ID;
	model1 machine(std::move(regions));
	auto host = make_game_host();
	assert(!host->in_attract_mode());
	assert(host->local_multiplayer() && !host->local_multiplayer()->live_monitor && host->supports_lan());
	const auto config = host->local_lan_config();
	assert(config.mode == LAN_LINK && config.max_devices == 2);
	assert((host->lan_nvram_settings() == std::pair<size_t, size_t>{0xf800, 0x80}));
	{
		model1::regions other_regions;
		other_regions.title = game::wingwar::ID;
		model1 other(std::move(other_regions));
		assert(!host->make_local_link(machine, nullptr, nullptr));
		assert(!host->make_local_link(machine, &other, &other));
		{
			auto link = host->make_local_link(machine, &other, nullptr);
			assert(link && machine.link() && other.link());
			assert(link->status(0).id == 0 && link->status(2).id == 0);
		}
		assert(!machine.link() && !other.link());
	}
	bool pc_mode = false;
	int service_calls = 0, settings_calls = 0;
	host_context context{machine, "", "", pc_mode, [&] { settings_calls++; }, {}, {},
		[&] { service_calls++; }};
	host->start(context);
	{
		auto quality = host->display_quality_menu_items();
		auto find = [&](const char *name) -> menu_item & {
			for (auto &item : quality) if (item.label == name) return item;
			std::abort();
		};
		auto &shadows = find("Ray-traced shadows");
		auto &reflections = find("Ray-traced reflections");
		assert(shadows.value() == "Off" && reflections.value() == "Off");
		shadows.change(1);
		assert(shadows.value() == "Half" && machine.rt_shadows_enabled() && machine.rt_shadows_half());
		reflections.change(-1);
		assert(reflections.value() == "Full" && machine.rt_reflections_enabled() && !machine.rt_reflections_half());
		const auto shared = host->shared_display_settings();
		model1::regions other_regions;
		other_regions.title = game::wingwar::ID;
		model1 other(std::move(other_regions));
		auto other_host = make_game_host();
		other_host->load_settings(shared);
		host_context other_context{other, "", "", pc_mode, [] {}, {}, {}, [] {}};
		other_host->start(other_context);
		assert(other.rt_shadows_enabled() && other.rt_shadows_half());
		assert(other.rt_reflections_enabled() && !other.rt_reflections_half());
		FILE *saved = tmpfile();
		assert(saved);
		host->save_settings(saved);
		rewind(saved);
		char text[1024] = {};
		const auto count = fread(text, 1, sizeof(text) - 1, saved);
		assert(count > 0 && !ferror(saved));
		fclose(saved);
		assert(strstr(text, "raytrace_shadows = on\n") && strstr(text, "shadow_resolution = half\n"));
		assert(strstr(text, "raytrace_reflections = on\n") && strstr(text, "reflection_resolution = full\n"));
		shadows.change(-1);
		reflections.change(1);
		assert(!machine.rt_shadows_enabled() && !machine.rt_reflections_enabled());
		settings_calls = 0;
	}
	host->begin_local_boot();
	machine.write8(0x40f004, 0);
	machine.write8(0x40f006, 2);
	assert(!host->local_boot_complete(machine));
	machine.write8(0x40f004, 1);
	assert(!host->local_boot_complete(machine));
	machine.write8(0x40f004, 0);
	assert(host->local_boot_complete(machine) && host->can_join_local_cabinet());
	machine.write8(0x40f006, 0x0c);
	for (int subphase = 0; subphase <= 0x1c; subphase++) {
		machine.write8(0x40f007, uint8_t(subphase));
		assert(host->can_join_local_cabinet() == (subphase == 3));
	}
	machine.write8(0x40f006, 9);
	machine.write8(0x40f007, 3);
	assert(!host->can_join_local_cabinet());
	menu_page cheats;
	context.push_page = [&](menu_page page) { cheats = std::move(page); };
	context.back_item = [] { return menu_item{"Back"}; };
	const auto extras = host->menu_items_after_controls();
	assert(extras.size() == 1 && extras[0].label == "Cheats");
	extras[0].activate();
	assert(cheats.name == "Cheats" && cheats.items.size() == 3);
	auto &invincibility = cheats.items[0];
	auto &missiles = cheats.items[1];
	assert(missiles.label == "Infinite missiles" && missiles.value() == "Off");
	assert(invincibility.value() == "Off" && machine.cheats() == 0);
	const auto before_cheat = machine.nvram();
	invincibility.change(1);
	assert(invincibility.value() == "On" && machine.cheats() == 1);
	assert(host->menu_closed() == game_host::restart::none && settings_calls == 0);
	const auto recorded = input_replay::capture(machine);
	assert(recorded.cheats == 1);
	missiles.change(1);
	assert(machine.cheats() == 3 && missiles.value() == "On" && invincibility.value() == "On");
	const auto both_recorded = input_replay::capture(machine);
	missiles.change(-1);
	assert(machine.cheats() == 1 && missiles.value() == "Off");
	invincibility.change(-1);
	assert(invincibility.value() == "Off");
	assert(input_replay::apply(machine, recorded).empty() && invincibility.value() == "On");
	auto unsupported = recorded;
	unsupported.cheats = 4;
	assert(!input_replay::apply(machine, unsupported).empty() && machine.cheats() == 1);
	{
		model1::regions other_regions;
		other_regions.title = game::id{"swa"};
		model1 other(std::move(other_regions));
		assert(!input_replay::apply(other, recorded).empty() && other.cheats() == 0);
	}
	assert(input_replay::apply(machine, game::script_inputs{}).empty() && machine.cheats() == 0);
	assert(input_replay::apply(machine, both_recorded).empty() && machine.cheats() == 3);
	machine.reset();
	assert(invincibility.value() == "Off" && missiles.value() == "Off" && machine.nvram() == before_cheat);
	{
		// Change view presses the cabinet's next view button for six frames, from the game's own view
		auto press_view = [&](int view, bool held) {
			std::fill_n(machine.m_inputs, 3, uint8_t(0xff));
			if (held) machine.m_inputs[1] &= uint8_t(~game::wingwar::VIEW_CYCLE_INPUT);
			machine.write8(game::wingwar::CURRENT_VIEW, uint8_t(view));
			host->before_frame();
			assert(machine.m_inputs[1] & game::wingwar::VIEW_CYCLE_INPUT);
			return std::array<uint8_t, 2>{ uint8_t(~machine.m_inputs[0]), uint8_t(~machine.m_inputs[1]) };
		};
		assert((press_view(0, true) == std::array<uint8_t, 2>{ 0x40, 0 }));
		for (int f = 1; f < 6; f++) assert((press_view(1, true) == std::array<uint8_t, 2>{ 0x40, 0 }));
		assert((press_view(1, true) == std::array<uint8_t, 2>{ 0, 0 }));   // held: one change per press
		assert((press_view(1, false) == std::array<uint8_t, 2>{ 0, 0 }));
		assert((press_view(1, true) == std::array<uint8_t, 2>{ 0x80, 0 }));
		for (int f = 1; f < 6; f++) press_view(2, false);
		assert((press_view(2, true) == std::array<uint8_t, 2>{ 0, 0x01 }));
		for (int f = 1; f < 6; f++) press_view(3, false);
		assert((press_view(3, true) == std::array<uint8_t, 2>{ 0x20, 0 }));
		for (int f = 1; f < 6; f++) press_view(0, false);
		assert((press_view(0, false) == std::array<uint8_t, 2>{ 0, 0 }));
	}
	assert(host->has_play_style());
	const auto items = host->game_menu_items();
	assert(items.size() == 7 && items.back().label == "Service menu");
	assert(items[0].label == "Game difficulty (1 easy - 8 hard)");
	const auto sound = host->sound_menu_items();
	assert(sound.size() == 1 && sound[0].label == "Advertise sound");
	for (const auto &item : items) assert(item.label != "Advertise sound");
	auto assignment_menu = [&] {
		auto game = host->game_menu_items();
		game.pop_back();
		const auto sound = host->sound_menu_items();
		game.insert(game.end(), sound.begin(), sound.end());
		return game;
	};
	assert(items.back().activate && !items.back().change && !items.back().value);
	items.back().activate();
	assert(service_calls == 1 && settings_calls == 0);
	assert(host->menu_closed() == game_host::restart::none);
	if (argc == 2) {
		model1 actual(load_regions(argv[1], game::wingwar::ID));
		actual.reset();
		for (int f = 0; f < 700; f++) actual.run_frame();
		host_context live{actual, "", "", pc_mode, [] {}, {}, {}, [] {}};
		host->start(live);
		const auto lan_original = host->lan_settings();
		assert(lan_original.size() == game::wingwar::ASSIGNMENTS.size());
		auto lan_changed = lan_original;
		lan_changed[0] = uint8_t((lan_changed[0] + 1) % game::wingwar::ASSIGNMENTS[0].count);
		const auto lan_before = actual.nvram();
		assert(!host->apply_lan_settings(std::span(lan_changed).first(6)));
		auto lan_invalid = lan_changed;
		lan_invalid[3] = game::wingwar::ASSIGNMENTS[3].count;
		assert(!host->apply_lan_settings(lan_invalid) && actual.nvram() == lan_before);
		assert(host->apply_lan_settings(lan_changed) && host->lan_settings() == lan_changed);
		assert(host->apply_lan_settings(lan_original) && host->lan_settings() == lan_original);
		const auto menu = assignment_menu();
		const auto original = actual.nvram();
		std::array<int, 7> expected;
		for (size_t i = 0; i < expected.size(); i++) {
			const int before = game::wingwar::assignment_value(actual, i);
			assert(before >= 0);
			menu[i].change(-1);
			assert(menu[i].value() == (i == 6 ? (before == 0 ? "Off" : "On") :
				std::to_string(game::wingwar::ASSIGNMENTS[i].first +
				((before + game::wingwar::ASSIGNMENTS[i].count - 1) %
				game::wingwar::ASSIGNMENTS[i].count) * game::wingwar::ASSIGNMENTS[i].step)));
			menu[i].change(1);
			menu[i].change(1);
			expected[i] = (before + 1) % game::wingwar::ASSIGNMENTS[i].count;
		}
		const auto refreshed = assignment_menu();
		for (size_t i = 0; i < expected.size(); i++) assert(refreshed[i].value() == menu[i].value());
		assert(host->menu_closed() == game_host::restart::game);
		assert(actual.nvram() == original);   // (written at the restart, after a recording is saved)
		assert(!host->before_restart());
		for (size_t i = 0; i < expected.size(); i++) {
			assert(game::wingwar::assignment_value(actual, i) == expected[i]);
		}
		for (size_t offset = 0xe; offset < 0x44; offset++) {
			bool assignment = false;
			for (const auto &a : game::wingwar::ASSIGNMENTS) assignment |= offset == a.offset;
			if (!assignment) assert(actual.nvram()[0xf800 + offset] == original[0xf800 + offset]);
		}
		const auto saved = actual.nvram();
		auto invalid = expected;
		invalid[0] = 8;
		assert(!game::wingwar::set_assignments(actual, invalid));
		assert(actual.nvram() == saved);
		actual.reset();
		for (int f = 0; f < 700; f++) actual.run_frame();
		for (size_t i = 0; i < expected.size(); i++) {
			assert(game::wingwar::assignment_value(actual, i) == expected[i]);
		}
		live.replay = true;   // (after a replay's handoff)
		const auto replay_menu = host->sound_menu_items();
		const int advertise_before = game::wingwar::assignment_value(actual, 6);
		replay_menu[0].change(1);
		assert(host->menu_closed() == game_host::restart::game);
		host->keep_arcade_settings();
		assert(game::wingwar::assignment_value(actual, 6) == advertise_before);
		host->before_restart();
		assert(game::wingwar::assignment_value(actual, 6) == 1 - advertise_before);
		live.replay = false;
		std::array<int, 7> maximum;
		for (size_t i = 0; i < maximum.size(); i++) maximum[i] = game::wingwar::ASSIGNMENTS[i].count - 1;
		assert(game::wingwar::set_assignments(actual, maximum));
		const auto boundaries = assignment_menu();
		for (size_t i = 0; i < maximum.size(); i++) {
			boundaries[i].change(1);
			assert(boundaries[i].value() == (i == 6 ? "On" : std::to_string(game::wingwar::ASSIGNMENTS[i].first)));
			boundaries[i].change(-1);
			boundaries[i].change(1);
		}
		assert(host->menu_closed() == game_host::restart::game);
		host->before_restart();
		assert(memcmp(actual.nvram().data() + 0xf808, actual.nvram().data() + 0xf844, 0x3c) == 0);
		{
			model1 fresh(load_regions(argv[1], game::wingwar::ID));
			const auto saves = host->new_eeprom(fresh);
			assert(saves.size() == model1::EEPROM_SIZE);
			memcpy(fresh.eeprom(), saves.data(), saves.size());
			assert(game::wingwar::link_role(fresh) == 0);
			assert(!game::wingwar::set_link_role(fresh, 3));
			const auto blank_nvram = fresh.nvram();
			assert(!game::wingwar::set_link_role(fresh, 0));
			assert(fresh.nvram() == blank_nvram);
			assert(game::wingwar::set_link_role(fresh, 2));
			assert(game::wingwar::link_role(fresh) == 2);
			assert(fresh.eeprom()[0x24] == 1 && fresh.eeprom()[0x25] == 2);
			assert(game::wingwar::set_link_role(fresh, 0));
			assert(game::wingwar::link_role(fresh) == 0);
			fresh.reset();
			for (int f = 0; f < 700; f++) fresh.run_frame();
			assert(game::wingwar::assignment_value(fresh, 0) == 0);   // a new player's difficulty: 1
			assert(game::wingwar::assignment_value(fresh, 1) == 4 && game::wingwar::assignment_value(fresh, 6) == 0);
			assert(game::wingwar::link_role(fresh) == 0);
			auto secondary = make_game_host();
			host_context secondary_context{fresh, "", "", pc_mode, [] {}, {}, {}, [] {}};
			secondary->start(secondary_context);
			assert(secondary->sync_shared_settings(actual));
			for (size_t i = 0; i < maximum.size(); i++)
				assert(game::wingwar::assignment_value(fresh, i) == game::wingwar::assignment_value(actual, i));
			assert(!secondary->sync_shared_settings(actual));
		}
		model1 cold(load_regions(argv[1], game::wingwar::ID));
		memcpy(cold.eeprom(), actual.eeprom(), model1::EEPROM_SIZE);
		cold.reset();
		for (int f = 0; f < 700; f++) cold.run_frame();
		for (size_t i = 0; i < maximum.size(); i++) assert(game::wingwar::assignment_value(cold, i) == 0);
		host_context cold_context{cold, "", "", pc_mode, [] {}, {}, {}, [] {}};
		host->start(cold_context);
		auto advertise = host->sound_menu_items();
		assert(advertise[0].value() == "On");
		const auto on_label = cold.read32(0x120e4) + 3;
		const auto off_label = cold.read32(0x120e8) + 3;
		assert(cold.read8(on_label) == 'O' && cold.read8(on_label + 1) == 'N');
		assert(cold.read8(off_label) == 'O' && cold.read8(off_label + 1) == 'F' && cold.read8(off_label + 2) == 'F');
		advertise[0].change(1);
		assert(advertise[0].value() == "Off");
		assert(host->menu_closed() == game_host::restart::game);
		host->before_restart();
		assert(cold.read8(0x40f818) == 1);
		cold.reset();
		for (int f = 0; f < 700; f++) cold.run_frame();
		advertise = host->sound_menu_items();
		assert(advertise[0].value() == "Off");
		advertise[0].change(1);
		assert(advertise[0].value() == "On");
		assert(host->menu_closed() == game_host::restart::game);
		host->before_restart();
		cold.reset();
		for (int f = 0; f < 700; f++) cold.run_frame();
		assert(cold.read8(0x40f818) == 0);
		assert(host->sound_menu_items()[0].value() == "On");
		const auto ready = host->sound_menu_items();
		cold.nvram()[0xf800] = 0;
		assert(game::wingwar::assignment_value(cold, 0) == -1);
		assert(ready[0].value() == "Not ready");
		ready[0].change(1);
		assert(host->menu_closed() == game_host::restart::none);
		cold.nvram()[0xf800] = 'S';   // (the game sets up its settings while the menu is open)
		assert(ready[0].value() == "On");
		ready[0].change(1);
		assert(ready[0].value() == "Off");
		assert(host->menu_closed() == game_host::restart::game);
		host->before_restart();
		assert(cold.read8(0x40f818) == 1);
		cold.nvram()[0xf800] = 0;
		const auto corrupt = cold.nvram();
		assert(!game::wingwar::set_assignments(cold, expected));
		assert(cold.nvram() == corrupt);
		puts("Wing War assignments: ROM checksum, all seven choices, EEPROM and reboot persistence, a new player's difficulty 1 passed");

		auto style = std::make_unique<model1>(load_regions(argv[1], game::wingwar::ID));
		auto style_host = make_game_host();
		pc_mode = true;
		host_context style_context{*style, "", "", pc_mode, [] {}, {}, {}, [] {}};
		style_host->start(style_context);
		auto boot = [&] {
			style->reset();
			if (pc_mode) {
				style->set_drawing(false);
				style_host->skip_boot();
				style->set_drawing(true);
			}
			if (style_host->booted()) {
				style->reset();
				style->set_drawing(false);
				style_host->skip_boot();
				style->set_drawing(true);
				assert(!style_host->booted());
			}
		};
		style_host->play_style_changed();
		boot();
		assert(style->read8(0x40f004) == 0);
		assert((style->read8(0x40f201) & 0x80) != 0);
		assert((game::wingwar::coin_setting(*style) & 0xff) == game::wingwar::FREE_PLAY);
		auto press = [&](uint8_t buttons) {
			style->m_inputs[0] = uint8_t(~buttons);
			for (int f = 0; f < 6; f++) style->run_frame();
			style->m_inputs[0] = 0xff;
			for (int f = 0; f < 90; f++) style->run_frame();
		};
		assert(style_host->in_attract_mode());
		style->set_drawing(false);
		unsigned attract_phases = 0;
		for (int f = 0; f < 7200; f++) {
			style->run_frame();
			assert(style_host->in_attract_mode());
			attract_phases |= 1u << style->read8(0x40f006);
		}
		assert(attract_phases == 0xfc);
		style->set_drawing(true);
		press(0x04);
		assert(!style_host->in_attract_mode());
		boot();
		assert(style_host->in_attract_mode());
		assert(style->read8(0x40f200) == 0);
		press(0x10);
		assert(style->read8(0x40f006) == 0x0c && style->read8(0x40f007) == 3);
		assert(!style_host->in_attract_mode());
		assert(style_host->can_join_local_cabinet());
		bool mode_selection = false, gameplay = false;
		for (int f = 0; f < 5000; f++) {
			style->run_frame();
			if (style->read8(0x40f006) != 0x0c) continue;
			if (style->read8(0x40f007) == 3 && style->read16(0x40c000) == 2) {
				assert(style_host->can_join_local_cabinet());
				mode_selection = true;
			}
			if (style->read8(0x40f007) == 0x0f) {
				assert(!style_host->can_join_local_cabinet());
				gameplay = true;
				break;
			}
		}
		assert(mode_selection && gameplay);
		assert(style->read8(0x40f006) != 2);
		auto saved_settings = [&] {
			FILE *file = tmpfile();
			assert(file);
			style_host->save_settings(file);
			rewind(file);
			settings_map result;
			char line[128];
			while (fgets(line, sizeof line, file)) {
				const char *key = "arcade_coins = ";
				if (!strncmp(line, key, strlen(key))) {
					std::string value(line + strlen(key));
					value.pop_back();
					result["arcade_coins"] = value;
				}
			}
			fclose(file);
			assert(result.contains("arcade_coins"));
			return result;
		};
		const auto settings = saved_settings();
		style_host = make_game_host();
		style_host->load_settings(settings);
		style_host->start(style_context);
		style_host->keep_arcade_settings();
		pc_mode = false;
		style_host->play_style_changed();
		const auto arcade_coins = game::wingwar::coin_setting(*style);
		assert((arcade_coins & 0xff) != game::wingwar::FREE_PLAY);
		boot();
		for (int f = 0; f < 700; f++) style->run_frame();
		assert((style->read8(0x40f201) & 0x80) == 0);
		assert(game::wingwar::coin_setting(*style) == arcade_coins);
		assert(style->read8(0x40f200) == 0);
		press(0x10);
		assert(style->read8(0x40f006) == 2);
		press(0x01);
		press(0x01);
		assert(style->read8(0x40f200) >= style->read8(0x40f202));
		press(0x10);
		assert(style->read8(0x40f006) != 2);
		const auto unrelated = style->nvram();
		int64_t custom_coins = 3;
		for (int i = 0; i < 4; i++)
			custom_coins |= int64_t(style->read8(0x12c13 + 3 * 4 + i)) << (8 * (i + 2));
		assert(game::wingwar::set_coin_setting(*style, custom_coins));
		for (int i = 0x14; i < 0x44; i++) assert(style->nvram()[0xf800 + i] == unrelated[0xf800 + i]);
		style_host->keep_arcade_settings();
		pc_mode = true;
		style_host->play_style_changed();
		boot();
		assert(style->read8(0x40f201) & 0x80);
		assert(!style_host->booted());
		style_host->keep_arcade_settings();
		pc_mode = false;
		style_host->play_style_changed();
		assert(game::wingwar::coin_setting(*style) == custom_coins);
		boot();
		for (int f = 0; f < 700; f++) style->run_frame();
		assert(game::wingwar::coin_setting(*style) == custom_coins);
		assert((style->read8(0x40f201) & 0x80) == 0);
		style_context.replay = true;
		const auto replay_ram = style->nvram();
		style_host->keep_arcade_settings();
		style_host->play_style_changed();
		assert(!style_host->booted());
		assert(style->nvram() == replay_ram);
		style_context.replay = false;
		assert(!game::wingwar::set_coin_setting(*style, -1));
		assert(!game::wingwar::set_coin_setting(*style, 0x1000000000000ll));
		assert(!game::wingwar::set_coin_setting(*style, 0));
		assert(!game::wingwar::set_coin_setting(*style, (custom_coins & ~int64_t(0xff)) | 26));
		assert(style->nvram() == replay_ram);
		puts("Wing War play style: hidden cold/warm boot, PC free play, Arcade coin restoration, settings persistence and replay isolation passed");
	}
	puts("Wing War Game > Service menu dispatch passed");
}
