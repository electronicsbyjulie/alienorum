#
# Makefile for Linux, Windows, Mac OS. Make sure to install SDL2 (http://www.libsdl.org)
#
# Linux:
#   apt-get install -y libsdl2-dev libsdl2-image-dev libjpeg-dev libpng-dev build-essential libcurl4-openssl-dev libarchive-dev libgtest-dev
#
# Mac OS:
#   brew install sdl2 sdl2_image jpeg png curl archive
#
# MSYS2 (Run in MINGW64 environment):
#   pacman -S mingw-w64-x86_64-SDL2 mingw-w64-x86_64-SDL2_image mingw-w64-x86_64-libjpeg-turbo mingw-w64-x86_64-libpng mingw-w64-x86_64-curl mingw-w64-x86_64-libarchive
#
# Claude Code deletes irreplaceable files and is not PTSD friendly.
#

CPP = g++
CPPFLAGS = -std=c++17 -O2 -MMD -MP -I$(IMGUI_DIR) -I$(IMGUI_DIR)/backends -Wall -Wformat

# Uncomment for debug mode
# CPPFLAGS += -g -DDEBUG -O0

# Uncomment to track down memory errors
# CPPFLAGS += -g -O0 -fsanitize=address -fno-omit-frame-pointer

# For gprof
# example command line:
# gprof bin/alienorum gmon.out > alienorum.output
# CPPFLAGS += -g -pg -DDEBUG

IMGUI_DIR = src/include/imgui
IGFD_DIR = src/include/igfd
CLASSES_DIR = src/classes
TESTS_DIR = src/tests
IMGUI_SRC = $(IMGUI_DIR)/imgui.cpp $(IMGUI_DIR)/imgui_demo.cpp $(IMGUI_DIR)/imgui_draw.cpp $(IMGUI_DIR)/imgui_tables.cpp $(IMGUI_DIR)/imgui_widgets.cpp \
            $(IMGUI_DIR)/backends/imgui_impl_sdl2.cpp $(IMGUI_DIR)/backends/imgui_impl_opengl3.cpp
IGFD_SRC = $(IGFD_DIR)/ImGuiFileDialog.cpp
CLASSES_SRC = $(CLASSES_DIR)/fictionalstars.cpp $(CLASSES_DIR)/point.cpp $(CLASSES_DIR)/cat.cpp $(CLASSES_DIR)/star.cpp $(CLASSES_DIR)/celestial.cpp $(CLASSES_DIR)/color.cpp \
            $(CLASSES_DIR)/chemistry.cpp $(CLASSES_DIR)/giantreflectance.cpp \
            $(CLASSES_DIR)/stellar_catalogs.cpp $(CLASSES_DIR)/surfacenavigation.cpp \
            $(CLASSES_DIR)/misc.cpp $(CLASSES_DIR)/planet.cpp $(CLASSES_DIR)/moon.cpp $(CLASSES_DIR)/galaxy.cpp $(CLASSES_DIR)/comet.cpp \
			$(CLASSES_DIR)/serial.cpp $(CLASSES_DIR)/universe_catalog.cpp $(CLASSES_DIR)/noise.cpp $(CLASSES_DIR)/satellite.cpp $(CLASSES_DIR)/shore.cpp $(CLASSES_DIR)/condensation.cpp $(CLASSES_DIR)/protoplanetarydisk.cpp $(CLASSES_DIR)/accretion.cpp $(CLASSES_DIR)/planetinference.cpp $(CLASSES_DIR)/planetobservations.cpp $(CLASSES_DIR)/patch.cpp \
			$(CLASSES_DIR)/cons.cpp $(CLASSES_DIR)/sscimport.cpp $(CLASSES_DIR)/exocons.cpp $(CLASSES_DIR)/sound.cpp $(CLASSES_DIR)/objectsearch.cpp
