# Wing War (World): ROM-backed runtime and controls. Native recompilation from
# assets/games/wingwar/wingwar_map.txt (strict lockstep, all scenarios).
GAMES += wingwar
wingwar_HOST_REC = native
$(BIN)/wingwar_sky_test: $(OBJ)/tests/games/wingwar/sky_test.o $(GAMES_LINK)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $^ -o $@ $(LDLIBS)
test-wingwar-sky: $(BIN)/wingwar_sky_test wingwar-regions
	$(BIN)/wingwar_sky_test build/wingwar
$(OBJ)/tests/games/wingwar/host_test.o: CXXFLAGS += $(SDL_CFLAGS)
$(BIN)/wingwar_host_test: $(OBJ)/tests/games/wingwar/host_test.o $(OBJ)/src/games/wingwar/host.o $(OBJ)/src/games/wingwar/romset.o $(call objs,$(ROMSET)) $(GAMES_LINK)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $^ -o $@ $(LDLIBS) $(SDL_LIBS)
test-wingwar-host: $(BIN)/wingwar_host_test wingwar-regions
	$(BIN)/wingwar_host_test build/wingwar
wingwar_COV_SCENARIOS = boot attract recording complete
wingwar_COV_FRAMES_boot ?= 700
wingwar_COV_FRAMES_attract ?= 7200
wingwar_COV_FRAMES_recording ?= 40896   # the recorded runs (tests/games/wingwar/recordings), each to its last frame
wingwar_COV_FRAMES_complete ?= 36542
wingwar_LOCK_SCENARIOS = boot attract recording complete
wingwar_LOCK_FRAMES_boot ?= 700
wingwar_LOCK_FRAMES_attract ?= 7200
wingwar_LOCK_FRAMES_recording ?= 40896
wingwar_LOCK_FRAMES_complete ?= 36542
# the generated C++ has no RAM code (40D000..40E000): those calls take the interpreter, so not --strict
wingwar_GEN_LOCK_FLAGS =
wingwar_EXTRA_HINTS = src/games/wingwar/native_entries.txt
wingwar_EXTRA_HINTS += $(wildcard build/cov/wingwar/coverage-human-*.txt)

build/wingwar/boot.inputs: $(BIN)/wingwar_script_test build/wingwar/maincpu.bin
	$(BIN)/wingwar_script_test build/wingwar $@.tmp
	mv $@.tmp $@
wingwar-recording-seed: build/wingwar/boot.inputs
test-wingwar-recording: build/wingwar/boot.inputs $(BIN)/model1cov $(BIN)/wingwar_native_overlay_test build/gen/wingwar_listing.txt
	$(BIN)/model1cov --game wingwar --replay-inputs build/wingwar/boot.inputs build/wingwar 700 build/cov/wingwar/coverage-recording-seed.txt
	$(BIN)/wingwar_native_overlay_test build/wingwar build/gen/wingwar_map.txt --replay-inputs build/wingwar/boot.inputs

$(BIN)/wingwar_script_test: $(OBJ)/tests/games/wingwar/script_test.o $(GAMES_LINK)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $^ -o $@ $(LDLIBS)
test-wingwar-script: $(BIN)/wingwar_script_test wingwar-regions
	$(BIN)/wingwar_script_test build/wingwar

$(BIN)/wingwar_ram_code_test: $(OBJ)/tests/games/wingwar/ram_code_test.o $(GAMES_LINK)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $^ -o $@ $(LDLIBS)
test-wingwar-ram-code: $(BIN)/wingwar_ram_code_test wingwar-regions
	$(BIN)/wingwar_ram_code_test build/wingwar

$(BIN)/wingwar_native_overlay_test: $(OBJ)/tests/games/wingwar/native_overlay_test.o $(GAMES_LINK) $(call objs,$(RT) $(NATIVE)) $(REC_NONE) $(SLJIT_OBJ) $(CORO_OBJ)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $^ -o $@ $(LDLIBS)
test-wingwar-native-overlays: $(BIN)/wingwar_native_overlay_test build/gen/wingwar_listing.txt wingwar-regions
	$(BIN)/wingwar_native_overlay_test build/wingwar build/gen/wingwar_map.txt
test-wingwar-native-map: $(BIN)/wingwar_native_overlay_test assets/games/wingwar/wingwar_map.txt wingwar-regions
	$(BIN)/wingwar_native_overlay_test build/wingwar assets/games/wingwar/wingwar_map.txt
