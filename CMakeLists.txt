cmake_minimum_required(VERSION 3.20)

# Single source of truth for the version number: the "version" field of vcpkg.json.
# Bumping it there is enough -- PROJECT_VERSION, and through it CPACK_PACKAGE_VERSION
# (see the NSIS section at the bottom), follow along. string(JSON) wants CMake 3.19+,
# which the minimum above already guarantees.
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/vcpkg.json" ALIENORUM_VCPKG_MANIFEST)
string(JSON ALIENORUM_VERSION GET "${ALIENORUM_VCPKG_MANIFEST}" "version")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/vcpkg.json")

project(alienorum VERSION ${ALIENORUM_VERSION} LANGUAGES CXX)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
	set(CMAKE_BUILD_TYPE Release CACHE STRING "Choose the type of build." FORCE)
	set_property(CACHE CMAKE_BUILD_TYPE PROPERTY STRINGS "Debug" "Release" "RelWithDebInfo" "MinSizeRel")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(SDL2 REQUIRED)
find_package(SDL2_image REQUIRED)
if(WIN32 AND DEFINED SDL2IMAGE_JPG AND NOT SDL2IMAGE_JPG)
	message(FATAL_ERROR "SDL2_image JPEG support is required for the bundled galaxy textures.")
endif()
find_package(OpenGL REQUIRED)
find_package(PNG REQUIRED)
find_package(JPEG REQUIRED)
find_package(CURL REQUIRED)
find_package(LibArchive REQUIRED)
find_package(PkgConfig REQUIRED)

# pkg_check_modules(CURLPP REQUIRED curlpp)


add_library(IMGUI STATIC
	src/include/imgui/imgui_demo.cpp
	src/include/imgui/imgui_draw.cpp
	src/include/imgui/imgui_tables.cpp
	src/include/imgui/imgui_widgets.cpp
	src/include/imgui/imgui.cpp
	src/include/imgui/backends/imgui_impl_opengl3.cpp
	src/include/imgui/backends/imgui_impl_sdl2.cpp
)

add_library(ImGuiFileDialog
    src/include/igfd/ImGuiFileDialog.cpp
    src/include/igfd/ImGuiFileDialog.h
    src/include/igfd/ImGuiFileDialogConfig.h
)

add_library(cURLpp
    src/include/cURLpp_single/cURLpp.hpp
)
set_target_properties(cURLpp PROPERTIES LINKER_LANGUAGE CXX)

if(UNIX)
    target_compile_options(ImGuiFileDialog PUBLIC -Wno-unknown-pragmas)
endif()

# PUBLIC so we don't have to do the same for all things that rely on imgui
target_include_directories(IMGUI PUBLIC src/include/imgui)
target_include_directories(ImGuiFileDialog PUBLIC src/include/imgui)

# SDL required for imgui_impl_sld2.cpp
target_link_libraries(IMGUI PUBLIC SDL2::SDL2)

add_library(CLASSES STATIC
	src/classes/fictionalstars.cpp
	src/classes/cat.cpp
	src/classes/giantreflectance.cpp
	src/classes/chemistry.cpp
	src/classes/stellar_catalogs.cpp
	src/classes/celestial.cpp
	src/classes/color.cpp
	src/classes/comet.cpp
	src/classes/cons.cpp
	src/classes/exocons.cpp
	src/classes/galaxy.cpp
	src/classes/misc.cpp
	src/classes/moon.cpp
	src/classes/noise.cpp
	src/classes/patch.cpp
	src/classes/planet.cpp
	src/classes/point.cpp
	src/classes/satellite.cpp
	src/vendor/sgp4/SGP4.cpp
	src/classes/serial.cpp
	src/classes/objectsearch.cpp
	src/classes/universe_catalog.cpp
	src/classes/shore.cpp
	src/classes/condensation.cpp
	src/classes/protoplanetarydisk.cpp
	src/classes/accretion.cpp
	src/classes/planetinference.cpp
	src/classes/planetobservations.cpp
	src/classes/surfacenavigation.cpp
	src/classes/sound.cpp
	src/classes/sscimport.cpp
	src/classes/star.cpp
)

target_include_directories(CLASSES PUBLIC src/classes src/include src/include/imgui src/include/imgui/backends
    ${CURL_INCLUDE_DIRS}
    ${CURLPP_INCLUDE_DIRS})

target_link_libraries(CLASSES $<IF:$<TARGET_EXISTS:SDL2_image::SDL2_image>,SDL2_image::SDL2_image,SDL2_image::SDL2_image-static> JPEG::JPEG PNG::PNG LibArchive::LibArchive
    ${CURL_LIBRARIES}
    cURLpp
    $<IF:$<TARGET_EXISTS:SDL2::SDL2>,SDL2::SDL2,SDL2::SDL2-static>)

add_executable(alienorum
	src/fictionalstars_ui.cpp
	src/dialogs.cpp
	src/globals.cpp
	src/gputex.cpp
	src/housekeeping.cpp
	src/inputs.cpp
	src/loaders.cpp
	src/display_filter.cpp
	src/sphere_impostor.cpp
	src/sunclock_gpu.cpp
	src/scenery_gpu.cpp
    src/plantmesh_gpu.cpp
	src/horizon_ground_gpu.cpp
	src/horizon_terrain_gpu.cpp
	src/horizon_mesh_gpu.cpp
	src/classes/clouds_gpu.cpp
	src/visuals.cpp
	src/windowidle.cpp
	src/alienorum.cpp)

target_link_libraries(alienorum IMGUI CLASSES ImGuiFileDialog)