TESTS_SRC = $(TESTS_DIR)/stellarage_test.cpp $(TESTS_DIR)/giantreflectance_test.cpp $(TESTS_DIR)/fictionalstars_test.cpp $(TESTS_DIR)/point_test.cpp $(TESTS_DIR)/color_test.cpp \
			$(TESTS_DIR)/known_bugs_regression_test.cpp \
			$(TESTS_DIR)/planes_test.cpp \
			$(TESTS_DIR)/crater_profile_test.cpp \
			$(TESTS_DIR)/objectsearch_test.cpp $(TESTS_DIR)/currentconditions_test.cpp \
			$(TESTS_DIR)/celestial_test.cpp $(TESTS_DIR)/galaxy_test.cpp $(TESTS_DIR)/star_test.cpp \
			$(TESTS_DIR)/planet_test.cpp $(TESTS_DIR)/moon_test.cpp $(TESTS_DIR)/comet_test.cpp \
			$(TESTS_DIR)/satellite_test.cpp $(TESTS_DIR)/cons_test.cpp \
			$(TESTS_DIR)/serial_test.cpp $(TESTS_DIR)/universe_catalog_test.cpp $(TESTS_DIR)/misc_test.cpp $(TESTS_DIR)/cat_test.cpp \
			$(TESTS_DIR)/housekeeping_test.cpp $(TESTS_DIR)/io_performance_test.cpp $(TESTS_DIR)/sound_test.cpp $(TESTS_DIR)/rendering_test.cpp \
			$(TESTS_DIR)/keyboard_shortcuts_test.cpp

BIN = bin
OBJ = obj
OBJIMGUI = $(OBJ)/imgui
OBJIGFD = $(OBJ)/igfd
OBJINT = $(OBJ)/internal
UNAME_S := $(shell uname -s)
LIBS = -lSDL2_image -ljpeg -lpng -lcurl -larchive
LIBS_GTEST = -lgtest -lgtest_main -pthread
LINUX_GL_LIBS = -lGL

# Dynamically track all object files cleanly
IMGUI_OBJS = $(addsuffix .o, $(addprefix $(OBJIMGUI)/, $(basename $(notdir $(IMGUI_SRC)))))
OBJS = $(IMGUI_OBJS)
OBJS += $(addsuffix .o, $(addprefix $(OBJIGFD)/, $(basename $(notdir $(IGFD_SRC)))))
OBJS += $(addsuffix .o, $(addprefix $(OBJINT)/, $(basename $(notdir $(CLASSES_SRC)))))
OBJS += $(OBJINT)/fictionalstars_ui.o $(OBJINT)/globals.o $(OBJINT)/loaders.o $(OBJINT)/housekeeping.o $(OBJINT)/inputs.o \
	$(OBJINT)/dialogs.o $(OBJINT)/visuals.o $(OBJINT)/gputex.o $(OBJINT)/display_filter.o $(OBJINT)/sphere_impostor.o $(OBJINT)/sunclock_gpu.o $(OBJINT)/clouds_gpu.o $(OBJINT)/scenery_gpu.o $(OBJINT)/plantmesh_gpu.o $(OBJINT)/horizon_ground_gpu.o $(OBJINT)/horizon_terrain_gpu.o $(OBJINT)/horizon_mesh_gpu.o

TESTS = $(addprefix $(BIN)/, $(basename $(notdir $(TESTS_SRC))))
OBJS += $(OBJINT)/windowidle.o
OBJS += $(OBJINT)/SGP4.o
TEST_OBJS = $(addprefix $(OBJ)/tests/, $(notdir $(TESTS_SRC:.cpp=.o)))

INCLUDES = -I./src/include -I./$(IMGUI_DIR) -I./$(CLASSES_DIR)
CPPFLAGS += $(INCLUDES)

# Empty in an ordinary build; the tests-asan target below re-enters make with it set. Kept as its
# own variable rather than passing CPPFLAGS on the command line, which would override every
# accumulated -I and sdl2-config flag above rather than adding to them.
SANFLAGS =
CPPFLAGS += $(SANFLAGS)

# Platform-specific configurations
ifeq ($(UNAME_S), Linux)
    ECHO_MESSAGE = "Building for Linux..."
    LIBS += $(LINUX_GL_LIBS) -ldl `sdl2-config --libs`
    CPPFLAGS += `sdl2-config --cflags`
    CFLAGS = $(CPPFLAGS)
endif

