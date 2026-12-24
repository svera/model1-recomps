# Virtua Racing's build settings (the Makefile's GAME_RULES make its targets from these)
GAMES += vr
# the desktop build uses the same startup recompilation as the downloads
vr_HOST_REC = native
vr_HOST_SRC = src/games/vr/replay.cpp
$(OBJ)/src/games/vr/replay.o: CXXFLAGS += $(SDL_CFLAGS)
# the scripted runs model1cov records for the recompile (make vr-coverage, vr-static)
vr_COV_SCENARIOS = default alternate intermediate views service qualifying
vr_COV_FRAMES ?= 26000
vr_LOCK_SCENARIOS = default alternate intermediate views service qualifying
vr_LOCK_FRAMES ?= 26000

# its tests (tests/games/vr)
$(OBJ)/tests/games/vr/profile_test.o: CXXFLAGS += $(SDL_CFLAGS)
$(BIN)/vr_profile_test: $(OBJ)/tests/games/vr/profile_test.o $(GAMES_LINK)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $^ -o $@ $(LDLIBS) $(SDL_LIBS)
test-vr-profile: $(BIN)/vr_profile_test
	$(BIN)/vr_profile_test

$(BIN)/vr_gameplay_test: $(OBJ)/tests/games/vr/gameplay_test.o $(GAMES_LINK) $(call objs,$(RT) $(NATIVE)) $(REC_NONE) $(SLJIT_OBJ) $(CORO_OBJ)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $^ -o $@ $(LDLIBS)
test-vr-gameplay: $(BIN)/vr_gameplay_test
	$(BIN)/vr_gameplay_test
test-vr-attract-menu: $(BIN)/vr_gameplay_test $(BIN)/vr-native $(BIN)/wingwar-native $(BIN)/vr_local_menu_host vr-regions
	$(BIN)/vr_gameplay_test build/vr --attract-menu
	python3 tests/games/vr/local_host_desktop_test.py $(BIN)/vr-native $(BIN)/wingwar-native build/vr $(BIN)/vr_local_menu_host --attract-mode-collision
	python3 tests/games/vr/local_host_desktop_test.py $(BIN)/vr-native $(BIN)/wingwar-native build/vr $(BIN)/vr_local_menu_host --attract-menu
.PHONY: test-vr-attract-menu

$(OBJ)/tests/games/vr/local_host_test.o: CXXFLAGS += $(SDL_CFLAGS)
$(BIN)/vr_local_host_test: $(OBJ)/tests/games/vr/local_host_test.o $(OBJ)/src/games/vr/host.o $(OBJ)/src/games/vr/romset.o $(call objs,$(ROMSET) $(vr_HOST_SRC)) $(GAMES_LINK) $(call objs,$(RT) $(NATIVE)) $(REC_NONE) $(SLJIT_OBJ) $(CORO_OBJ)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $^ -o $@ $(LDLIBS) $(SDL_LIBS)
test-vr-local-host: $(BIN)/vr_local_host_test
	$(BIN)/vr_local_host_test
test-vr-local-host-rom: $(BIN)/vr_local_host_test vr-regions
	$(BIN)/vr_local_host_test build/vr
	$(BIN)/vr_local_host_test build/vr --native
test-vr-solo-race-type: $(BIN)/vr_local_host_test vr-regions
	$(BIN)/vr_local_host_test build/vr --solo-race-type
	$(BIN)/vr_local_host_test build/vr --solo-race-type --native
.PHONY: test-vr-solo-race-type
test-vr-rankings: $(BIN)/vr_local_host_test $(BIN)/vr-native vr-regions
	$(BIN)/vr_local_host_test build/vr --rankings
	python3 tests/games/vr/local_host_desktop_test.py $(BIN)/vr-native $(BIN)/wingwar-native build/vr $(BIN)/vr_local_menu_host --rankings-files
.PHONY: test-vr-rankings
test-vr-rival-wheels: $(BIN)/vr_local_host_test vr-regions
	$(BIN)/vr_local_host_test build/vr --rival-wheels
.PHONY: test-vr-rival-wheels
$(OBJ)/tests/games/vr/local_menu_host.o: CXXFLAGS += $(SDL_CFLAGS)
$(OBJ)/tests/games/vr/renamed_host.o: src/games/vr/host.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(SDL_CFLAGS) -Dmake_game_host=make_vr_game_host -MMD -c $< -o $@
$(BIN)/vr_local_menu_host: $(OBJ)/src/host/main_native.o $(OBJ)/tests/games/vr/local_menu_host.o $(OBJ)/tests/games/vr/renamed_host.o $(call objs,src/host/menu.cpp $(ROMSET) src/games/vr/romset.cpp $(vr_HOST_SRC) src/host/stb_image_impl.cpp $(CORE) $(MACHINE) $(SOUND) $(RT) $(NATIVE) $(RML_SRC)) $(REC_NONE) $(SLJIT_OBJ) $(MUSASHI_OBJ) $(Z80_OBJ) $(CORO_OBJ) $(GPU3D_OBJ) $(LAN_OBJ)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $^ -o $@ $(LDLIBS) $(SDL_LIBS) $(FT_LIBS) $(GPU3D_LIBS) $(LAN_LIBS)
test-vr-local-host-desktop: $(BIN)/vr-native $(BIN)/wingwar-native $(BIN)/vr_local_menu_host vr-regions
	python3 tests/games/vr/local_host_desktop_test.py $(BIN)/vr-native $(BIN)/wingwar-native build/vr $(BIN)/vr_local_menu_host --solo-arcade-cadence
	python3 tests/games/vr/local_host_desktop_test.py $(BIN)/vr-native $(BIN)/wingwar-native build/vr $(BIN)/vr_local_menu_host --split-arcade-cadence
	python3 tests/games/vr/local_host_desktop_test.py $(BIN)/vr-native $(BIN)/wingwar-native build/vr $(BIN)/vr_local_menu_host
	python3 tests/games/vr/local_host_desktop_test.py $(BIN)/vr-native $(BIN)/wingwar-native build/vr $(BIN)/vr_local_menu_host --game-settings
	python3 tests/games/vr/local_host_desktop_test.py $(BIN)/vr-native $(BIN)/wingwar-native build/vr $(BIN)/vr_local_menu_host --race-menu
	python3 tests/games/vr/local_host_desktop_test.py $(BIN)/vr-native $(BIN)/wingwar-native build/vr $(BIN)/vr_local_menu_host --quit-race
	python3 tests/games/vr/local_host_desktop_test.py $(BIN)/vr-native $(BIN)/wingwar-native build/vr $(BIN)/vr_local_menu_host --single-quit-race
	python3 tests/games/vr/local_host_desktop_test.py $(BIN)/vr-native $(BIN)/wingwar-native build/vr $(BIN)/vr_local_menu_host --restart-race
	python3 tests/games/vr/local_host_desktop_test.py $(BIN)/vr-native $(BIN)/wingwar-native build/vr $(BIN)/vr_local_menu_host --single-restart-race
