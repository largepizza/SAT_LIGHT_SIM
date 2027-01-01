cmake_minimum_required(VERSION 3.20)

# CMake 4.0 REMOVED compatibility with projects declaring cmake_minimum_required(VERSION <3.5),
# turning what used to be a deprecation warning into a hard configure error. Two of this
# project's FetchContent dependencies still declare one — glfw 3.4 ("3.4...3.28") and
# nlohmann/json v3.11.3 ("3.1...3.14") — so a stock CMake 4 (Homebrew's default on macOS since
# early 2025, and increasingly the Windows/Linux default too) cannot configure this project at
# all. This variable is CMake's own documented escape hatch: it seeds each dependency's
# cmake_minimum_required floor without patching vendored sources or pinning older dep tags.
#
# This is why the macOS setup originally hardcoded an absolute path to a portable CMake 3.31 in
# .vscode/settings.json. That worked around the symptom on exactly one machine, at the cost of
# committing a developer's home directory to the repo. Fixing it here fixes it for every
# machine and every generator, with nothing user-specific to commit.
#
# Unknown to CMake < 3.31, where it is silently ignored — harmless, since those versions still
# accept the old floors natively. Overridable from the command line for anyone who wants to see
# the raw deprecation warnings.
if(NOT DEFINED CMAKE_POLICY_VERSION_MINIMUM)
    set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
endif()

# macOS deployment target — must be set BEFORE project(), which is what bakes LC_BUILD_VERSION
# into every object file. Without it, clang defaults to the BUILD machine's OS version, so a
# binary produced on a macOS 14 CI runner refuses to launch on anything older ("not supported on
# this version of macOS"). 11.0 is the oldest release with both Apple Silicon and MoltenVK
# support, and covers the Monterey (12.x) target hardware. See CMAKE_OSX_ARCHITECTURES in
# CMakePresets.json for the separate arm64/x86_64 question.
if(APPLE AND NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "Minimum macOS version" FORCE)
endif()

# Single source of truth for the version — edit VERSION to cut a release.
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" APP_VERSION)
string(STRIP "${APP_VERSION}" APP_VERSION)           # remove trailing newline
# Re-configure when VERSION changes: without this a bump left version.h and the exe name at the old version
# until someone re-ran cmake by hand (the bottom bar and loading screen kept saying 1.2.0 after the 1.2.1 bump).
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION")
string(REPLACE "." "_" VERSION_UNDERSCORED "${APP_VERSION}")
set(EXE_BASENAME "SAT_LIGHT_SIM_V_${VERSION_UNDERSCORED}")  # e.g. SAT_LIGHT_SIM_V_1_0_0
# Recorded in the cache so a version bump rewrites CMakeCache.txt: VS Code's CMake Tools reloads its target list
# (the status bar's run target) only when that file changes, and cmake leaves it untouched when no entry changed.
# Without this, a reconfigure from the command line left the run button launching the previous version's exe.
set(SAT_EXE_BASENAME "${EXE_BASENAME}" CACHE INTERNAL "Versioned exe name; changes with VERSION")

project(SatLightSim VERSION ${APP_VERSION} LANGUAGES CXX)
message(STATUS "Building ${EXE_BASENAME}")