ifeq ($(UNAME_S), Darwin)
    ECHO_MESSAGE = "Building for Mac OS..."
    LIBS += -framework OpenGL -framework Cocoa -framework IOKit -framework CoreVideo `sdl2-config --libs`
    # Support both Intel (/usr/local) and Apple Silicon (/opt/homebrew)
    LIBS += -L/usr/local/lib -L/opt/local/lib -L/opt/homebrew/lib
    CPPFLAGS += `sdl2-config --cflags` -I/usr/local/include -I/opt/local/include -I/opt/homebrew/include
    CFLAGS = $(CPPFLAGS)
endif

ifeq ($(OS), Windows_NT)
    ECHO_MESSAGE = "Building for Windows in MinGW..."
    LIBS += -lgdi32 -lopengl32 -limm32 -lshell32 `pkg-config --static --libs sdl2`
    CPPFLAGS += `pkg-config --cflags sdl2`
    CFLAGS = $(CPPFLAGS)
endif

all: $(BIN) $(OBJ) $(OBJIMGUI) $(OBJIGFD) $(OBJINT) objs apps
	@echo $(ECHO_MESSAGE)

# Robust cross-platform directory generation
$(BIN):
	mkdir -p $(BIN)

$(OBJ):
	mkdir -p $(OBJ)

$(OBJIMGUI):
	mkdir -p $(OBJIMGUI)

$(OBJIGFD):
	mkdir -p $(OBJIGFD)

$(OBJINT):
	mkdir -p $(OBJINT)

