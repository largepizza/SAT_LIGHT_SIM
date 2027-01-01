# The web build of Sat Light Sim: the same src/ and shaders/, compiled by Emscripten over web/vkwgpu.
#   python web/tools/build.py        (configures, builds, converts the shaders and lists the runtime files)
cmake_minimum_required(VERSION 3.21)
project(SatLightSimWeb LANGUAGES C CXX)
if(NOT EMSCRIPTEN)
    message(FATAL_ERROR "Configure with Emscripten's toolchain file: see web/README.md")
endif()
get_filename_component(REPO "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

# ── Generated sources (as the desktop build makes them) ──────────────────────
file(READ "${REPO}/VERSION" APP_VERSION)
string(STRIP "${APP_VERSION}" APP_VERSION)
set(GEN "${CMAKE_CURRENT_BINARY_DIR}/generated")
configure_file("${REPO}/src/version.h.in" "${GEN}/version.h" @ONLY)
find_package(Git QUIET)
add_custom_target(build_stamp BYPRODUCTS "${GEN}/build_stamp.cpp"
    COMMAND ${CMAKE_COMMAND} "-DGIT=${GIT_EXECUTABLE}" "-DSRC_DIR=${REPO}" "-DOUT=${GEN}/build_stamp.cpp"
            -P "${REPO}/cmake/BuildStamp.cmake")

# ── Header-only dependencies: the desktop build's pins (../CMakeLists.txt) ───
include(FetchContent)
function(web_dep name repo tag)
    FetchContent_Declare(${name} GIT_REPOSITORY ${repo} GIT_TAG ${tag} SOURCE_SUBDIR none)
    FetchContent_MakeAvailable(${name})
    set(${name}_SOURCE_DIR "${${name}_SOURCE_DIR}" PARENT_SCOPE)
endfunction()
web_dep(glm https://github.com/g-truc/glm.git 1.0.1)
web_dep(clay https://github.com/nicbarker/clay.git e6cc36941ab2af5d81107617039d6f527a1c660b)
web_dep(stb https://github.com/nothings/stb.git 6b5799bae8a1fe3792691ef4b72ae26434c3e799)
web_dep(miniaudio https://github.com/mackron/miniaudio.git 0.11.25)
web_dep(nlohmann_json https://github.com/nlohmann/json.git v3.11.3)

# The Vulkan headers only (types and declarations; web/vkwgpu has the code), away from the SDK's other libraries.
if(NOT EXISTS "$ENV{VULKAN_SDK}/Include/vulkan/vulkan.h" AND NOT EXISTS "$ENV{VULKAN_SDK}/include/vulkan/vulkan.h")
    message(FATAL_ERROR "VULKAN_SDK is not set: its headers and slangc are needed")
endif()
foreach(d Include include)
    if(EXISTS "$ENV{VULKAN_SDK}/${d}/vulkan")
        file(COPY "$ENV{VULKAN_SDK}/${d}/vulkan" "$ENV{VULKAN_SDK}/${d}/vk_video" DESTINATION "${CMAKE_CURRENT_BINARY_DIR}/vkinc")
        break()
    endif()
endforeach()

include("${REPO}/cmake/JoinStorms.cmake")
sat_join_storms("${REPO}")       # (web/tools/storm_library.py makes the browser's from it)

# ── The app ──────────────────────────────────────────────────────────────────
file(GLOB_RECURSE SOURCES CONFIGURE_DEPENDS "${REPO}/src/*.cpp")
file(GLOB WEB_SOURCES CONFIGURE_DEPENDS "vkwgpu/*.cpp")
add_executable(satlightsim ${SOURCES} ${WEB_SOURCES} "${GEN}/build_stamp.cpp")
add_dependencies(satlightsim build_stamp)
target_include_directories(satlightsim PRIVATE include "${REPO}/src" "${CMAKE_CURRENT_BINARY_DIR}/vkinc" "${GEN}"
    ${glm_SOURCE_DIR} ${clay_SOURCE_DIR} ${stb_SOURCE_DIR} ${miniaudio_SOURCE_DIR} ${nlohmann_json_SOURCE_DIR}/include)
target_compile_definitions(satlightsim PRIVATE VK_USE_64_BIT_PTR_DEFINES=1 SAT_TERRAIN_STREAM=1)   # distinct handle types on a 32-bit target
set(COMMON -pthread -fwasm-exceptions -msimd128 --use-port=emdawnwebgpu --use-port=contrib.glfw3)
target_compile_options(satlightsim PRIVATE ${COMMON} -O2 -Wno-pthreads-mem-growth -Wno-nontrivial-memcall)
set_target_properties(satlightsim PROPERTIES LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/page/files.js;${CMAKE_CURRENT_SOURCE_DIR}/page/video.js")
target_link_options(satlightsim PRIVATE ${COMMON} -O1 -Wno-pthreads-mem-growth
    "SHELL:--js-library \"${CMAKE_CURRENT_SOURCE_DIR}/page/files.js\""
    "SHELL:--js-library \"${CMAKE_CURRENT_SOURCE_DIR}/page/video.js\""
    -Wl,--wrap=emscripten_futex_wait,--wrap=__syscall_openat,--wrap=clock_gettime
    -Wl,--wrap=pthread_create,--wrap=pthread_join,--wrap=pthread_detach
    -Wl,--wrap=glfwCreateWindow,--wrap=glfwGetWindowSize,--wrap=glfwGetCursorPos,--wrap=glfwSetCursorPos
    -Wl,--wrap=glfwSetCursorPosCallback,--wrap=glfwGetWindowMonitor,--wrap=glfwSetWindowMonitor
    -Wl,--wrap=glfwSetInputMode,--wrap=glfwPollEvents
    -sJSPI                          # a wait suspends main() instead of blocking the page
    -sMALLOC=mimalloc              # dlmalloc has one lock for all threads
    "SHELL:-sPTHREAD_POOL_SIZE=Module.satWorkers" -sDEFAULT_PTHREAD_STACK_SIZE=2MB -sSTACK_SIZE=4MB   # (page/boot.js)
    -sINITIAL_MEMORY=128MB -sALLOW_MEMORY_GROWTH -sMAXIMUM_MEMORY=4GB       # the least; the page makes the memory (boot.js)
    -sABORTING_MALLOC=1             # past 4 GB: stop and say so (page/boot.js), not write through a null pointer
    -sEXIT_RUNTIME=1 -sINVOKE_RUN=1 -sASSERTIONS=1 -sFORCE_FILESYSTEM -lidbfs.js
    -sEXPORTED_RUNTIME_METHODS=FS,IDBFS,ENV,callMain -sINCOMING_MODULE_JS_API=canvas,wasmMemory,preRun,print,printErr,arguments,onExit,onAbort,locateFile,noExitRuntime
    -sENVIRONMENT=web,worker --profiling-funcs)
set_target_properties(satlightsim PROPERTIES SUFFIX ".js")
option(SAT_HEAP_WHO "A measuring build: who holds the program's memory (tools/heap_who.cpp)" OFF)
if(SAT_HEAP_WHO)
    target_sources(satlightsim PRIVATE tools/heap_who.cpp)
    foreach(f malloc calloc realloc free memalign aligned_alloc posix_memalign _Znwm _Znam _ZnwmRKSt9nothrow_t _ZnamRKSt9nothrow_t _ZnwmSt11align_val_t
            _ZnamSt11align_val_t _ZdlPv _ZdaPv _ZdlPvm _ZdaPvm _ZdlPvSt11align_val_t _ZdaPvSt11align_val_t _ZdlPvmSt11align_val_t _ZdaPvmSt11align_val_t)
        target_link_options(satlightsim PRIVATE -Wl,--wrap=${f})
    endforeach()
endif()