# Git commit + build date for diagnostics/bug reports (NEW-1). "unknown" for
# source-zip builds with no .git directory so this never fails a from-scratch
# build. Stamped at BUILD time (cmake/BuildStamp.cmake -> generated/build_stamp.cpp,
# the sat_build_stamp target below), "-dirty" when tracked files differ from the
# commit; version.h only declares the accessors.
find_package(Git QUIET)
set(SAT_BUILD_STAMP_CPP "${CMAKE_CURRENT_BINARY_DIR}/generated/build_stamp.cpp")
set(SAT_BUILD_STAMP_CMD ${CMAKE_COMMAND} "-DGIT=${GIT_EXECUTABLE}" "-DSRC_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
    "-DOUT=${SAT_BUILD_STAMP_CPP}" -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/BuildStamp.cmake")
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/generated")
execute_process(COMMAND ${SAT_BUILD_STAMP_CMD})   # so the source exists for the first build
add_custom_target(sat_build_stamp
    COMMAND ${SAT_BUILD_STAMP_CMD}
    BYPRODUCTS "${SAT_BUILD_STAMP_CPP}"
    COMMENT "Build stamp (git commit + date)"
    VERBATIM)

configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/src/version.h.in"
    "${CMAKE_CURRENT_BINARY_DIR}/generated/version.h"
    @ONLY
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Static-link the MSVC runtime (/MT in Release, /MTd in Debug) so the exe
# runs on machines without the Visual C++ Redistributable installed.
# Must be set before FetchContent so GLFW builds with the same runtime.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# Emit compile_commands.json so VS Code IntelliSense knows all include paths and flags
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Vulkan SDK must be installed: https://vulkan.lunarg.com/
find_package(Vulkan REQUIRED)

include(FetchContent)

FetchContent_Declare(
    glfw
    GIT_REPOSITORY https://github.com/glfw/glfw.git
    GIT_TAG 3.4
    GIT_SHALLOW TRUE
)
set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(glfw)

FetchContent_Declare(
    glm
    GIT_REPOSITORY https://github.com/g-truc/glm.git
    GIT_TAG 1.0.1
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(glm)

# Clay UI layout library (single header)
# Disable all example targets so Clay doesn't pull in SDL2, raylib, etc.
set(CLAY_INCLUDE_ALL_EXAMPLES OFF CACHE BOOL "" FORCE)
set(CLAY_INCLUDE_DEMOS        OFF CACHE BOOL "" FORCE)
# Pinned to a commit (clay and stb publish no release tags to pin to). A branch name here makes
# every reconfigure fetch and rebase the checkout onto wherever upstream has moved, which fails
# on a shallow clone and breaks the build tree for a change nobody asked for. A full hash needs
# no network once it is checked out. No GIT_SHALLOW: a shallow clone cannot reach a commit that
# is no longer a branch tip. To update: put the new hash here, deliberately, and rebuild.
FetchContent_Declare(
    clay
    GIT_REPOSITORY https://github.com/nicbarker/clay.git
    GIT_TAG e6cc36941ab2af5d81107617039d6f527a1c660b   # main, 2026-05-20
)
FetchContent_MakeAvailable(clay)

# stb single-header libs (for stb_truetype)
FetchContent_Declare(
    stb
    GIT_REPOSITORY https://github.com/nothings/stb.git
    GIT_TAG 6b5799bae8a1fe3792691ef4b72ae26434c3e799   # master, 2026-11-19
)
FetchContent_MakeAvailable(stb)

# miniaudio — single-header audio engine (MIT). Provides MP3/WAV/FLAC decoding
# and OS audio output with no external dependencies.
FetchContent_Declare(
    miniaudio
    GIT_REPOSITORY https://github.com/mackron/miniaudio.git
    GIT_TAG 0.11.25   # pinned: tracking master broke the update step when upstream moved on
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(miniaudio)

# nlohmann/json — header-only JSON parser (MIT). Used to load constellations.json at runtime.
FetchContent_Declare(
    nlohmann_json
    GIT_REPOSITORY https://github.com/nlohmann/json.git
    GIT_TAG v3.11.3
    GIT_SHALLOW TRUE
)
set(JSON_BuildTests OFF CACHE BOOL "" FORCE)
set(JSON_Install    OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(nlohmann_json)

# VulkanMemoryAllocator (MIT) — single-header Vulkan sub-allocator (include/vk_mem_alloc.h).
# Sub-allocates all GPU images and buffers from large blocks instead of 100+ raw vkAllocateMemory calls.
FetchContent_Declare(
    vma
    GIT_REPOSITORY https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator.git
    GIT_TAG v3.3.0
    GIT_SHALLOW TRUE
    SOURCE_SUBDIR _no_cmakelists
)
FetchContent_MakeAvailable(vma)

# bc7enc_rdo (MIT / public domain) — offline BC7/BC4/BC5/BC1 encoder used only by TexBakeTool (EXCLUDE_FROM_ALL).
FetchContent_Declare(
    bc7enc_rdo
    GIT_REPOSITORY https://github.com/richgel999/bc7enc_rdo.git
    GIT_TAG b9438627eef73a1157e84201b6fa6eb2ffd6d9f0   # master, pinned
    SOURCE_SUBDIR _no_cmakelists
)
FetchContent_MakeAvailable(bc7enc_rdo)

file(GLOB_RECURSE SOURCES CONFIGURE_DEPENDS "src/*.cpp")
add_executable(SatLightSim ${SOURCES})
set_target_properties(SatLightSim PROPERTIES OUTPUT_NAME "${EXE_BASENAME}")
# Keep one versioned exe per output dir: delete the previous versions' SAT_LIGHT_SIM_V_* after each link.
add_custom_command(TARGET SatLightSim POST_BUILD
    COMMAND ${CMAKE_COMMAND} -DDIR=$<TARGET_FILE_DIR:SatLightSim> -DKEEP=${EXE_BASENAME}
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/PruneStaleExes.cmake"
    VERBATIM)
target_include_directories(SatLightSim PRIVATE src ${clay_SOURCE_DIR} ${stb_SOURCE_DIR} ${miniaudio_SOURCE_DIR} ${vma_SOURCE_DIR}/include "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_sources(SatLightSim PRIVATE "${SAT_BUILD_STAMP_CPP}")
add_dependencies(SatLightSim sat_build_stamp)

# MSVC accepts a narrowing conversion in a braced initializer (e.g. a float literal where the
# aggregate member is an int) with only a warning, while GCC/Clang reject it outright — so this
# class of typo passes a local Windows build and only fails in Linux/macOS CI. C4838 is exactly
# that diagnostic; promote it to an error so `cmake --build` catches it on Windows too. Scoped to
# our own sources — the FetchContent deps are separate targets and unaffected.
# SatLightSimFresh compiles the same ${SOURCES}, so it inherits the guarantee transitively.
function(sat_strict_warnings tgt)
    if(MSVC)
        target_compile_options(${tgt} PRIVATE /we4838)
    endif()
endfunction()
sat_strict_warnings(SatLightSim)

# UC6 (RELEASE_v1_1_PLAN.md): screenshot PNG encoding runs on a std::thread. A no-op on MSVC
# (thread support is built into the runtime there), but GCC/Clang on Linux/macOS need an explicit
# pthread link or std::thread silently fails to link.
find_package(Threads REQUIRED)
target_link_libraries(SatLightSim PRIVATE Vulkan::Vulkan glfw glm::glm nlohmann_json::nlohmann_json Threads::Threads)
# Video export (src/VideoEncoder.cpp): Windows Media Foundation's H.264 encoder ships with Windows, so nothing is
# bundled. Elsewhere the recorder pipes to an ffmpeg found on PATH.
if(WIN32)
    target_link_libraries(SatLightSim PRIVATE mfplat mfreadwrite mfuuid ole32)
endif()
# Real ground round the observer from public tiles (docs/subsystems/terrain.md "Streamed elevation", "Streamed ground
# colour"): where there is a fetch (src/TileFetch.cpp; the browser build has its own). The shaders get -DTD_STREAM below.
if(WIN32)
    option(SAT_TERRAIN_STREAM "Stream real elevation and ground colour" ON)
endif()
if(SAT_TERRAIN_STREAM)
    target_link_libraries(SatLightSim PRIVATE winhttp)
    target_compile_definitions(SatLightSim PRIVATE SAT_TERRAIN_STREAM=1)
endif()
# The app icon (assets/icon.png, 16-256 px in app.ico): Explorer's file icon, and GLFW picks the GLFW_ICON
# resource up for the window and the taskbar. Linux sets it at runtime from assets/icon.png (App::initWindow).
# After changing assets/icon.png, regenerate app.ico with `python tools/make_app_ico.py`.
if(WIN32)
    target_sources(SatLightSim PRIVATE resources/windows/app.rc)
endif()

# SatModelTool (lighting overhaul Phase 3): loads, bakes, validates and OBJ-exports satellite
# models from the command line — the same SatModel.cpp the app uses, no Vulkan, no window. The
# authoring loop for data/satellite_models/*.json. Not part of ALL:
#   cmake --build build --target SatModelTool
#   build/Debug/SatModelTool.exe data/satellite_models/hubble.json [--out <dir>]
add_executable(SatModelTool EXCLUDE_FROM_ALL tools/sat_model_tool/main.cpp tools/sat_model_tool/bench_run.cpp tools/sat_model_tool/dump_json.cpp tools/sat_model_tool/pass_eval.cpp
               src/simulations/SatModel.cpp src/simulations/SatPhotometry.cpp src/simulations/SatBenchmark.cpp
               src/simulations/SatBench.cpp src/simulations/SatTrace.cpp)
target_include_directories(SatModelTool PRIVATE src/simulations)
target_link_libraries(SatModelTool PRIVATE glm::glm nlohmann_json::nlohmann_json)
sat_strict_warnings(SatModelTool)

# LunarGlintTool (Moon-base glints, LunarBases.cpp): the single-panel check against the hand formula and the glint
# windows over a span, no Vulkan. Not part of ALL:
#   cmake --build build --config Release --target LunarGlintTool
#   build/Release/LunarGlintTool.exe data/lunar_bases.json [--from 2036-11-22] [--days 730] [--limit 6] [--jitter 1]
add_executable(LunarGlintTool EXCLUDE_FROM_ALL tools/lunar_glint_tool/main.cpp src/simulations/LunarBases.cpp
               src/simulations/SatModel.cpp src/simulations/SatPhotometry.cpp)
target_include_directories(LunarGlintTool PRIVATE src/simulations)
target_link_libraries(LunarGlintTool PRIVATE glm::glm nlohmann_json::nlohmann_json)
sat_strict_warnings(LunarGlintTool)

# SoundTool (ambient sound): runs the soundtrack analysis (MusicAnalysis.cpp — key, tuning curve,
# chords) and renders any AmbientSynth voice to a WAV with keyframed parameters — the offline loop
# for tuning the ambience without launching the app. Not part of ALL:
#   cmake --build build --target SoundTool
#   build/Debug/SoundTool.exe --analyze assets/sound/music/gravity_wave.mp3
#   build/Debug/SoundTool.exe --render pad --out pad.wav --seconds 12 voices=0/0,1/2,6/8,9/0
add_executable(SoundTool EXCLUDE_FROM_ALL tools/sound_tool/main.cpp src/AmbientSynth.cpp src/MusicAnalysis.cpp)
target_include_directories(SoundTool PRIVATE src ${miniaudio_SOURCE_DIR})
target_link_libraries(SoundTool PRIVATE nlohmann_json::nlohmann_json Threads::Threads)
sat_strict_warnings(SoundTool)

# UploadStress (docs/FREEZES.md): the machine-freeze reproducer for the GPU half of the launch —
# SatelliteSim's texture upload path (staging buffer, image + mip blits, submit + wait idle) in a
# loop, with a fresh Vulkan device per cycle by default. No window, no shaders. Not part of ALL:
#   cmake --build build --config Release --target UploadStress
#   build/Release/UploadStress.exe [--set dem|launch] [--device cycle|once] [--gap S] [--minutes M]
add_executable(UploadStress EXCLUDE_FROM_ALL tools/upload_stress/main.cpp)
target_include_directories(UploadStress PRIVATE ${stb_SOURCE_DIR})
target_link_libraries(UploadStress PRIVATE Vulkan::Vulkan)
sat_strict_warnings(UploadStress)

# WeatherTool (weather events, .plans/WEATHER_EVENTS_PLAN.md): the storm catalog (Weather.cpp) and its
# thunderstorm climatology on a synthetic map, no Vulkan: counts, distributions, build costs, determinism:
#   cmake --build build --config Release --target WeatherTool
#   build/Release/WeatherTool.exe            (run from the repository root)
add_executable(WeatherTool EXCLUDE_FROM_ALL tools/weather_tool/main.cpp src/simulations/Weather.cpp
               src/simulations/StormClimatology.cpp)
target_include_directories(WeatherTool PRIVATE src/simulations)
target_link_libraries(WeatherTool PRIVATE glm::glm Threads::Threads)
sat_strict_warnings(WeatherTool)

# BoltTool (lightning channels, issue_20261121_163317): the channel generator (LightningBolt.cpp) without the app:
# branch counts, vertex counts per level of detail, straightness, determinism, the terrain fit; `dump` writes a
# tree's pieces as JSON for tools/bolt_tool/sheet.py (a contact sheet):
#   cmake --build build --config Release --target BoltTool
#   build/Release/BoltTool.exe stats n=200
add_executable(BoltTool EXCLUDE_FROM_ALL tools/bolt_tool/main.cpp src/simulations/LightningBolt.cpp)
target_include_directories(BoltTool PRIVATE src/simulations)
target_link_libraries(BoltTool PRIVATE glm::glm)
sat_strict_warnings(BoltTool)

# PhotoTool (telescope / photo mode, .plans/PHOTO_MODE_PLAN.md 3.7): the sensor library (src/photo: FITS writer, TAN
# WCS, sensor noise model, stacking) without the app or Vulkan. `selftest` prints the library's checks with numbers;
# `demo` writes example FITS files that tools/photo/check_photo_tool.py opens in astropy. Not part of ALL:
#   cmake --build build --config Release --target PhotoTool
#   build/Release/PhotoTool.exe selftest
#   build/Release/PhotoTool.exe demo <folder>
add_executable(PhotoTool EXCLUDE_FROM_ALL tools/photo_tool/main.cpp src/photo/FitsWriter.cpp src/photo/Wcs.cpp
               src/photo/SensorModel.cpp src/photo/Stack.cpp)
target_include_directories(PhotoTool PRIVATE src)
target_link_libraries(PhotoTool PRIVATE Threads::Threads)
sat_strict_warnings(PhotoTool)

# TexBakeTool (rendering backend Phase 1B): offline multithreaded BC7 / BC4 texture baker.
# Converts static uncompressed textures in assets/textures/ to pre-mipped .bc7 / .bc4 (.slbc)
# files with optional embedded CPU previews. Not part of ALL:
#   cmake --build build --config Release --target TexBakeTool
#   build/Release/TexBakeTool.exe [--force]
add_library(bc7enc_lib STATIC EXCLUDE_FROM_ALL "${bc7enc_rdo_SOURCE_DIR}/bc7enc.cpp" "${bc7enc_rdo_SOURCE_DIR}/rgbcx.cpp")
target_include_directories(bc7enc_lib PUBLIC "${bc7enc_rdo_SOURCE_DIR}")
add_executable(TexBakeTool EXCLUDE_FROM_ALL tools/tex_bake_tool/main.cpp)
target_include_directories(TexBakeTool PRIVATE src "${stb_SOURCE_DIR}" "${bc7enc_rdo_SOURCE_DIR}")
target_link_libraries(TexBakeTool PRIVATE bc7enc_lib Threads::Threads)
sat_strict_warnings(TexBakeTool)

# PsfTool (telescope / photo mode optics): the pupil PSF (src/photo/PupilPsf.cpp) without the app: its selftest
# (Airy null, encircled energy, spikes, Strehl, seeing) and `render` (a PSF as PNG + raw float + JSON):
#   cmake --build build --config Release --target PsfTool
#   build/Release/PsfTool.exe selftest
add_executable(PsfTool EXCLUDE_FROM_ALL tools/psf_tool/main.cpp src/photo/PupilPsf.cpp src/photo/PsfFft.cpp)
target_include_directories(PsfTool PRIVATE "${stb_SOURCE_DIR}")
target_link_libraries(PsfTool PRIVATE Threads::Threads)
sat_strict_warnings(PsfTool)

# SkyTool (telescope / photo mode sky): the deep star tiles + faint-star fill (src/photo/StarTiles.cpp) and the
# deep-sky object models (src/photo/DsoModel.cpp) without the app: `selftest <deep-dir> [data/dso_catalog.json]`,
# `time`, and dumps of a cone / a field / an object render that tools/photo/check_sky_libs.py compares with the
# Python references:
#   cmake --build build --config Release --target SkyTool
#   build/Release/SkyTool.exe selftest build/star_cache/deep data/dso_catalog.json
add_executable(SkyTool EXCLUDE_FROM_ALL tools/sky_tool/main.cpp src/photo/StarTiles.cpp src/photo/DsoModel.cpp)
target_link_libraries(SkyTool PRIVATE nlohmann_json::nlohmann_json Threads::Threads)
sat_strict_warnings(SkyTool)

# NebulaTool (telescope / photo mode nebulae): the emission-layer loader (src/photo/NebulaLayers.cpp) without the
# app: one layer or the whole composite on a field as raw float32, and timings. tools/photo/check_nebula_loader.py
# compares its dumps with the Python reference reader (tools/photo/nebula_layers.py):
#   cmake --build build --config Release --target NebulaTool
#   build/dso_venv/Scripts/python tools/photo/check_nebula_loader.py
add_executable(NebulaTool EXCLUDE_FROM_ALL tools/nebula_tool/main.cpp src/photo/NebulaLayers.cpp)
target_include_directories(NebulaTool PRIVATE src "${stb_SOURCE_DIR}")
target_link_libraries(NebulaTool PRIVATE nlohmann_json::nlohmann_json Threads::Threads)
sat_strict_warnings(NebulaTool)

# Photometric accuracy gate (benchmarking milestone M11):
#   cmake --build <build-dir> [--config Release] --target accuracy-gate
# Builds SatModelTool and runs cmake/AccuracyGate.cmake — the one list of model selftests and
# benchmark runs, each within its tolerance or the target fails. CI's Linux job runs it on every
# PR to main (release.yml), so a change that moves a benchmark out of tolerance fails the PR.
add_custom_target(accuracy-gate
    COMMAND ${CMAKE_COMMAND}
        -DTOOL=$<TARGET_FILE:SatModelTool>
        -DSRC_DIR=${CMAKE_CURRENT_SOURCE_DIR}
        -DOUT_DIR=${CMAKE_CURRENT_BINARY_DIR}/accuracy_gate
        -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/AccuracyGate.cmake
    COMMENT "Running the photometric accuracy gate (SatModelTool selftests + benchmarks)"
    VERBATIM
    USES_TERMINAL)
add_dependencies(accuracy-gate SatModelTool)

# miniaudio's CoreAudio backend needs these frameworks explicitly. GLFW's target already
# brings Cocoa/IOKit/CoreFoundation transitively, but not CoreAudio/AudioToolbox — without
# this the link fails with undefined _AudioObjectGetPropertyData etc.
if(APPLE)
    target_link_libraries(SatLightSim PRIVATE
        "-framework CoreFoundation" "-framework CoreAudio" "-framework AudioToolbox")
endif()

# Shader compilation
find_program(GLSLC glslc HINTS "$ENV{VULKAN_SDK}/bin")
if(NOT GLSLC)
    message(FATAL_ERROR "glslc not found. Install the Vulkan SDK and ensure VULKAN_SDK env var is set.")
endif()
# Phase 2: safe spirv-opt pass (dead code/function/branch elimination, SSA, CCP, vector DCE) WITHOUT
# exhaustive inlining (glslc -O/-Os inline huge cloud/sky functions and blow up SPIR-V up to +389%).
find_program(SPIRV_OPT spirv-opt HINTS "$ENV{VULKAN_SDK}/bin")
set(SAT_SPIRV_OPT_FLAGS
    --eliminate-dead-functions
    --eliminate-dead-branches
    --ssa-rewrite
    --ccp
    --simplify-instructions
    --redundancy-elimination
    --eliminate-dead-code-aggressive
    --eliminate-dead-inserts
    --eliminate-dead-const
    --cfg-cleanup
    --combine-access-chains
    --vector-dce
    --eliminate-local-single-store
    --eliminate-local-single-block
    --eliminate-dead-variables
)

set(SHADER_SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/shaders")
set(SHADER_INC_DIR "${SHADER_SRC_DIR}/include")
set(SHADER_OUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/shaders")
file(MAKE_DIRECTORY ${SHADER_OUT_DIR})

file(GLOB SHADERS CONFIGURE_DEPENDS
    "${SHADER_SRC_DIR}/*.vert"
    "${SHADER_SRC_DIR}/*.frag"
    "${SHADER_SRC_DIR}/*.comp"
)

# Shared shader headers live in shaders/include/ with a .glsl extension — a SEPARATE directory
# AND a separate extension, so the glob above never tries to compile one as a standalone
# translation unit. Naming a header .comp, or leaving it in shaders/, breaks the build.
file(GLOB SHADER_HEADERS CONFIGURE_DEPENDS "${SHADER_INC_DIR}/*.glsl")

function(sat_add_shader SPV_OUT SRC_FILE COMMENT_STR)
    set(oneValueArgs MAX_BYTES TIER)
    set(options STRIP)   # drop the debug names (they are not code, but count in MAX_BYTES)
    set(multiValueArgs DEFINES)
    cmake_parse_arguments(ARG "${options}" "${oneValueArgs}" "${multiValueArgs}" ${ARGN})
    # The streamed ground: every reader of the terrain clipmap, its bake and the raster mesh.
    if(SAT_TERRAIN_STREAM AND ("-DTD_CLIPMAP" IN_LIST ARG_DEFINES OR SRC_FILE MATCHES "terrain_clip_bake.comp|terrain_raster.vert|water_land.comp|road_cars.vert"))
        list(APPEND ARG_DEFINES -DTD_STREAM)
    endif()
    set(_opt_cmd "")
    if(SPIRV_OPT)
        set(_strip "")
        if(ARG_STRIP)
            set(_strip --strip-debug)
        endif()
        set(_opt_cmd COMMAND ${SPIRV_OPT} ${SAT_SPIRV_OPT_FLAGS} ${_strip} ${SPV_OUT} -o ${SPV_OUT})
    endif()
    set(_chk_cmd "")
    set(_extra_deps "")
    if(ARG_MAX_BYTES)
        set(_chk_cmd COMMAND ${CMAKE_COMMAND} -DSPV=${SPV_OUT} -DMAX_BYTES=${ARG_MAX_BYTES} -DTIER=${ARG_TIER}
                             -P "${CMAKE_SOURCE_DIR}/cmake/CheckSpvSize.cmake")
        set(_extra_deps "${CMAKE_SOURCE_DIR}/cmake/CheckSpvSize.cmake")
    endif()
    add_custom_command(
        OUTPUT ${SPV_OUT}
        COMMAND ${GLSLC} -I "${SHADER_INC_DIR}" ${ARG_DEFINES} ${SRC_FILE} -o ${SPV_OUT}
        ${_opt_cmd}
        ${_chk_cmd}
        DEPENDS ${SRC_FILE} ${SHADER_HEADERS} ${_extra_deps}
        COMMENT "${COMMENT_STR}"
        VERBATIM
    )
endfunction()

# The weak-hardware sky tiers' SPIR-V budgets (cmake/CheckSpvSize.cmake; CLAUDE.md "Weak-Hardware Sky Tiers"):
# ~10% above the trimmed sizes of 2026-10-06 (lite 199 KB, minimal 41 KB with glslc from SDK 1.4.341 — other
# glslc versions differ by a few percent). The build fails past them. Minimal is counted without its debug names (STRIP;
# they were ~5 KB) since its cloud cover follows the full field's (2026-12-25).
set(SKY_LITE_MAX_BYTES 230400)     # 225 KB
set(SKY_MINIMAL_MAX_BYTES 47104)   # 46 KB
set(SPV_FILES "")
foreach(SHADER ${SHADERS})
    get_filename_component(SHADER_NAME ${SHADER} NAME)
    set(SPV "${SHADER_OUT_DIR}/${SHADER_NAME}.spv")
    if(SHADER_NAME STREQUAL "sat_sky_minimal.frag")
        sat_add_shader(${SPV} ${SHADER} "Compiling shader: ${SHADER_NAME}" STRIP MAX_BYTES ${SKY_MINIMAL_MAX_BYTES} TIER Potato)
    else()
        sat_add_shader(${SPV} ${SHADER} "Compiling shader: ${SHADER_NAME}")
    endif()
    list(APPEND SPV_FILES ${SPV})
endforeach()

# Second compile of sat_sky.frag with -DSKY_LITE — a Planetarium-tier variant (size-checked).
set(SKY_LITE_SPV "${SHADER_OUT_DIR}/sat_sky_lite.frag.spv")
sat_add_shader(${SKY_LITE_SPV} "${SHADER_SRC_DIR}/sat_sky.frag" "Compiling shader: sat_sky.frag (SKY_LITE variant)"
               DEFINES -DSKY_LITE MAX_BYTES ${SKY_LITE_MAX_BYTES} TIER Planetarium)
list(APPEND SPV_FILES ${SKY_LITE_SPV})

# Third compile with -DSKY_ENV: the same renderer seen from a satellite, in HDR (SatEnvProbes).
set(SKY_ENV_SPV "${SHADER_OUT_DIR}/sat_sky_env.frag.spv")
sat_add_shader(${SKY_ENV_SPV} "${SHADER_SRC_DIR}/sat_sky.frag" "Compiling shader: sat_sky.frag (SKY_ENV variant)"
               DEFINES -DSKY_ENV)
list(APPEND SPV_FILES ${SKY_ENV_SPV})

# -DSKY_SENSOR: photo mode's scene as linear radiance into a float32 target (SatelliteSimPhotoScene.cpp), tapped
# after the cloud composite, before the exposure and the tonemap. Two builds, as the eye's inline sky: the procedural
# terrain and the clipmap's (-DTD_CLIPMAP). Neither takes -DSKY_AP_TEX: the half-float AP volume cannot hold a night sky.
set(SKY_SENSOR_SPV "${SHADER_OUT_DIR}/sat_sky_sensor.frag.spv")
sat_add_shader(${SKY_SENSOR_SPV} "${SHADER_SRC_DIR}/sat_sky.frag" "Compiling shader: sat_sky.frag (SKY_SENSOR variant)"
               DEFINES -DSKY_SENSOR)
set(SKY_SENSOR_CLIP_SPV "${SHADER_OUT_DIR}/sat_sky_sensor_clip.frag.spv")
sat_add_shader(${SKY_SENSOR_CLIP_SPV} "${SHADER_SRC_DIR}/sat_sky.frag" "Compiling shader: sat_sky.frag (SKY_SENSOR + TD_CLIPMAP variant)"
               DEFINES -DSKY_SENSOR -DTD_CLIPMAP)
list(APPEND SPV_FILES ${SKY_SENSOR_SPV} ${SKY_SENSOR_CLIP_SPV})

# The cloud march in three passes (cloud_v2_march.comp CV2_STAGE, shaders/include/cv2_rays.glsl): walk, light march, shading.
set(CV2_WALK_SPV "${SHADER_OUT_DIR}/cloud_v2_walk.comp.spv")
sat_add_shader(${CV2_WALK_SPV} "${SHADER_SRC_DIR}/cloud_v2_march.comp" "Compiling shader: cloud_v2_march.comp (walk)"
               DEFINES -DCV2_STAGE=1)
set(CV2_LIGHT_SPV "${SHADER_OUT_DIR}/cloud_v2_light.comp.spv")
sat_add_shader(${CV2_LIGHT_SPV} "${SHADER_SRC_DIR}/cloud_v2_march.comp" "Compiling shader: cloud_v2_march.comp (light)"
               DEFINES -DCV2_STAGE=2)
set(CV2_SHADE_SPV "${SHADER_OUT_DIR}/cloud_v2_shade.comp.spv")
sat_add_shader(${CV2_SHADE_SPV} "${SHADER_SRC_DIR}/cloud_v2_march.comp" "Compiling shader: cloud_v2_march.comp (shade)"
               DEFINES -DCV2_STAGE=3)
list(APPEND SPV_FILES ${CV2_WALK_SPV} ${CV2_LIGHT_SPV} ${CV2_SHADE_SPV})

# Second compile of sat_orbit.comp with -DSAT_CENSUS: the reflector-site census.
set(SAT_CENSUS_SPV "${SHADER_OUT_DIR}/sat_orbit_census.comp.spv")
sat_add_shader(${SAT_CENSUS_SPV} "${SHADER_SRC_DIR}/sat_orbit.comp" "Compiling shader: sat_orbit.comp (SAT_CENSUS variant)"
               DEFINES -DSAT_CENSUS)
list(APPEND SPV_FILES ${SAT_CENSUS_SPV})

# -DSAT_NEAR: a phone's, which takes the satellites from sat_near.comp's list.
set(SAT_NEAR_SPV "${SHADER_OUT_DIR}/sat_orbit_near.comp.spv")
sat_add_shader(${SAT_NEAR_SPV} "${SHADER_SRC_DIR}/sat_orbit.comp" "Compiling shader: sat_orbit.comp (SAT_NEAR variant)"
               DEFINES -DSAT_NEAR)
list(APPEND SPV_FILES ${SAT_NEAR_SPV})
set(SAT_FLARE_NEAR_SPV "${SHADER_OUT_DIR}/sat_flare_near.comp.spv")
sat_add_shader(${SAT_FLARE_NEAR_SPV} "${SHADER_SRC_DIR}/sat_flare.comp" "Compiling shader: sat_flare.comp (SAT_NEAR variant)"
               DEFINES -DSAT_NEAR)
list(APPEND SPV_FILES ${SAT_FLARE_NEAR_SPV})
set(FIREBALLS_PHONE_SPV "${SHADER_OUT_DIR}/kessler_fireballs_phone.comp.spv")
sat_add_shader(${FIREBALLS_PHONE_SPV} "${SHADER_SRC_DIR}/kessler_fireballs.comp" "Compiling shader: kessler_fireballs.comp (PHONE_LIST variant)"
               DEFINES -DPHONE_LIST)
list(APPEND SPV_FILES ${FIREBALLS_PHONE_SPV})
# -DPHONE_PIECES: a phone's, some of the groups a dispatch (SatelliteSim::phoneRest).
foreach(PIECES_SRC glare_cluster water_points sat_rebake cloud_v2_noise)
    set(PIECES_SPV "${SHADER_OUT_DIR}/${PIECES_SRC}_phone.comp.spv")
    sat_add_shader(${PIECES_SPV} "${SHADER_SRC_DIR}/${PIECES_SRC}.comp" "Compiling shader: ${PIECES_SRC}.comp (PHONE_PIECES variant)"
                   DEFINES -DPHONE_PIECES)
    list(APPEND SPV_FILES ${PIECES_SPV})
endforeach()
# -DPHONE_STORMS: a phone's clouds with the thunderstorms in them (SatelliteSimPhoneStorms.cpp).
set(PHONE_STORMS_SPV "${SHADER_OUT_DIR}/phone_cloud_march_storms.comp.spv")
sat_add_shader(${PHONE_STORMS_SPV} "${SHADER_SRC_DIR}/phone_cloud_march.comp" "Compiling shader: phone_cloud_march.comp (PHONE_STORMS variant)"
               DEFINES -DPHONE_STORMS)
list(APPEND SPV_FILES ${PHONE_STORMS_SPV})
# -DOFX_TILE, -DLAY_SMALL: a phone's engine flames and launch trails, into small pictures (SatelliteSimPhoneFx.cpp).
foreach(OFX_STAGE vert frag)
    set(OFX_TILE_SPV "${SHADER_OUT_DIR}/orbital_fx_tile.${OFX_STAGE}.spv")
    sat_add_shader(${OFX_TILE_SPV} "${SHADER_SRC_DIR}/orbital_fx.${OFX_STAGE}" "Compiling shader: orbital_fx.${OFX_STAGE} (OFX_TILE variant)"
                   DEFINES -DOFX_TILE)
    list(APPEND SPV_FILES ${OFX_TILE_SPV})
endforeach()
set(LAY_SMALL_SPV "${SHADER_OUT_DIR}/phone_plume_lay_small.frag.spv")
sat_add_shader(${LAY_SMALL_SPV} "${SHADER_SRC_DIR}/phone_plume_lay.frag" "Compiling shader: phone_plume_lay.frag (LAY_SMALL variant)"
               DEFINES -DLAY_SMALL)
list(APPEND SPV_FILES ${LAY_SMALL_SPV})
# -DSAT_SLOTS with it: the same without a counter that threads share (sat_slots.comp makes the lists).
set(SAT_SLOTS_SPV "${SHADER_OUT_DIR}/sat_orbit_slots.comp.spv")
sat_add_shader(${SAT_SLOTS_SPV} "${SHADER_SRC_DIR}/sat_orbit.comp" "Compiling shader: sat_orbit.comp (SAT_SLOTS variant)"
               DEFINES -DSAT_NEAR -DSAT_SLOTS)
list(APPEND SPV_FILES ${SAT_SLOTS_SPV})

# Third compile of sat_orbit.comp with -DSAT_STATS: satellite light statistics & time-window sweeps.
set(SAT_STATS_SPV "${SHADER_OUT_DIR}/sat_orbit_stats.comp.spv")
sat_add_shader(${SAT_STATS_SPV} "${SHADER_SRC_DIR}/sat_orbit.comp" "Compiling shader: sat_orbit.comp (SAT_STATS variant)"
               DEFINES -DSAT_STATS)
list(APPEND SPV_FILES ${SAT_STATS_SPV})
set(SAT_STATS_PHONE_SPV "${SHADER_OUT_DIR}/sat_orbit_stats_phone.comp.spv")
sat_add_shader(${SAT_STATS_PHONE_SPV} "${SHADER_SRC_DIR}/sat_orbit.comp" "Compiling shader: sat_orbit.comp (SAT_STATS PHONE_PIECES variant)"
               DEFINES -DSAT_STATS -DPHONE_PIECES)
list(APPEND SPV_FILES ${SAT_STATS_PHONE_SPV})

# Fourth compile, -DSAT_STATS -DSAT_SENSOR: photo mode's satellites (sensor position + physical flux per sub-step
# boundary; SatelliteSimPhoto.cpp).
set(SAT_SENSOR_SPV "${SHADER_OUT_DIR}/sat_orbit_sensor.comp.spv")
sat_add_shader(${SAT_SENSOR_SPV} "${SHADER_SRC_DIR}/sat_orbit.comp" "Compiling shader: sat_orbit.comp (SAT_SENSOR variant)"
               DEFINES -DSAT_STATS -DSAT_SENSOR)
list(APPEND SPV_FILES ${SAT_SENSOR_SPV})

# -DCITY_SENSOR: photo mode's far city lights as records of the physical light each point stands for
# (SatelliteSimPhotoCity.cpp), the same lattice as the eye's city sprites.
set(CITY_SENSOR_SPV "${SHADER_OUT_DIR}/city_sprites_sensor.comp.spv")
sat_add_shader(${CITY_SENSOR_SPV} "${SHADER_SRC_DIR}/city_sprites.comp" "Compiling shader: city_sprites.comp (CITY_SENSOR variant)"
               DEFINES -DCITY_SENSOR)
list(APPEND SPV_FILES ${CITY_SENSOR_SPV})

# And -DSKY_ENV -DSKY_REFL: the env renderer along reflected rays of mirror-smooth mesh pixels.
set(SKY_REFL_SPV "${SHADER_OUT_DIR}/sat_sky_refl.frag.spv")
sat_add_shader(${SKY_REFL_SPV} "${SHADER_SRC_DIR}/sat_sky.frag" "Compiling shader: sat_sky.frag (SKY_REFL variant)"
               DEFINES -DSKY_ENV -DSKY_REFL)
list(APPEND SPV_FILES ${SKY_REFL_SPV})

# And -DSKY_TAA: the full sky rendered offscreen with a sub-pixel jitter and its depth as a second colour output.
set(SKY_TAA_SPV "${SHADER_OUT_DIR}/sat_sky_taa.frag.spv")
sat_add_shader(${SKY_TAA_SPV} "${SHADER_SRC_DIR}/sat_sky.frag" "Compiling shader: sat_sky.frag (SKY_TAA variant)"
               DEFINES -DSKY_TAA)
list(APPEND SPV_FILES ${SKY_TAA_SPV})

# The terrain height clipmap's variants (-DTD_CLIPMAP; shaders/include/terrain_clip.glsl) + Phase 4 3D sky_ap LUT (-DSKY_AP_TEX).
set(SKY_CLIP_SPV "${SHADER_OUT_DIR}/sat_sky_clip.frag.spv")
sat_add_shader(${SKY_CLIP_SPV} "${SHADER_SRC_DIR}/sat_sky.frag" "Compiling shader: sat_sky.frag (TD_CLIPMAP + SKY_AP_TEX variant)"
               DEFINES -DTD_CLIPMAP -DSKY_AP_TEX)
list(APPEND SPV_FILES ${SKY_CLIP_SPV})
set(SKY_TAA_CLIP_SPV "${SHADER_OUT_DIR}/sat_sky_taa_clip.frag.spv")
sat_add_shader(${SKY_TAA_CLIP_SPV} "${SHADER_SRC_DIR}/sat_sky.frag" "Compiling shader: sat_sky.frag (SKY_TAA + TD_CLIPMAP + SKY_AP_TEX variant)"
               DEFINES -DSKY_TAA -DTD_CLIPMAP -DSKY_AP_TEX)
list(APPEND SPV_FILES ${SKY_TAA_CLIP_SPV})
set(DEPTH_CLIP_SPV "${SHADER_OUT_DIR}/scene_depth_clip.comp.spv")
sat_add_shader(${DEPTH_CLIP_SPV} "${SHADER_SRC_DIR}/scene_depth.comp" "Compiling shader: scene_depth.comp (TD_CLIPMAP variant)"
               DEFINES -DTD_CLIPMAP)
list(APPEND SPV_FILES ${DEPTH_CLIP_SPV})
# A phone's: it marks what the streamed ground says of a texel, water or land, for the points mirrored in the water.
set(DEPTH_PHONE_SPV "${SHADER_OUT_DIR}/scene_depth_phone.comp.spv")
sat_add_shader(${DEPTH_PHONE_SPV} "${SHADER_SRC_DIR}/scene_depth.comp" "Compiling shader: scene_depth.comp (TD_CLIPMAP + PHONE_PIECES variant)"
               DEFINES -DTD_CLIPMAP -DPHONE_PIECES)
list(APPEND SPV_FILES ${DEPTH_PHONE_SPV})
# What is stood on the ground reads the streamed ground too.
if(SAT_TERRAIN_STREAM)
    foreach(GROUND_USER city_sprites bolt_ground wildfire_ground terrain_probe)
        set(GROUND_CLIP_SPV "${SHADER_OUT_DIR}/${GROUND_USER}_clip.comp.spv")
        sat_add_shader(${GROUND_CLIP_SPV} "${SHADER_SRC_DIR}/${GROUND_USER}.comp" "Compiling shader: ${GROUND_USER}.comp (TD_CLIPMAP variant)"
                       DEFINES -DTD_CLIPMAP)
        list(APPEND SPV_FILES ${GROUND_CLIP_SPV})
    endforeach()
    set(CITY_SENSOR_CLIP_SPV "${SHADER_OUT_DIR}/city_sprites_sensor_clip.comp.spv")
    sat_add_shader(${CITY_SENSOR_CLIP_SPV} "${SHADER_SRC_DIR}/city_sprites.comp" "Compiling shader: city_sprites.comp (CITY_SENSOR + TD_CLIPMAP variant)"
                   DEFINES -DCITY_SENSOR -DTD_CLIPMAP -DTD_CLIP_SET=2)
    list(APPEND SPV_FILES ${CITY_SENSOR_CLIP_SPV})
    # A phone's: only the block of cells under the picture (SatelliteSim::phoneCityBlocks).
    set(CITY_PHONE_SPV "${SHADER_OUT_DIR}/city_sprites_phone.comp.spv")
    sat_add_shader(${CITY_PHONE_SPV} "${SHADER_SRC_DIR}/city_sprites.comp" "Compiling shader: city_sprites.comp (CITY_PHONE + TD_CLIPMAP variant)"
                   DEFINES -DCITY_PHONE -DTD_CLIPMAP)
    list(APPEND SPV_FILES ${CITY_PHONE_SPV})
endif()

# Phase 2 + Phase 4: stencil-masked fullscreen sat_sky.frag variants for Sky TAA (classified per 32x32 tile
# by sky_tile_classify.comp + stamped to S8 stencil by sky_tile.vert): pure sky, pure ocean, and mixed land
# all read the hardware 3D RGBA16F AP+Limb LUT directly (-DSKY_AP_TEX -DSKY_AP_ONLY) with the 430-line N_VIEW loop compiled out.
set(SKY_TAA_ONLY_SPV "${SHADER_OUT_DIR}/sat_sky_taa_only.frag.spv")
sat_add_shader(${SKY_TAA_ONLY_SPV} "${SHADER_SRC_DIR}/sat_sky.frag" "Compiling shader: sat_sky.frag (SKY_TAA + SKY_ONLY + SKY_AP_ONLY variant)"
               DEFINES -DSKY_TAA -DSKY_ONLY -DSKY_AP_TEX -DSKY_AP_ONLY)
set(SKY_TAA_OCEAN_SPV "${SHADER_OUT_DIR}/sat_sky_taa_ocean.frag.spv")
sat_add_shader(${SKY_TAA_OCEAN_SPV} "${SHADER_SRC_DIR}/sat_sky.frag" "Compiling shader: sat_sky.frag (SKY_TAA + SKY_OCEAN_ONLY + SKY_AP_ONLY variant)"
               DEFINES -DSKY_TAA -DSKY_OCEAN_ONLY -DSKY_AP_TEX -DSKY_AP_ONLY)
set(SKY_TAA_TERRAIN_CLIP_SPV "${SHADER_OUT_DIR}/sat_sky_taa_terrain_clip.frag.spv")
sat_add_shader(${SKY_TAA_TERRAIN_CLIP_SPV} "${SHADER_SRC_DIR}/sat_sky.frag" "Compiling shader: sat_sky.frag (SKY_TAA + TD_CLIPMAP + SKY_TERRAIN_ONLY + SKY_AP_ONLY variant)"
               DEFINES -DSKY_TAA -DTD_CLIPMAP -DSKY_AP_TEX -DSKY_AP_ONLY -DSKY_TERRAIN_ONLY)
set(SKY_TAA_MIXED_CLIP_SPV "${SHADER_OUT_DIR}/sat_sky_taa_mixed_clip.frag.spv")
sat_add_shader(${SKY_TAA_MIXED_CLIP_SPV} "${SHADER_SRC_DIR}/sat_sky.frag" "Compiling shader: sat_sky.frag (SKY_TAA + TD_CLIPMAP + SKY_AP_ONLY variant)"
               DEFINES -DSKY_TAA -DTD_CLIPMAP -DSKY_AP_TEX -DSKY_AP_ONLY)
list(APPEND SPV_FILES ${SKY_TAA_ONLY_SPV} ${SKY_TAA_OCEAN_SPV} ${SKY_TAA_TERRAIN_CLIP_SPV} ${SKY_TAA_MIXED_CLIP_SPV})
# The same sky without what the clouds bring (-DSKY_NO_CLOUDS), for a phone while no clouds are drawn (SatelliteSim::skyNoClouds):
# the same picture, less to run.
set(SKY_TAA_CLIP_NC_SPV "${SHADER_OUT_DIR}/sat_sky_taa_nc_clip.frag.spv")
sat_add_shader(${SKY_TAA_CLIP_NC_SPV} "${SHADER_SRC_DIR}/sat_sky.frag" "Compiling shader: sat_sky.frag (SKY_TAA + TD_CLIPMAP + SKY_AP_TEX + SKY_NO_CLOUDS variant)"
               DEFINES -DSKY_TAA -DTD_CLIPMAP -DSKY_AP_TEX -DSKY_NO_CLOUDS)
set(SKY_TAA_NC_SPV "${SHADER_OUT_DIR}/sat_sky_taa_nc.frag.spv")   # (a browser without the textures for the terrain clipmap)
sat_add_shader(${SKY_TAA_NC_SPV} "${SHADER_SRC_DIR}/sat_sky.frag" "Compiling shader: sat_sky.frag (SKY_TAA + SKY_NO_CLOUDS variant)"
               DEFINES -DSKY_TAA -DSKY_NO_CLOUDS)
set(SKY_TAA_ONLY_NC_SPV "${SHADER_OUT_DIR}/sat_sky_taa_nc_only.frag.spv")
sat_add_shader(${SKY_TAA_ONLY_NC_SPV} "${SHADER_SRC_DIR}/sat_sky.frag" "Compiling shader: sat_sky.frag (SKY_TAA + SKY_ONLY + SKY_AP_ONLY + SKY_NO_CLOUDS variant)"
               DEFINES -DSKY_TAA -DSKY_ONLY -DSKY_AP_TEX -DSKY_AP_ONLY -DSKY_NO_CLOUDS)
set(SKY_TAA_OCEAN_NC_SPV "${SHADER_OUT_DIR}/sat_sky_taa_nc_ocean.frag.spv")
sat_add_shader(${SKY_TAA_OCEAN_NC_SPV} "${SHADER_SRC_DIR}/sat_sky.frag" "Compiling shader: sat_sky.frag (SKY_TAA + SKY_OCEAN_ONLY + SKY_AP_ONLY + SKY_NO_CLOUDS variant)"
               DEFINES -DSKY_TAA -DSKY_OCEAN_ONLY -DSKY_AP_TEX -DSKY_AP_ONLY -DSKY_NO_CLOUDS)
set(SKY_TAA_TERRAIN_CLIP_NC_SPV "${SHADER_OUT_DIR}/sat_sky_taa_nc_terrain_clip.frag.spv")
sat_add_shader(${SKY_TAA_TERRAIN_CLIP_NC_SPV} "${SHADER_SRC_DIR}/sat_sky.frag" "Compiling shader: sat_sky.frag (SKY_TAA + TD_CLIPMAP + SKY_TERRAIN_ONLY + SKY_AP_ONLY + SKY_NO_CLOUDS variant)"
               DEFINES -DSKY_TAA -DTD_CLIPMAP -DSKY_TERRAIN_ONLY -DSKY_AP_TEX -DSKY_AP_ONLY -DSKY_NO_CLOUDS)
set(SKY_TAA_MIXED_CLIP_NC_SPV "${SHADER_OUT_DIR}/sat_sky_taa_nc_mixed_clip.frag.spv")
sat_add_shader(${SKY_TAA_MIXED_CLIP_NC_SPV} "${SHADER_SRC_DIR}/sat_sky.frag" "Compiling shader: sat_sky.frag (SKY_TAA + TD_CLIPMAP + SKY_AP_ONLY + SKY_NO_CLOUDS variant)"
               DEFINES -DSKY_TAA -DTD_CLIPMAP -DSKY_AP_TEX -DSKY_AP_ONLY -DSKY_NO_CLOUDS)
# ... and drawn there by a small shader of its own (SatelliteSim::phoneSkyOn), with the terrain's textures and without.
# With them it reads the streamed ground, so a build without the stream (Linux, macOS) keeps sat_sky.frag for that preset.
if(SAT_TERRAIN_STREAM)
    set(SKY_PHONE_CLIP_SPV "${SHADER_OUT_DIR}/sat_sky_phone_clip.frag.spv")
    sat_add_shader(${SKY_PHONE_CLIP_SPV} "${SHADER_SRC_DIR}/sat_sky_phone.frag" "Compiling shader: sat_sky_phone.frag (TD_CLIPMAP variant)"
                   DEFINES -DTD_CLIPMAP)
    list(APPEND SPV_FILES ${SKY_PHONE_CLIP_SPV})
endif()
set(SKY_PHONE_REFL_SPV "${SHADER_OUT_DIR}/sat_sky_phone_refl.frag.spv")   # (what a mirror shows there: recordDeferredReflections)
sat_add_shader(${SKY_PHONE_REFL_SPV} "${SHADER_SRC_DIR}/sat_sky_phone.frag" "Compiling shader: sat_sky_phone.frag (PHONE_REFL variant)"
               DEFINES -DPHONE_REFL)
list(APPEND SPV_FILES ${SKY_PHONE_REFL_SPV})
list(APPEND SPV_FILES ${SKY_TAA_CLIP_NC_SPV} ${SKY_TAA_NC_SPV} ${SKY_TAA_ONLY_NC_SPV} ${SKY_TAA_OCEAN_NC_SPV} ${SKY_TAA_TERRAIN_CLIP_NC_SPV} ${SKY_TAA_MIXED_CLIP_NC_SPV})
set(SKY_AP_NC_SPV "${SHADER_OUT_DIR}/sky_ap_nc.comp.spv")
sat_add_shader(${SKY_AP_NC_SPV} "${SHADER_SRC_DIR}/sky_ap.comp" "Compiling shader: sky_ap.comp (SKY_NO_CLOUDS variant)"
               DEFINES -DSKY_NO_CLOUDS)
list(APPEND SPV_FILES ${SKY_AP_NC_SPV})
set(CLOUD_MARCH_NC_SPV "${SHADER_OUT_DIR}/cloud_march_nc.comp.spv")
sat_add_shader(${CLOUD_MARCH_NC_SPV} "${SHADER_SRC_DIR}/cloud_march.comp" "Compiling shader: cloud_march.comp (SKY_NO_CLOUDS variant)"
               DEFINES -DSKY_NO_CLOUDS)
set(CLOUD_MARCH_GLOW_SPV "${SHADER_OUT_DIR}/cloud_march_nc_glow.comp.spv")   # (nothing but the aurora and the airglow: phoneComposite)
sat_add_shader(${CLOUD_MARCH_GLOW_SPV} "${SHADER_SRC_DIR}/cloud_march.comp" "Compiling shader: cloud_march.comp (SKY_NO_CLOUDS + GLOW_ONLY variant)"
               DEFINES -DSKY_NO_CLOUDS -DGLOW_ONLY)
set(CLOUD_MARCH_AURORA_SPV "${SHADER_OUT_DIR}/cloud_march_nc_aurora.comp.spv")   # (... its noises from a picture: SatelliteSimPhoneAurora.cpp)
sat_add_shader(${CLOUD_MARCH_AURORA_SPV} "${SHADER_SRC_DIR}/cloud_march.comp" "Compiling shader: cloud_march.comp (SKY_NO_CLOUDS + GLOW_ONLY + AURORA_TAB variant)"
               DEFINES -DSKY_NO_CLOUDS -DGLOW_ONLY -DAURORA_TAB)
set(CLOUD_MARCH_TAB_SPV "${SHADER_OUT_DIR}/cloud_march_nc_tab.comp.spv")   # (... and the whole composite with it: a plume or a breakup's dust in view)
sat_add_shader(${CLOUD_MARCH_TAB_SPV} "${SHADER_SRC_DIR}/cloud_march.comp" "Compiling shader: cloud_march.comp (SKY_NO_CLOUDS + AURORA_TAB variant)"
               DEFINES -DSKY_NO_CLOUDS -DAURORA_TAB)
list(APPEND SPV_FILES ${CLOUD_MARCH_NC_SPV} ${CLOUD_MARCH_GLOW_SPV} ${CLOUD_MARCH_AURORA_SPV} ${CLOUD_MARCH_TAB_SPV})
set(FLARE_DOWN_SPV "${SHADER_OUT_DIR}/flare_blur_two_down.comp.spv")   # (a phone's bloom, its second step)
sat_add_shader(${FLARE_DOWN_SPV} "${SHADER_SRC_DIR}/flare_blur_two.comp" "Compiling shader: flare_blur_two.comp (FLARE_DOWN variant)"
               DEFINES -DFLARE_DOWN)
list(APPEND SPV_FILES ${FLARE_DOWN_SPV})
set(SKY_TAA_FAST_SPV "${SHADER_OUT_DIR}/sky_taa_fast.comp.spv")   # (a phone's)
sat_add_shader(${SKY_TAA_FAST_SPV} "${SHADER_SRC_DIR}/sky_taa.comp" "Compiling shader: sky_taa.comp (TAA_FAST variant)"
               DEFINES -DTAA_FAST)
list(APPEND SPV_FILES ${SKY_TAA_FAST_SPV})

# The scene meshes' G-buffer pass: sat_mesh.frag -DMESH_GBUF_PASS (SatMeshRenderer, the deferred mesh pipeline).
foreach(MESH_VARIANT gbuf)
    string(TOUPPER ${MESH_VARIANT} MESH_VARIANT_UC)
    set(MESH_VARIANT_SPV "${SHADER_OUT_DIR}/sat_mesh_${MESH_VARIANT}.frag.spv")
    sat_add_shader(${MESH_VARIANT_SPV} "${SHADER_SRC_DIR}/sat_mesh.frag" "Compiling shader: sat_mesh.frag (${MESH_VARIANT} pass variant)"
                   DEFINES -DMESH_${MESH_VARIANT_UC}_PASS)
    list(APPEND SPV_FILES ${MESH_VARIANT_SPV})
endforeach()

# The sharp-reflection G-buffer: mesh_deferred_light.comp -DMESH_REFL_GBUF (the same sample decode and reflection rule).
set(MESH_REFL_GBUF_SPV "${SHADER_OUT_DIR}/mesh_refl_gbuf.comp.spv")
sat_add_shader(${MESH_REFL_GBUF_SPV} "${SHADER_SRC_DIR}/mesh_deferred_light.comp" "Compiling shader: mesh_deferred_light.comp (MESH_REFL_GBUF variant)"
               DEFINES -DMESH_REFL_GBUF)
list(APPEND SPV_FILES ${MESH_REFL_GBUF_SPV})

# A phone's G-buffer covers only the models' part of the screen (SatMeshRenderer::fitGbuf): the three with -DMESH_WINDOW.
set(MESH_GBUF_WINDOW_SPV "${SHADER_OUT_DIR}/sat_mesh_gbuf_window.frag.spv")
sat_add_shader(${MESH_GBUF_WINDOW_SPV} "${SHADER_SRC_DIR}/sat_mesh.frag" "Compiling shader: sat_mesh.frag (gbuf pass, windowed)"
               DEFINES -DMESH_GBUF_PASS -DMESH_WINDOW)
set(MESH_LIGHT_WINDOW_SPV "${SHADER_OUT_DIR}/mesh_deferred_light_window.comp.spv")
sat_add_shader(${MESH_LIGHT_WINDOW_SPV} "${SHADER_SRC_DIR}/mesh_deferred_light.comp" "Compiling shader: mesh_deferred_light.comp (windowed)"
               DEFINES -DMESH_WINDOW)
set(MESH_REFL_GBUF_WINDOW_SPV "${SHADER_OUT_DIR}/mesh_refl_gbuf_window.comp.spv")
sat_add_shader(${MESH_REFL_GBUF_WINDOW_SPV} "${SHADER_SRC_DIR}/mesh_deferred_light.comp" "Compiling shader: mesh_deferred_light.comp (MESH_REFL_GBUF, windowed)"
               DEFINES -DMESH_REFL_GBUF -DMESH_WINDOW)
list(APPEND SPV_FILES ${MESH_GBUF_WINDOW_SPV} ${MESH_LIGHT_WINDOW_SPV} ${MESH_REFL_GBUF_WINDOW_SPV})
# The search for the models' glints, over the same part (SatelliteSimPhoneGlints.cpp).
set(GLARE_FIND_WINDOW_SPV "${SHADER_OUT_DIR}/glare_find_window.comp.spv")
sat_add_shader(${GLARE_FIND_WINDOW_SPV} "${SHADER_SRC_DIR}/glare_find.comp" "Compiling shader: glare_find.comp (windowed)"
               DEFINES -DGLARE_WINDOW)
list(APPEND SPV_FILES ${GLARE_FIND_WINDOW_SPV})
set(COMET_PHONE_SPV "${SHADER_OUT_DIR}/comet_composite_phone.frag.spv")
sat_add_shader(${COMET_PHONE_SPV} "${SHADER_SRC_DIR}/comet_composite.frag" "Compiling shader: comet_composite.frag (PHONE_PIECES variant)"
               DEFINES -DPHONE_PIECES)
list(APPEND SPV_FILES ${COMET_PHONE_SPV})
set(WATER_VERT_PHONE_SPV "${SHADER_OUT_DIR}/water_points_phone.vert.spv")
sat_add_shader(${WATER_VERT_PHONE_SPV} "${SHADER_SRC_DIR}/water_points.vert" "Compiling shader: water_points.vert (PHONE_PIECES variant)"
               DEFINES -DPHONE_PIECES)
list(APPEND SPV_FILES ${WATER_VERT_PHONE_SPV})
# -DPHONE_LIST: a phone's draws over a visible list that may be a frame old (SatelliteSim::phoneListView).
foreach(LIST_SRC sat_point flare_source)
    set(LIST_SPV "${SHADER_OUT_DIR}/${LIST_SRC}_phone.vert.spv")
    sat_add_shader(${LIST_SPV} "${SHADER_SRC_DIR}/${LIST_SRC}.vert" "Compiling shader: ${LIST_SRC}.vert (PHONE_LIST variant)"
                   DEFINES -DPHONE_LIST)
    list(APPEND SPV_FILES ${LIST_SPV})
endforeach()
set(GLARE_PHONE_SPV "${SHADER_OUT_DIR}/glare_phone.vert.spv")   # (a phone's: the glares' grid read eight tiles at a time)
sat_add_shader(${GLARE_PHONE_SPV} "${SHADER_SRC_DIR}/glare.vert" "Compiling shader: glare.vert (GLARE_GRID_EIGHT variant)"
               DEFINES -DGLARE_GRID_EIGHT)
list(APPEND SPV_FILES ${GLARE_PHONE_SPV})
set(GLARE_FRAG_PHONE_SPV "${SHADER_OUT_DIR}/glare_phone.frag.spv")
sat_add_shader(${GLARE_FRAG_PHONE_SPV} "${SHADER_SRC_DIR}/glare.frag" "Compiling shader: glare.frag (GLARE_GRID_EIGHT variant)"
               DEFINES -DGLARE_GRID_EIGHT)
list(APPEND SPV_FILES ${GLARE_FRAG_PHONE_SPV})

add_custom_target(CompileShaders ALL DEPENDS ${SPV_FILES})
add_dependencies(SatLightSim CompileShaders)

# ── Fresh-settings variant ───────────────────────────────────────────────────
# Same binary as SatLightSim, compiled with SAT_FRESH_SETTINGS so loadSettings()/saveSettings()
# are no-ops: every launch starts from the compiled-in defaults (with a device-seeded graphics
# preset, exactly like a genuine first run), letting the out-of-box UX be tested without deleting
# settings.json by hand. EXCLUDE_FROM_ALL so a normal build never pays the second full compile —
# build it explicitly (or just launch it; VS Code / an IDE will build it on demand):
#   cmake --build build --target SatLightSimFresh
option(SAT_BUILD_FRESH_TARGET "Also expose the fresh-settings (no-persist) executable target" ON)
if(SAT_BUILD_FRESH_TARGET)
    add_executable(SatLightSimFresh EXCLUDE_FROM_ALL ${SOURCES})
    # Stable, version-less name (unlike SatLightSim's "${EXE_BASENAME}") — this is a dev/QA tool
    # that is never shipped, and a fixed path lets .vscode/launch.json point at it directly
    # without breaking every time VERSION is bumped.
    set_target_properties(SatLightSimFresh PROPERTIES OUTPUT_NAME "SatLightSim_FRESH")
    target_compile_definitions(SatLightSimFresh PRIVATE SAT_FRESH_SETTINGS)
    sat_strict_warnings(SatLightSimFresh)
    target_include_directories(SatLightSimFresh PRIVATE src ${clay_SOURCE_DIR} ${stb_SOURCE_DIR} ${miniaudio_SOURCE_DIR} ${vma_SOURCE_DIR}/include "${CMAKE_CURRENT_BINARY_DIR}/generated")
    target_sources(SatLightSimFresh PRIVATE "${SAT_BUILD_STAMP_CPP}")
    add_dependencies(SatLightSimFresh sat_build_stamp)
    target_link_libraries(SatLightSimFresh PRIVATE Vulkan::Vulkan glfw glm::glm nlohmann_json::nlohmann_json Threads::Threads)
    if(WIN32)
        target_link_libraries(SatLightSimFresh PRIVATE mfplat mfreadwrite mfuuid ole32)
        target_sources(SatLightSimFresh PRIVATE resources/windows/app.rc)
    endif()
    if(SAT_TERRAIN_STREAM)
        target_link_libraries(SatLightSimFresh PRIVATE winhttp)
        target_compile_definitions(SatLightSimFresh PRIVATE SAT_TERRAIN_STREAM=1)
    endif()
    if(APPLE)
        target_link_libraries(SatLightSimFresh PRIVATE
            "-framework CoreFoundation" "-framework CoreAudio" "-framework AudioToolbox")
    endif()
    add_dependencies(SatLightSimFresh CompileShaders)
endif()

# Stage the compiled shaders + runtime data/assets/licenses next to a target's exe. Shared by
# SatLightSim and SatLightSimFresh (both land in the same output dir, so whichever builds last
# wins — the content is identical). Keep this the single copy of the list.
function(sat_copy_runtime_files tgt)
    add_custom_command(TARGET ${tgt} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            ${SHADER_OUT_DIR}
            $<TARGET_FILE_DIR:${tgt}>/shaders
        COMMENT "Copying shaders next to ${tgt}"
    )
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/data")
        add_custom_command(TARGET ${tgt} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/data/constellations.schema.json"
                "$<TARGET_FILE_DIR:${tgt}>/constellations.schema.json"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/data/constellations.json"
                "$<TARGET_FILE_DIR:${tgt}>/constellations.json"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/data/reflector_targets.json"
                "$<TARGET_FILE_DIR:${tgt}>/reflector_targets.json"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/data/launches.json"
                "$<TARGET_FILE_DIR:${tgt}>/launches.json"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/data/launch_coasts.json"
                "$<TARGET_FILE_DIR:${tgt}>/launch_coasts.json"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/data/launch_corridors.json"
                "$<TARGET_FILE_DIR:${tgt}>/launch_corridors.json"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/data/geo_satellites.json"
                "$<TARGET_FILE_DIR:${tgt}>/geo_satellites.json"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/data/lunar_bases.json"
                "$<TARGET_FILE_DIR:${tgt}>/lunar_bases.json"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/data/instruments.json"
                "$<TARGET_FILE_DIR:${tgt}>/instruments.json"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/data/dso_catalog.json"
                "$<TARGET_FILE_DIR:${tgt}>/dso_catalog.json"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/data/cities.tsv"
                "$<TARGET_FILE_DIR:${tgt}>/cities.tsv"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/data/observatories.json"
                "$<TARGET_FILE_DIR:${tgt}>/observatories.json"
            COMMENT "Copying data files next to ${tgt}"
        )
        # Satellite geometry models (lighting overhaul Phase 3), referenced from constellations.json
        # by "model": "<id>" and loaded from <exe dir>/satellite_models/<id>.json.
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/data/satellite_models")
            add_custom_command(TARGET ${tgt} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_directory
                    "${CMAKE_CURRENT_SOURCE_DIR}/data/satellite_models"
                    "$<TARGET_FILE_DIR:${tgt}>/satellite_models"
                COMMENT "Copying satellite models next to ${tgt}"
            )
        endif()
        # Roster sets (2026-11-30, data/constellation_sets/<id>.json): rosters a player can switch to at runtime
        # (demonstrators, a 10M benchmark), read from <exe dir>/constellation_sets at startup.
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/data/constellation_sets")
            add_custom_command(TARGET ${tgt} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_directory
                    "${CMAKE_CURRENT_SOURCE_DIR}/data/constellation_sets"
                    "$<TARGET_FILE_DIR:${tgt}>/constellation_sets"
                COMMENT "Copying roster sets next to ${tgt}"
            )
        endif()
        # The default bookmarks (bookmarks.json + <id>.png thumbnails), loaded from <exe dir>/default_bookmarks:
        # they seed a first run's list and the Bookmarks window's "Restore defaults".
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/data/bookmarks")
            add_custom_command(TARGET ${tgt} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_directory
                    "${CMAKE_CURRENT_SOURCE_DIR}/data/bookmarks"
                    "$<TARGET_FILE_DIR:${tgt}>/default_bookmarks"
                COMMENT "Copying default bookmarks next to ${tgt}"
            )
        endif()
        # The prebaked Sun's Fury (2026-10-28, data/kessler/suns_fury_<hash>.pak): the default history's engine
        # events, read from <exe dir>/kessler_prebake when the world's hash matches (SatelliteSimKessler.cpp).
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/data/kessler")
            add_custom_command(TARGET ${tgt} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_directory
                    "${CMAKE_CURRENT_SOURCE_DIR}/data/kessler"
                    "$<TARGET_FILE_DIR:${tgt}>/kessler_prebake"
                COMMENT "Copying the prebaked Sun's Fury next to ${tgt}"
            )
        endif()
    endif()
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/assets")
        add_custom_command(TARGET ${tgt} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${CMAKE_CURRENT_SOURCE_DIR}/assets"
                "$<TARGET_FILE_DIR:${tgt}>/assets"
            COMMENT "Copying assets next to ${tgt}"
        )
    endif()
    # THIRD_PARTY_NOTICES.txt must ship next to the executable in every distributed copy —
    # MIT/zlib library licenses require the license text to travel with the binary, not just
    # live in an in-app tab (see UC2 in RELEASE_v1_1_PLAN.md).
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/THIRD_PARTY_NOTICES.txt")
        add_custom_command(TARGET ${tgt} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/THIRD_PARTY_NOTICES.txt"
                "$<TARGET_FILE_DIR:${tgt}>/THIRD_PARTY_NOTICES.txt"
            COMMENT "Copying THIRD_PARTY_NOTICES.txt next to ${tgt}"
        )
    endif()
endfunction()

# ── Runtime-file sync (assets / data / satellite models / notices) ─────────────────────────────
# The POST_BUILD copies above run only when the target actually relinks, which makes them useless for
# a file the build otherwise ignores. That is the "my change is not in the sim" trap: regenerate an
# icon with tools/make_icons.py (or edit constellations.json), build, and nothing relinks — so the exe
# keeps loading the OLD file sitting next to it, with no error anywhere. These stamp targets DEPEND on
# the files themselves, so any content change re-syncs the output directory on the next build even
# when no C++ changed. The `CONFIGURE_DEPENDS` globs make cmake re-run when files are added or removed
# (a brand-new icon PNG), which a plain POST_BUILD copy also misses.
include(cmake/JoinStorms.cmake)
sat_join_storms("${CMAKE_CURRENT_SOURCE_DIR}")
function(sat_sync_runtime_sources tgt)
    set(sync_files "")
    set(sync_copies "")
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/assets")
        file(GLOB_RECURSE _assets CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/assets/*")
        list(APPEND sync_files ${_assets})
        list(APPEND sync_copies
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${CMAKE_CURRENT_SOURCE_DIR}/assets"
                "$<TARGET_FILE_DIR:${tgt}>/assets")
    endif()
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/data/satellite_models")
        file(GLOB_RECURSE _models CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/data/satellite_models/*")
        list(APPEND sync_files ${_models})
        list(APPEND sync_copies
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${CMAKE_CURRENT_SOURCE_DIR}/data/satellite_models"
                "$<TARGET_FILE_DIR:${tgt}>/satellite_models")
    endif()
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/data/constellation_sets")
        file(GLOB_RECURSE _sets CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/data/constellation_sets/*")
        list(APPEND sync_files ${_sets})
        list(APPEND sync_copies
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${CMAKE_CURRENT_SOURCE_DIR}/data/constellation_sets"
                "$<TARGET_FILE_DIR:${tgt}>/constellation_sets")
    endif()
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/data/bookmarks")
        file(GLOB_RECURSE _bookmarks CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/data/bookmarks/*")
        list(APPEND sync_files ${_bookmarks})
        list(APPEND sync_copies
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${CMAKE_CURRENT_SOURCE_DIR}/data/bookmarks"
                "$<TARGET_FILE_DIR:${tgt}>/default_bookmarks")
    endif()
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/data/kessler")
        file(GLOB_RECURSE _kessler CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/data/kessler/*")
        list(APPEND sync_files ${_kessler})
        list(APPEND sync_copies
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${CMAKE_CURRENT_SOURCE_DIR}/data/kessler"
                "$<TARGET_FILE_DIR:${tgt}>/kessler_prebake")
    endif()
    foreach(f data/constellations.json data/constellations.schema.json data/reflector_targets.json data/launches.json
              data/launch_coasts.json data/launch_corridors.json data/geo_satellites.json data/lunar_bases.json data/cities.tsv
              data/instruments.json data/dso_catalog.json data/observatories.json
              THIRD_PARTY_NOTICES.txt)
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${f}")
            list(APPEND sync_files "${CMAKE_CURRENT_SOURCE_DIR}/${f}")
            list(APPEND sync_copies
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${CMAKE_CURRENT_SOURCE_DIR}/${f}"
                    "$<TARGET_FILE_DIR:${tgt}>/")
        endif()
    endforeach()

    if(sync_files)
        set(_stamp "${CMAKE_CURRENT_BINARY_DIR}/${tgt}_runtime.stamp")
        add_custom_command(OUTPUT "${_stamp}"
            ${sync_copies}
            COMMAND ${CMAKE_COMMAND} -E touch "${_stamp}"
            DEPENDS ${sync_files}
            COMMENT "Syncing runtime files next to ${tgt}")
        add_custom_target(${tgt}_runtime DEPENDS "${_stamp}")
        add_dependencies(${tgt} ${tgt}_runtime)
    endif()
endfunction()

# ── Screenshots outlive the build tree ────────────────────────────────────────────────────────
# The app writes user screenshots to <exe dir>/screenshots (SatelliteSim::requestScreenshot) — i.e.
# inside the build tree: build-win-release/Release/screenshots for the windows-release preset.
# release.bat deletes build-win-release/ outright before every release build (`rmdir /s /q`), and a
# hand "delete the build dir and reconfigure" does the same, so screenshots taken to test a build
# died with it. This keeps that path a *link* to the source-tree screenshots/ directory instead, and
# recreates the link whenever the build tree is regenerated.
#
# A custom target with no OUTPUT file is never "up to date", so the script runs on every build and
# repairs the link if it was deleted — while a normal build costs it only one file read (it prints
# nothing unless it actually does something). It runs BEFORE the exe target (add_dependencies) and
# pre-creates the output directory, so the POST_BUILD copies and the linker always have somewhere to
# write. cmake/EnsureScreenshotDir.cmake holds the rationale and the migration behaviour.
function(sat_ensure_screenshot_dir tgt)
    add_custom_target(${tgt}_screenshots
        COMMAND ${CMAKE_COMMAND}
            -DRUNTIME_DIR=$<TARGET_FILE_DIR:${tgt}>
            -DSHOT_DIR=${CMAKE_CURRENT_SOURCE_DIR}/screenshots
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/EnsureScreenshotDir.cmake
        VERBATIM)
    add_dependencies(${tgt} ${tgt}_screenshots)
endfunction()

# ── User data outlives the build tree ─────────────────────────────────────────────────────────
# Same problem as the screenshots, for everything else the app writes next to its exe: settings.json,
# reports/, perf_profiles/, bookmarks/, cinematics/. An always-run target writes
# <exe dir>/user_data_dir.txt naming SAT_DEV_USER_DATA_DIR, which Paths::userDataDir() then uses, so
# every build tree shares one user data folder and release.bat's wipe loses nothing. Not packaged
# (cmake/PackageRelease.cmake is a whitelist). Set it to an empty string to keep user data next to
# the exe. cmake/EnsureUserDataDir.cmake has the migration rule.
set(SAT_DEV_USER_DATA_DIR "${CMAKE_CURRENT_SOURCE_DIR}/user_data" CACHE PATH
    "Dev builds keep the app's user data (settings, reports, perf logs) here instead of next to the exe; empty = next to the exe")
function(sat_ensure_user_data_dir tgt)
    if(SAT_DEV_USER_DATA_DIR STREQUAL "")
        return()
    endif()
    add_custom_target(${tgt}_userdata
        COMMAND ${CMAKE_COMMAND}
            -DRUNTIME_DIR=$<TARGET_FILE_DIR:${tgt}>
            -DDATA_DIR=${SAT_DEV_USER_DATA_DIR}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/EnsureUserDataDir.cmake
        VERBATIM)
    add_dependencies(${tgt} ${tgt}_userdata)
endfunction()

sat_copy_runtime_files(SatLightSim)
sat_sync_runtime_sources(SatLightSim)
sat_ensure_screenshot_dir(SatLightSim)
sat_ensure_user_data_dir(SatLightSim)
if(SAT_BUILD_FRESH_TARGET)
    sat_copy_runtime_files(SatLightSimFresh)
    sat_sync_runtime_sources(SatLightSimFresh)
    sat_ensure_screenshot_dir(SatLightSimFresh)
endif()

# ── Release packaging ─────────────────────────────────────────────────────────
#   cmake --build <build-dir> --config Release --target package-release
#
# Stages the shippable tree and archives it to dist/. Not part of ALL, so a normal build is
# unaffected. cmake/PackageRelease.cmake holds the actual copy list — CI (release.yml) and
# release.bat both call this target instead of maintaining their own copies of it.
#
# PLATFORM_TAG names the archive. On macOS it distinguishes a universal binary from a
# single-architecture one, because those are NOT interchangeable on a player's machine: an
# arm64-only build on an Intel Mac dies with "Bad CPU type in executable" before main() runs.
if(WIN32)
    set(SATLIGHT_PLATFORM_TAG "Windows")
elseif(APPLE)
    list(LENGTH CMAKE_OSX_ARCHITECTURES _osx_arch_count)
    if(_osx_arch_count GREATER 1)
        set(SATLIGHT_PLATFORM_TAG "macOS_universal")
    elseif(CMAKE_OSX_ARCHITECTURES)
        set(SATLIGHT_PLATFORM_TAG "macOS_${CMAKE_OSX_ARCHITECTURES}")
    else()
        set(SATLIGHT_PLATFORM_TAG "macOS_${CMAKE_HOST_SYSTEM_PROCESSOR}")
    endif()
else()
    set(SATLIGHT_PLATFORM_TAG "Linux")
endif()

# Bundling the Vulkan loader + MoltenVK only makes sense on macOS, where there is no system
# Vulkan at all. Windows and Linux both get a loader from the GPU driver / distro package.
set(SATLIGHT_PACKAGE_VULKAN_SDK "")
if(APPLE)
    set(SATLIGHT_PACKAGE_VULKAN_SDK "$ENV{VULKAN_SDK}")
endif()

add_custom_target(package-release
    COMMAND ${CMAKE_COMMAND}
        -DEXE_FILE=$<TARGET_FILE:SatLightSim>
        -DRUNTIME_DIR=$<TARGET_FILE_DIR:SatLightSim>
        -DSRC_DIR=${CMAKE_CURRENT_SOURCE_DIR}
        -DOUT_DIR=${CMAKE_CURRENT_SOURCE_DIR}/dist
        -DAPP_VERSION=${APP_VERSION}
        -DEXE_BASENAME=${EXE_BASENAME}
        -DPLATFORM_TAG=${SATLIGHT_PLATFORM_TAG}
        -DVULKAN_SDK_DIR=${SATLIGHT_PACKAGE_VULKAN_SDK}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/PackageRelease.cmake
    COMMENT "Packaging release archive into dist/"
    VERBATIM
)
# add_custom_target's own DEPENDS takes FILES, not targets — the target ordering has to come
# from add_dependencies, or `--target package-release` would happily archive a stale exe.
add_dependencies(package-release SatLightSim)