clean:
	rm -Rf $(OBJ)/tests
	rm -Rf $(OBJINT)/*.o
	rm -Rf $(OBJINT)/*.d
	rm -Rf $(BIN)/*

deepclean:
	rm -Rf $(OBJ)/tests
	rm -Rf $(OBJIMGUI)/*.o
	rm -Rf $(OBJIMGUI)/*.d
	rm -Rf $(OBJIGFD)/*.o
	rm -Rf $(OBJIGFD)/*.d
	rm -Rf $(OBJINT)/*.o
	rm -Rf $(OBJINT)/*.d
	rm -Rf $(BIN)/*

apps: alienorum

$(BIN)/benchmark_stellar_ages: tools/benchmark_stellar_ages.cpp src/classes/stellarevolution.h | $(BIN)
	$(CPP) $< $(CPPFLAGS) -o $@

$(BIN)/rebuild_brown_dwarf_catalog: tools/rebuild_brown_dwarf_catalog.cpp $(OBJS)
	$(CPP) tools/rebuild_brown_dwarf_catalog.cpp $(OBJS) $(CPPFLAGS) $(LIBS) -o $@

$(BIN)/generate_crossref: tools/generate_crossref.cpp $(OBJS) | $(BIN)
	$(CPP) $< $(OBJS) $(CPPFLAGS) $(LIBS) -o $@

$(BIN)/audit_planet_observations: tools/audit_planet_observations.cpp $(OBJS)
	$(CPP) $< $(OBJS) $(CPPFLAGS) $(LIBS) -o $@

$(BIN)/audit_planet_classification: tools/audit_planet_classification.cpp $(OBJS)
	$(CPP) tools/audit_planet_classification.cpp $(OBJS) $(CPPFLAGS) $(LIBS) -o $@

$(BIN)/audit_exoplanet_duplicates: tools/audit_exoplanet_duplicates.cpp $(OBJS)
	$(CPP) tools/audit_exoplanet_duplicates.cpp $(OBJS) $(CPPFLAGS) $(LIBS) -o $@

objs: $(OBJS) $(OBJIMGUI) $(OBJIGFD) $(OBJINT)

# Runs every test binary and does not stop at the first one that fails: a single failing suite used
# to hide the state of every suite after it, which is exactly when you most want to see them. The
# loop walks $(TESTS), so `make OBJ=... BIN=... tests` runs the binaries it just built rather than
# whatever is in bin/. The exit status still reports failure, so a script or a hook can act on it.
tests: $(TESTS)
	@rc=0; for t in $(TESTS); do \
		echo "=== $$t ==="; \
		$$t || rc=1; \
	done; \
	if [ $$rc -eq 0 ]; then echo "=== all test suites passed ==="; \
	else echo "=== SOME TEST SUITES FAILED -- see above ==="; fi; \
	exit $$rc

.PHONY: test-view-modes
test-view-modes: $(BIN)/alienorum
	ALIENORUM_REPLAY_BINARY="$(abspath $(BIN)/alienorum)" python3 tools/test_view_mode_replay.py

# The same test binaries under AddressSanitizer, built into their own obj/ and bin/ so they never
# get mixed up with the ordinary ones. Use this whenever a test crashes, or a result depends on
# which order the tests ran in: a double free, a read past the end of an array, or a write through
# a pointer whose object is gone gets reported where it happens instead of somewhere later. Two of
# the bugs in these tests were found by their crash and nothing else, which is a bad way to find
# out. Slower to build and to run, so it is not what `make tests` does.
tests-asan:
	mkdir -p obj-asan bin-asan
	$(MAKE) OBJ=obj-asan BIN=bin-asan SANFLAGS="-g -O1 -fsanitize=address -fno-omit-frame-pointer" tests

alienorum: $(BIN)/alienorum


%.o:$(IMGUI_DIR)/backends/%.cpp
	$(CPP) $(CPPFLAGS) -c -o $(OBJIMGUI)/$@ $<

$(OBJIMGUI)/imgui_demo.o:$(IMGUI_DIR)/imgui_demo.cpp
	$(CPP) $(IMGUI_DIR)/imgui_demo.cpp $(CPPFLAGS) -c -o $(OBJIMGUI)/imgui_demo.o

$(OBJIMGUI)/imgui_draw.o:$(IMGUI_DIR)/imgui_draw.cpp
	$(CPP) $(IMGUI_DIR)/imgui_draw.cpp $(CPPFLAGS) -c -o $(OBJIMGUI)/imgui_draw.o

$(OBJIMGUI)/imgui_tables.o:$(IMGUI_DIR)/imgui_tables.cpp
	$(CPP) $(IMGUI_DIR)/imgui_tables.cpp $(CPPFLAGS) -c -o $(OBJIMGUI)/imgui_tables.o

$(OBJIMGUI)/imgui_widgets.o:$(IMGUI_DIR)/imgui_widgets.cpp
	$(CPP) $(IMGUI_DIR)/imgui_widgets.cpp $(CPPFLAGS) -c -o $(OBJIMGUI)/imgui_widgets.o

$(OBJIMGUI)/imgui.o:$(IMGUI_DIR)/imgui.cpp
	$(CPP) $(IMGUI_DIR)/imgui.cpp $(CPPFLAGS) -c -o $(OBJIMGUI)/imgui.o

$(OBJIMGUI)/imgui_impl_opengl3.o:$(IMGUI_DIR)/backends/imgui_impl_opengl3.cpp
	$(CPP) $(IMGUI_DIR)/backends/imgui_impl_opengl3.cpp $(CPPFLAGS) -c -o $(OBJIMGUI)/imgui_impl_opengl3.o

$(OBJIMGUI)/imgui_impl_sdl2.o:$(IMGUI_DIR)/backends/imgui_impl_sdl2.cpp
	$(CPP) $(IMGUI_DIR)/backends/imgui_impl_sdl2.cpp $(CPPFLAGS) -c -o $(OBJIMGUI)/imgui_impl_sdl2.o

$(OBJIGFD)/ImGuiFileDialog.o:$(IGFD_DIR)/ImGuiFileDialog.cpp
	$(CPP) $(IGFD_DIR)/ImGuiFileDialog.cpp $(CPPFLAGS) -c -o $(OBJIGFD)/ImGuiFileDialog.o

$(OBJINT)/misc.o: $(CLASSES_DIR)/misc.cpp
	$(CPP) $(CLASSES_DIR)/misc.cpp $(CPPFLAGS) -c -o $(OBJINT)/misc.o

$(OBJINT)/noise.o: $(CLASSES_DIR)/noise.cpp
	$(CPP) $(CLASSES_DIR)/noise.cpp $(CPPFLAGS) -c -o $(OBJINT)/noise.o

$(OBJINT)/patch.o: $(CLASSES_DIR)/patch.cpp
	$(CPP) $(CLASSES_DIR)/patch.cpp $(CPPFLAGS) -c -o $(OBJINT)/patch.o

$(OBJINT)/color.o: $(CLASSES_DIR)/color.cpp
	$(CPP) $(CLASSES_DIR)/color.cpp $(CPPFLAGS) -c -o $(OBJINT)/color.o

$(OBJINT)/fictionalstars.o: $(CLASSES_DIR)/fictionalstars.cpp
	$(CPP) $< $(CPPFLAGS) -c -o $@

$(OBJINT)/universe_catalog.o: $(CLASSES_DIR)/universe_catalog.cpp
	$(CPP) $< $(CPPFLAGS) -c -o $@

$(OBJINT)/point.o: $(CLASSES_DIR)/point.cpp
	$(CPP) $(CLASSES_DIR)/point.cpp $(CPPFLAGS) -c -o $(OBJINT)/point.o

$(OBJINT)/celestial.o: $(CLASSES_DIR)/celestial.cpp
	$(CPP) $(CLASSES_DIR)/celestial.cpp $(CPPFLAGS) -c -o $(OBJINT)/celestial.o

$(OBJINT)/galaxy.o: $(CLASSES_DIR)/galaxy.cpp
	$(CPP) $(CLASSES_DIR)/galaxy.cpp $(CPPFLAGS) -c -o $(OBJINT)/galaxy.o

$(OBJINT)/comet.o: $(CLASSES_DIR)/comet.cpp
	$(CPP) $(CLASSES_DIR)/comet.cpp $(CPPFLAGS) -c -o $(OBJINT)/comet.o

$(OBJINT)/star.o: $(CLASSES_DIR)/star.cpp
	$(CPP) $(CLASSES_DIR)/star.cpp $(CPPFLAGS) -c -o $(OBJINT)/star.o

$(OBJINT)/cons.o: $(CLASSES_DIR)/cons.cpp
	$(CPP) $(CLASSES_DIR)/cons.cpp $(CPPFLAGS) -c -o $(OBJINT)/cons.o

$(OBJINT)/sscimport.o: $(CLASSES_DIR)/sscimport.cpp
	$(CPP) $(CLASSES_DIR)/sscimport.cpp $(CPPFLAGS) -c -o $(OBJINT)/sscimport.o

$(OBJINT)/exocons.o: $(CLASSES_DIR)/exocons.cpp
	$(CPP) $(CLASSES_DIR)/exocons.cpp $(CPPFLAGS) -c -o $(OBJINT)/exocons.o

$(OBJINT)/planet.o: $(CLASSES_DIR)/planet.cpp
	$(CPP) $(CLASSES_DIR)/planet.cpp $(CPPFLAGS) -c -o $(OBJINT)/planet.o

$(OBJINT)/moon.o: $(CLASSES_DIR)/moon.cpp
	$(CPP) $(CLASSES_DIR)/moon.cpp $(CPPFLAGS) -c -o $(OBJINT)/moon.o

$(OBJINT)/satellite.o: $(CLASSES_DIR)/satellite.cpp
	$(CPP) $(CLASSES_DIR)/satellite.cpp $(CPPFLAGS) -c -o $(OBJINT)/satellite.o

$(OBJINT)/planetobservations.o: $(CLASSES_DIR)/planetobservations.cpp
	$(CPP) $< $(CPPFLAGS) -c -o $@

$(OBJINT)/planetinference.o: $(CLASSES_DIR)/planetinference.cpp
	$(CPP) $< $(CPPFLAGS) -c -o $@

$(OBJINT)/condensation.o: $(CLASSES_DIR)/condensation.cpp
	$(CPP) $< $(CPPFLAGS) -c -o $@

$(OBJINT)/protoplanetarydisk.o: $(CLASSES_DIR)/protoplanetarydisk.cpp
	$(CPP) $< $(CPPFLAGS) -c -o $@

$(OBJINT)/accretion.o: $(CLASSES_DIR)/accretion.cpp
	$(CPP) $< $(CPPFLAGS) -c -o $@

$(OBJINT)/shore.o: $(CLASSES_DIR)/shore.cpp
	$(CPP) $(CLASSES_DIR)/shore.cpp $(CPPFLAGS) -c -o $(OBJINT)/shore.o

$(OBJINT)/surfacenavigation.o: $(CLASSES_DIR)/surfacenavigation.cpp
	$(CPP) $(CLASSES_DIR)/surfacenavigation.cpp $(CPPFLAGS) -c -o $(OBJINT)/surfacenavigation.o

$(OBJINT)/cat.o: $(CLASSES_DIR)/cat.cpp
	$(CPP) $(CLASSES_DIR)/cat.cpp $(CPPFLAGS) -c -o $(OBJINT)/cat.o

$(OBJINT)/giantreflectance.o: $(CLASSES_DIR)/giantreflectance.cpp
	$(CPP) $(CLASSES_DIR)/giantreflectance.cpp $(CPPFLAGS) -c -o $(OBJINT)/giantreflectance.o

$(OBJINT)/chemistry.o: $(CLASSES_DIR)/chemistry.cpp
	$(CPP) $(CLASSES_DIR)/chemistry.cpp $(CPPFLAGS) -c -o $(OBJINT)/chemistry.o

$(OBJINT)/stellar_catalogs.o: $(CLASSES_DIR)/stellar_catalogs.cpp
	$(CPP) $(CLASSES_DIR)/stellar_catalogs.cpp $(CPPFLAGS) -c -o $(OBJINT)/stellar_catalogs.o

$(OBJINT)/serial.o: $(CLASSES_DIR)/serial.cpp
	$(CPP) $(CLASSES_DIR)/serial.cpp $(CPPFLAGS) -c -o $(OBJINT)/serial.o

$(OBJINT)/objectsearch.o: $(CLASSES_DIR)/objectsearch.cpp
	$(CPP) $< $(CPPFLAGS) -c -o $@

$(OBJINT)/sound.o: $(CLASSES_DIR)/sound.cpp
	$(CPP) $(CLASSES_DIR)/sound.cpp $(CPPFLAGS) -c -o $(OBJINT)/sound.o

$(OBJINT)/globals.o: src/globals.cpp
	$(CPP) src/globals.cpp $(CPPFLAGS) -c -o $(OBJINT)/globals.o

$(OBJINT)/loaders.o: src/loaders.cpp
	$(CPP) src/loaders.cpp $(CPPFLAGS) -c -o $(OBJINT)/loaders.o

$(OBJINT)/housekeeping.o: src/housekeeping.cpp
	$(CPP) src/housekeeping.cpp $(CPPFLAGS) -c -o $(OBJINT)/housekeeping.o

$(OBJINT)/inputs.o: src/inputs.cpp
	$(CPP) src/inputs.cpp $(CPPFLAGS) -c -o $(OBJINT)/inputs.o

$(OBJINT)/dialogs.o: src/dialogs.cpp
	$(CPP) src/dialogs.cpp $(CPPFLAGS) -c -o $(OBJINT)/dialogs.o

$(OBJINT)/visuals.o: src/visuals.cpp
	$(CPP) src/visuals.cpp $(CPPFLAGS) -c -o $(OBJINT)/visuals.o

$(OBJINT)/windowidle.o: src/windowidle.cpp
	$(CPP) src/windowidle.cpp $(CPPFLAGS) -c -o $(OBJINT)/windowidle.o

$(OBJINT)/gputex.o: src/gputex.cpp
	$(CPP) src/gputex.cpp $(CPPFLAGS) -c -o $(OBJINT)/gputex.o

$(OBJINT)/display_filter.o: src/display_filter.cpp
	$(CPP) src/display_filter.cpp $(CPPFLAGS) -c -o $(OBJINT)/display_filter.o

$(OBJINT)/sphere_impostor.o: src/sphere_impostor.cpp
	$(CPP) src/sphere_impostor.cpp $(CPPFLAGS) -c -o $(OBJINT)/sphere_impostor.o

$(OBJINT)/clouds_gpu.o: src/classes/clouds_gpu.cpp
	$(CPP) src/classes/clouds_gpu.cpp $(CPPFLAGS) -c -o $(OBJINT)/clouds_gpu.o

$(OBJINT)/sunclock_gpu.o: src/sunclock_gpu.cpp
	$(CPP) src/sunclock_gpu.cpp $(CPPFLAGS) -c -o $(OBJINT)/sunclock_gpu.o

$(OBJINT)/horizon_ground_gpu.o: src/horizon_ground_gpu.cpp
	$(CPP) src/horizon_ground_gpu.cpp $(CPPFLAGS) -c -o $(OBJINT)/horizon_ground_gpu.o

$(OBJINT)/horizon_terrain_gpu.o: src/horizon_terrain_gpu.cpp
	$(CPP) src/horizon_terrain_gpu.cpp $(CPPFLAGS) -c -o $(OBJINT)/horizon_terrain_gpu.o

$(OBJINT)/horizon_mesh_gpu.o: src/horizon_mesh_gpu.cpp
	$(CPP) src/horizon_mesh_gpu.cpp $(CPPFLAGS) -c -o $(OBJINT)/horizon_mesh_gpu.o

$(OBJINT)/SGP4.o: src/vendor/sgp4/SGP4.cpp
	$(CPP) $< $(CPPFLAGS) -c -o $@


# Cache test translation units independently, while relinking every suite against changed
# production objects. Generated dependencies cover test fixtures and transitive headers.
$(OBJS): | $(OBJIMGUI) $(OBJIGFD) $(OBJINT)

$(TEST_OBJS): $(OBJ)/tests/%.o: $(TESTS_DIR)/%.cpp
	mkdir -p $(@D)
	$(CPP) $< $(CPPFLAGS) -c -o $@

$(TESTS): $(BIN)/%: $(OBJ)/tests/%.o $(OBJS) | $(BIN)
	$(CPP) $< $(OBJS) $(CPPFLAGS) $(LIBS) $(LIBS_GTEST) -o $@

# gprof requires compiling and linking main code file in one unified command; do not split out.
$(BIN)/alienorum: $(OBJS) src/alienorum.cpp | $(BIN)
	$(CPP) src/alienorum.cpp $(OBJS) $(CPPFLAGS) -o $(BIN)/alienorum $(LIBS) $(GPROF)

# Auto-generated per-object header dependencies (see -MMD -MP above). The leading '-' means
# make won't complain on a clean checkout, before any .d files exist yet.
-include $(OBJS:.o=.d) $(TEST_OBJS:.o=.d)


$(OBJINT)/fictionalstars_ui.o: src/fictionalstars_ui.cpp
	$(CPP) $< $(CPPFLAGS) -c -o $@


$(BIN)/audit_fictional_population: tools/audit_fictional_population.cpp $(OBJS)
	$(CPP) $< $(OBJS) $(CPPFLAGS) $(LIBS) -o $@

$(BIN)/audit_stellar_ages: tools/audit_stellar_ages.cpp $(OBJS) | $(BIN)
	$(CPP) $< $(OBJS) $(CPPFLAGS) $(LIBS) -o $@

$(OBJINT)/plantmesh_gpu.o: src/plantmesh_gpu.cpp
	$(CPP) src/plantmesh_gpu.cpp $(CPPFLAGS) -c -o $(OBJINT)/plantmesh_gpu.o

$(OBJINT)/scenery_gpu.o: src/scenery_gpu.cpp
	$(CPP) src/scenery_gpu.cpp $(CPPFLAGS) -c -o $(OBJINT)/scenery_gpu.o

# Explicit developer benchmark target; excluded from ordinary test builds/runs.
$(OBJ)/tests/performance_benchmark_test.o: $(TESTS_DIR)/performance_benchmark_test.cpp
	mkdir -p $(@D)
	$(CPP) $< $(CPPFLAGS) -c -o $@

$(BIN)/performance_benchmark_test: $(OBJ)/tests/performance_benchmark_test.o $(OBJS) | $(BIN)
	$(CPP) $< $(OBJS) $(CPPFLAGS) $(LIBS) $(LIBS_GTEST) -o $@

-include $(OBJ)/tests/performance_benchmark_test.d