test-wingwar-native-shared: $(BIN)/wingwar_native_overlay_test vr-regions swa-regions
	$(BIN)/wingwar_native_overlay_test --shared build/vr build/swa

$(OBJ)/tests/games/wingwar/profile_test.o: CXXFLAGS += $(SDL_CFLAGS)
$(BIN)/wingwar_profile_test: $(OBJ)/tests/games/wingwar/profile_test.o $(GAMES_LINK)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $^ -o $@ $(LDLIBS) $(SDL_LIBS)
test-wingwar-profile: $(BIN)/wingwar_profile_test
	$(BIN)/wingwar_profile_test

$(BIN)/wingwar_lod_test: $(OBJ)/tests/games/wingwar/lod_test.o $(GAMES_LINK)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $^ -o $@ $(LDLIBS)
test-wingwar-lod: $(BIN)/wingwar_lod_test wingwar-regions
	$(BIN)/wingwar_lod_test build/wingwar

$(BIN)/wingwar_draw_distance_test: $(OBJ)/tests/games/wingwar/draw_distance_test.o $(GAMES_LINK)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $^ -o $@ $(LDLIBS)
test-wingwar-draw-distance: $(BIN)/wingwar_draw_distance_test wingwar-regions
	$(BIN)/wingwar_draw_distance_test build/wingwar

$(BIN)/wingwar_interpolation_test: $(OBJ)/tests/games/wingwar/interpolation_test.o $(GAMES_LINK)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $^ -o $@ $(LDLIBS)
test-wingwar-interpolation: $(BIN)/wingwar_interpolation_test wingwar-regions
	$(BIN)/wingwar_interpolation_test build/wingwar

$(BIN)/wingwar_boot_test: $(OBJ)/tests/games/wingwar/boot_test.o $(GAMES_LINK)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $^ -o $@ $(LDLIBS)
$(BIN)/wingwar_link_test: $(OBJ)/tests/games/wingwar/link_test.o $(GAMES_LINK) $(call objs,$(RT) $(NATIVE)) $(REC_NONE) $(SLJIT_OBJ) $(CORO_OBJ)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $^ -o $@ $(LDLIBS)
test-wingwar-link: $(BIN)/wingwar_link_test assets/games/wingwar/wingwar_map.txt wingwar-regions
	$(BIN)/wingwar_link_test build/wingwar
	$(BIN)/wingwar_link_test build/wingwar --native assets/games/wingwar/wingwar_map.txt
$(BIN)/wingwar_lan_test: $(OBJ)/tests/games/wingwar/lan_test.o $(GAMES_LINK) $(call objs,$(RT) $(NATIVE)) $(REC_NONE) $(SLJIT_OBJ) $(CORO_OBJ) $(LAN_OBJ)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $^ -o $@ $(LDLIBS) $(LAN_LIBS)
test-wingwar-lan: $(BIN)/wingwar_lan_test wingwar-regions
	$(BIN)/wingwar_lan_test build/wingwar
test-wingwar-local-host-desktop: $(BIN)/wingwar-native wingwar-regions
	python3 tests/games/wingwar/local_host_desktop_test.py $(BIN)/wingwar-native build/wingwar
test-wingwar-lan-desktop: $(BIN)/wingwar-native wingwar-regions
	python3 tests/lan_menu_attract_test.py $(BIN)/wingwar-native build/wingwar 5
	python3 tests/games/wingwar/lan_desktop_test.py $(BIN)/wingwar-native build/wingwar
test-wingwar-boot: $(BIN)/wingwar_boot_test wingwar-regions
	$(BIN)/wingwar_boot_test build/wingwar

test-wingwar-romset: $(BIN)/romset_test wingwar-regions
	$(BIN)/romset_test wingwar roms/wingwar.zip $(IOBOARD2_ZIP) build/wingwar

.PHONY: test-wingwar-profile test-wingwar-lod test-wingwar-draw-distance test-wingwar-interpolation test-wingwar-boot test-wingwar-romset test-wingwar-script test-wingwar-ram-code test-wingwar-native-overlays test-wingwar-native-map test-wingwar-native-shared wingwar-recording-seed test-wingwar-recording test-wingwar-host test-wingwar-sky test-wingwar-link test-wingwar-lan test-wingwar-local-host-desktop test-wingwar-lan-desktop