test-vr-replay-desktop: $(BIN)/vr-native vr-regions
	python3 tests/games/vr/replay_desktop_test.py $(BIN)/vr-native build/vr
test-vr-pacing-trace: $(BIN)/vr-native vr-regions
	python3 tests/games/vr/pacing_desktop_test.py $(BIN)/vr-native build/vr
.PHONY: test-vr-pacing-trace

$(BIN)/vr_tgp_track_test: tests/games/vr/tgp_track_test.cpp src/games/vr/tgp.h
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $< -o $@
test-vr-tgp-track: $(BIN)/vr_tgp_track_test
	$(BIN)/vr_tgp_track_test

$(BIN)/vr_link_test: $(OBJ)/tests/games/vr/link_test.o $(GAMES_LINK) $(call objs,$(RT) $(NATIVE)) $(REC_NONE) $(SLJIT_OBJ) $(CORO_OBJ)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $^ -o $@ $(LDLIBS)
test-vr-link: $(BIN)/vr_link_test
	$(BIN)/vr_link_test
$(BIN)/vr_lan_test: $(OBJ)/tests/games/vr/lan_test.o $(GAMES_LINK) $(call objs,$(RT) $(NATIVE)) $(REC_NONE) $(SLJIT_OBJ) $(CORO_OBJ) $(LAN_OBJ)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $^ -o $@ $(LDLIBS) $(LAN_LIBS)
test-vr-lan: $(BIN)/vr_lan_test
	$(BIN)/vr_lan_test
test-vr-lan-desktop: $(BIN)/vr-native vr-regions
	python3 tests/lan_menu_attract_test.py $(BIN)/vr-native build/vr 4
	python3 tests/games/vr/lan_desktop_test.py $(BIN)/vr-native build/vr
test-vr-lan-quit-race: $(BIN)/vr-native vr-regions
	M1_TEST_QUIT_RACE=guest python3 tests/games/vr/lan_desktop_test.py $(BIN)/vr-native build/vr
	M1_TEST_QUIT_RACE=host python3 tests/games/vr/lan_desktop_test.py $(BIN)/vr-native build/vr
test-vr-lan-name: $(BIN)/vr-native vr-regions
	python3 tests/games/vr/lan_name_desktop_test.py $(BIN)/vr-native build/vr
test-vr-lan-desktop-four: $(BIN)/vr-native vr-regions
	python3 tests/games/vr/lan_desktop_test.py $(BIN)/vr-native build/vr 4
.PHONY: test-vr-lan test-vr-lan-name test-vr-lan-desktop test-vr-lan-desktop-four test-vr-lan-quit-race
test-vr-link-rom: $(BIN)/vr_link_test vr-regions
	$(BIN)/vr_link_test --roms build/vr
test-vr-two-cabinets: $(BIN)/vr_link_test vr-regions
	$(BIN)/vr_link_test --in-process build/vr
test-vr-local-retirement: $(BIN)/vr_link_test vr-regions
	$(BIN)/vr_link_test --retirement build/vr
.PHONY: test-vr-local-retirement
test-vr-split-screen: $(BIN)/vr-native vr-regions
	python3 tests/games/vr/split_screen_test.py $(BIN)/vr-native build/vr
test-vr-menu-backdrops: $(BIN)/model1_video_test vr-regions
	$(BIN)/model1_video_test build/vr --vr-menu-backdrops

$(BIN)/vr_live_monitor_test: $(OBJ)/tests/games/vr/live_monitor_test.o $(GAMES_LINK) $(call objs,$(RT) $(NATIVE)) $(REC_NONE) $(SLJIT_OBJ) $(CORO_OBJ)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $^ -o $@ $(LDLIBS)
test-vr-live-monitor: $(BIN)/vr_live_monitor_test vr-regions
	$(BIN)/vr_live_monitor_test build/vr build/vr/live-monitor
test-vr-live-monitor-desktop: $(BIN)/vr-native vr-regions
	python3 tests/games/vr/live_monitor_desktop_test.py $(BIN)/vr-native build/vr
.PHONY: test-vr-profile test-vr-gameplay test-vr-local-host test-vr-local-host-rom test-vr-local-host-desktop test-vr-tgp-track test-vr-link test-vr-link-rom test-vr-two-cabinets test-vr-split-screen test-vr-menu-backdrops test-vr-live-monitor test-vr-live-monitor-desktop