if(UNIX AND NOT APPLE)
	target_link_libraries(alienorum SDL2_image::SDL2_image OpenGL::GL dl)
elseif(APPLE)
	find_library(OPENGL_FRAMEWORK OpenGL REQUIRED)
	find_library(COCOA_FRAMEWORK Cocoa REQUIRED)
	find_library(IOKIT_FRAMEWORK IOKit REQUIRED)
	find_library(COREVIDEO_FRAMEWORK CoreVideo REQUIRED)

	target_link_libraries(alienorum
		${OPENGL_FRAMEWORK}
		${COCOA_FRAMEWORK}
		${IOKIT_FRAMEWORK}
		${COREVIDEO_FRAMEWORK}
		${CURL_LIBRARIES} 
		${CURLPP_LIBRARIES}
		SDL2_image::SDL2_image
	)
elseif(WIN32)
    target_link_libraries(alienorum
		$<TARGET_NAME_IF_EXISTS:SDL2::SDL2main>
		$<IF:$<TARGET_EXISTS:SDL2::SDL2>,SDL2::SDL2,SDL2::SDL2-static>
		$<IF:$<TARGET_EXISTS:SDL2_image::SDL2_image>,SDL2_image::SDL2_image,SDL2_image::SDL2_image-static>
		OpenGL::GL
		gdi32
		shell32
		winmm
    )
endif()

# Development-only stellar calibration tool.
add_executable(benchmark_stellar_ages EXCLUDE_FROM_ALL tools/benchmark_stellar_ages.cpp)
target_include_directories(benchmark_stellar_ages PRIVATE src/include)
# Standalone numeric terrain regression checks; no display or catalog startup.
add_executable(terrain_elevation_test EXCLUDE_FROM_ALL src/tests/terrain_elevation_test.cpp)
target_link_libraries(terrain_elevation_test PRIVATE PNG::PNG)
add_executable(distant_terrain_lighting_test EXCLUDE_FROM_ALL src/tests/distant_terrain_lighting_test.cpp)
target_link_libraries(distant_terrain_lighting_test PRIVATE PNG::PNG)
add_executable(solar_terrain_test EXCLUDE_FROM_ALL src/tests/solar_terrain_test.cpp)
target_include_directories(solar_terrain_test PRIVATE src/include)
target_link_libraries(solar_terrain_test PRIVATE PNG::PNG)
add_executable(sunclock_terrain_gpu_test EXCLUDE_FROM_ALL src/tests/sunclock_terrain_gpu_test.cpp src/sunclock_gpu.cpp)
target_include_directories(sunclock_terrain_gpu_test PRIVATE src/include)
target_link_libraries(sunclock_terrain_gpu_test PRIVATE IMGUI OpenGL::GL)
add_executable(ring_terrain_occlusion_test EXCLUDE_FROM_ALL src/tests/ring_terrain_occlusion_test.cpp src/sphere_impostor.cpp src/horizon_ground_gpu.cpp)
target_include_directories(ring_terrain_occlusion_test PRIVATE src/include)
target_link_libraries(ring_terrain_occlusion_test PRIVATE IMGUI OpenGL::GL)

# --- Windows installer packaging (see package/build_windows_installer.sh) ---
if(WIN32)
	install(TARGETS alienorum RUNTIME DESTINATION .)

    # One explicit payload for both installer preflight and CMake installation,
    # including the stellar evolution, cool-giant reflection, and calibrated planetary elevation grids.
    # Do not install whole source directories: they contain development artifacts.
    set(runtime_manifest "${CMAKE_SOURCE_DIR}/package/runtime_files.txt")
    install(FILES "${runtime_manifest}" DESTINATION . RENAME installed-runtime.txt)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${runtime_manifest}")
    file(STRINGS "${runtime_manifest}" runtime_files)
    foreach(runtime_file IN LISTS runtime_files)
        if(runtime_file MATCHES "^#" OR runtime_file STREQUAL "")
            continue()
        endif()
        get_filename_component(runtime_directory "${runtime_file}" DIRECTORY)
        if(runtime_directory STREQUAL "")
            set(runtime_directory ".")
        endif()
        install(FILES "${CMAKE_SOURCE_DIR}/${runtime_file}" DESTINATION "${runtime_directory}")
    endforeach()

	set(CPACK_GENERATOR "NSIS")
	set(CPACK_PACKAGE_NAME "Alienorum")
	set(CPACK_PACKAGE_VENDOR "Electronics by Julie")
	set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Astronomy/planetarium software with spaceflight and worldbuilding features.")
	set(CPACK_PACKAGE_VERSION ${PROJECT_VERSION})
	set(CPACK_PACKAGE_INSTALL_DIRECTORY "Alienorum")
	set(CPACK_PACKAGE_EXECUTABLES "alienorum" "Alienorum")
	set(CPACK_NSIS_EXECUTABLES_DIRECTORY ".")
	set(CPACK_NSIS_DISPLAY_NAME "Alienorum")
	set(CPACK_NSIS_PACKAGE_NAME "Alienorum")
	set(CPACK_NSIS_INSTALLED_ICON_NAME "alienorum.exe")
	set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_SOURCE_DIR}/LICENSE")
	set(CPACK_NSIS_MUI_ICON "${CMAKE_SOURCE_DIR}/assets/icon48.ico")
	set(CPACK_NSIS_MUI_UNIICON "${CMAKE_SOURCE_DIR}/assets/icon48.ico")
	set(CPACK_NSIS_ENABLE_UNINSTALL_BEFORE_INSTALL ON)
	set(CPACK_NSIS_MODIFY_PATH OFF)
	include(CPack)
endif()
