cmake_minimum_required(VERSION 3.28)
project(VulkanEngine LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# ---------------------------------------------------------------------------
# Vulkan SDK (headers, volk, glslc, validation layers)
# ---------------------------------------------------------------------------
find_package(Vulkan 1.3 REQUIRED COMPONENTS glslc)

add_library(volk STATIC ${Vulkan_INCLUDE_DIR}/Volk/volk.c)
target_include_directories(volk PUBLIC ${Vulkan_INCLUDE_DIR}/Volk)
target_link_libraries(volk PUBLIC Vulkan::Headers)

# ---------------------------------------------------------------------------
# Third-party libraries (downloaded at configure time)
# ---------------------------------------------------------------------------
include(FetchContent)

set(GLFW_BUILD_DOCS     OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_TESTS    OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(GLFW_INSTALL        OFF CACHE BOOL "" FORCE)
FetchContent_Declare(glfw
    GIT_REPOSITORY https://github.com/glfw/glfw.git
    GIT_TAG        3.4
    GIT_SHALLOW    TRUE)

FetchContent_Declare(glm
    GIT_REPOSITORY https://github.com/g-truc/glm.git
    GIT_TAG        1.0.1
    GIT_SHALLOW    TRUE)

# Dear ImGui (docking branch) - editor UI
FetchContent_Declare(imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG        v1.91.9b-docking
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  _not_a_dir)

# ImGuizmo - translate/rotate/scale gizmos
FetchContent_Declare(imguizmo
    GIT_REPOSITORY https://github.com/CedricGuillemet/ImGuizmo.git
    GIT_TAG        5b473bc30438dc128520b90b688745bca85c4a91
    SOURCE_SUBDIR  _not_a_dir)

# nlohmann/json - scene files
FetchContent_Declare(json
    URL https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz
    DOWNLOAD_NO_EXTRACT FALSE
    SYSTEM)

# Jolt - rigid-body physics
set(USE_STATIC_MSVC_RUNTIME_LIBRARY OFF CACHE BOOL "" FORCE)
set(OVERRIDE_CXX_FLAGS              OFF CACHE BOOL "" FORCE)
set(ENABLE_ALL_WARNINGS             OFF CACHE BOOL "" FORCE)
# Must match the rest of the program: without this, Jolt is built with another layout of std::exception,
# the linker mixes the two, and throwing any exception corrupts memory.
set(CPP_EXCEPTIONS_ENABLED          ON  CACHE BOOL "" FORCE)
# Measuring tools of Jolt itself, which cost time in every step.
set(PROFILER_IN_DEBUG_AND_RELEASE        OFF CACHE BOOL "" FORCE)
set(DEBUG_RENDERER_IN_DEBUG_AND_RELEASE  OFF CACHE BOOL "" FORCE)
FetchContent_Declare(jolt
    GIT_REPOSITORY https://github.com/jrouwe/JoltPhysics.git
    GIT_TAG        v5.3.0
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  Build
    SYSTEM)

# EnTT - entity component system
FetchContent_Declare(entt
    GIT_REPOSITORY https://github.com/skypjack/entt.git
    GIT_TAG        v4.0.0
    GIT_SHALLOW    TRUE
    SYSTEM)

# Vulkan Memory Allocator - many buffers and images in few blocks of GPU memory
FetchContent_Declare(vma
    GIT_REPOSITORY https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator.git
    GIT_TAG        v3.4.0
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  _not_a_dir)

# cgltf - glTF parser
FetchContent_Declare(cgltf
    GIT_REPOSITORY https://github.com/jkuhlmann/cgltf.git
    GIT_TAG        v1.15
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  _not_a_dir)

# cpp-httplib - HTTP for the MCP server; stb - reading and writing images
FetchContent_Declare(httplib
    GIT_REPOSITORY https://github.com/yhirose/cpp-httplib.git
    GIT_TAG        v0.72.0
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  _not_a_dir)
FetchContent_Declare(stb
    GIT_REPOSITORY https://github.com/nothings/stb.git
    GIT_TAG        21866938dc8288aec83f31bb02e655a0d3847cd7
    SOURCE_SUBDIR  _not_a_dir)

# Decoders for compressed glTF files. meshoptimizer - EXT/KHR_meshopt_compression
set(MESHOPT_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(meshoptimizer
    GIT_REPOSITORY https://github.com/zeux/meshoptimizer.git
    GIT_TAG        v1.3
    GIT_SHALLOW    TRUE
    SYSTEM)

# Fetches only some folders of a repository: these two contain hundreds of megabytes of test files and demos.
find_package(Git REQUIRED)
function(declare_sparse name url tag folders)
    FetchContent_Declare(${name}
        DOWNLOAD_COMMAND ${CMAKE_COMMAND} -E rm -rf <SOURCE_DIR>
        COMMAND ${GIT_EXECUTABLE} -c advice.detachedHead=false clone --quiet --depth 1 --filter=blob:none --sparse --branch ${tag} ${url} <SOURCE_DIR>
        COMMAND ${GIT_EXECUTABLE} -C <SOURCE_DIR> sparse-checkout set ${folders}
        ${ARGN})
endfunction()
# draco - KHR_draco_mesh_compression; basisu - KTX2 textures (KHR_texture_basisu)
set(DRACO_INSTALL OFF CACHE BOOL "" FORCE)
declare_sparse(draco  https://github.com/google/draco.git 1.5.9 "src;cmake" EXCLUDE_FROM_ALL SYSTEM)
declare_sparse(basisu https://github.com/BinomialLLC/basis_universal.git v2_1_0r "transcoder;zstd" SOURCE_SUBDIR _not_a_dir)

# miniaudio - sound card and audio files; with stb_vorbis for .ogg
declare_sparse(miniaudio https://github.com/mackron/miniaudio.git 0.11.26 "extras" SOURCE_SUBDIR _not_a_dir)

# Python for the scripts of games: headers and import library from one package, what is shipped from the other. Nothing has to be installed.
set(PYTHON_VERSION 3.14.11)
set(PYTHON_NAME    python314)
FetchContent_Declare(python_dev
    URL           https://api.nuget.org/v3-flatcontainer/python/${PYTHON_VERSION}/python.${PYTHON_VERSION}.nupkg
    URL_HASH      SHA256=8a4fa1ea5416120d30b6488ac4757cd0ccca3f132e3b7da22d696ccad30090ae
    DOWNLOAD_NAME python_dev.zip
    SOURCE_SUBDIR _not_a_dir)
FetchContent_Declare(python_embed
    URL           https://www.python.org/ftp/python/${PYTHON_VERSION}/python-${PYTHON_VERSION}-embed-amd64.zip
    URL_HASH      SHA256=52b9775fe08eb7344068fb2ea161482cd78fdccbbe921603271cd60aaaec5964
    SOURCE_SUBDIR _not_a_dir)
# nanobind - functions of the engine for Python
FetchContent_Declare(nanobind
    GIT_REPOSITORY https://github.com/wjakob/nanobind.git
    GIT_TAG        v3.1.0
    GIT_SHALLOW    TRUE
    GIT_SUBMODULES ext/robin_map
    SOURCE_SUBDIR  _not_a_dir)

FetchContent_MakeAvailable(vma glfw glm imgui imguizmo json jolt entt httplib stb cgltf meshoptimizer draco basisu miniaudio python_dev python_embed nanobind)

add_library(nanobind STATIC ${nanobind_SOURCE_DIR}/src/nb_combined.cpp)
target_include_directories(nanobind SYSTEM PUBLIC ${nanobind_SOURCE_DIR}/include ${python_dev_SOURCE_DIR}/tools/include PRIVATE ${nanobind_SOURCE_DIR}/ext/robin_map/include)
target_compile_definitions(nanobind PRIVATE NB_BUILD _CRT_SECURE_NO_WARNINGS $<$<NOT:$<CONFIG:Debug>>:NB_COMPACT_ASSERTIONS> PUBLIC Py_NO_LINK_LIB)
target_link_directories(nanobind PUBLIC ${python_dev_SOURCE_DIR}/tools/libs)
target_link_libraries(nanobind PUBLIC ${PYTHON_NAME})
if(MSVC)
    target_compile_options(nanobind PRIVATE /w /utf-8)
endif()

add_library(miniaudio STATIC src/audio/Miniaudio.c)
target_include_directories(miniaudio SYSTEM PUBLIC ${miniaudio_SOURCE_DIR})
target_compile_definitions(miniaudio PUBLIC MA_NO_ENCODING MA_NO_GENERATION MA_NO_RESOURCE_MANAGER MA_NO_NODE_GRAPH MA_NO_ENGINE)
if(MSVC)
    target_compile_options(miniaudio PRIVATE /w)
endif()

add_library(basisu_transcoder STATIC ${basisu_SOURCE_DIR}/transcoder/basisu_transcoder.cpp ${basisu_SOURCE_DIR}/zstd/zstddeclib.c)
target_include_directories(basisu_transcoder SYSTEM PUBLIC ${basisu_SOURCE_DIR}/transcoder)
target_compile_definitions(basisu_transcoder PUBLIC BASISD_SUPPORT_KTX2=1 BASISD_SUPPORT_KTX2_ZSTD=1)
if(MSVC)
    target_compile_options(basisu_transcoder PRIVATE /w /utf-8)
endif()

# Importing models and images, and the watched asset folder. Needs no window or GPU.
find_package(Threads REQUIRED)
add_library(assets STATIC
    src/core/Jobs.cpp
    src/assets/Lods.cpp
    src/assets/Clips.cpp
    src/assets/ThirdParty.cpp
    src/assets/Files.cpp
    src/assets/Image.cpp
    src/assets/Sound.cpp
    src/assets/Compression.cpp
    src/assets/ModelImporter.cpp
    src/assets/GltfImporter.cpp
    src/assets/ObjImporter.cpp
    src/assets/Preview.cpp
    src/assets/AssetDatabase.cpp
    src/render/Mesh.cpp)
target_include_directories(assets PUBLIC src)
target_include_directories(assets SYSTEM PRIVATE ${stb_SOURCE_DIR} ${cgltf_SOURCE_DIR})
target_link_libraries(assets PUBLIC glm::glm PRIVATE nlohmann_json::nlohmann_json Threads::Threads
    meshoptimizer draco::draco basisu_transcoder miniaudio)
target_compile_definitions(assets PRIVATE GLM_FORCE_DEPTH_ZERO_TO_ONE GLM_FORCE_RADIANS NOMINMAX)
if(MSVC)
    target_compile_options(assets PRIVATE /W4 /permissive- /utf-8)
endif()

# The agent interface: MCP server and tools. Independent of the editor, so the tests can use it too.
add_library(agent STATIC
    src/agent/AgentTools.cpp
    src/agent/McpServer.cpp)
target_include_directories(agent PUBLIC src)
target_include_directories(agent SYSTEM PRIVATE ${httplib_SOURCE_DIR} ${stb_SOURCE_DIR})
target_link_libraries(agent PUBLIC assets EnTT::EnTT glm::glm nlohmann_json::nlohmann_json)
target_compile_definitions(agent PRIVATE GLM_FORCE_DEPTH_ZERO_TO_ONE GLM_FORCE_RADIANS NOMINMAX)
if(WIN32)
    target_link_libraries(agent PUBLIC ws2_32)
endif()
if(MSVC)
    target_compile_options(agent PRIVATE /W4 /permissive- /utf-8)
endif()
if(MSVC)
    target_compile_options(Jolt PRIVATE /MP)
endif()

add_library(imgui STATIC
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/imgui_demo.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_glfw.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_vulkan.cpp
    ${imgui_SOURCE_DIR}/misc/cpp/imgui_stdlib.cpp
    ${imguizmo_SOURCE_DIR}/src/ImGuizmo.cpp)
target_include_directories(imgui PUBLIC
    ${imgui_SOURCE_DIR}
    ${imgui_SOURCE_DIR}/backends
    ${imgui_SOURCE_DIR}/misc/cpp
    ${imguizmo_SOURCE_DIR}/src)
target_compile_definitions(imgui PUBLIC IMGUI_IMPL_VULKAN_USE_VOLK)
target_link_libraries(imgui PUBLIC glfw volk)

# ---------------------------------------------------------------------------
# Shaders (GLSL -> SPIR-V with the SDK's glslc)
# ---------------------------------------------------------------------------
set(SHADER_SRC_DIR ${CMAKE_CURRENT_SOURCE_DIR}/shaders)
set(SHADER_OUT_DIR ${CMAKE_BINARY_DIR}/shaders)
file(MAKE_DIRECTORY ${SHADER_OUT_DIR})

set(SHADER_FILES mesh.vert mesh.frag shadow.vert shadow.frag cull.comp lights.comp)
set(SPIRV_FILES)
foreach(shader ${SHADER_FILES})
    set(out ${SHADER_OUT_DIR}/${shader}.spv)
    add_custom_command(
        OUTPUT  ${out}
        COMMAND ${Vulkan_GLSLC_EXECUTABLE} --target-env=vulkan1.3 -O -o ${out} ${SHADER_SRC_DIR}/${shader}
        DEPENDS ${SHADER_SRC_DIR}/${shader} ${SHADER_SRC_DIR}/frame.glsl ${SHADER_SRC_DIR}/vertex.glsl
        COMMENT "Compiling shader ${shader}")
    list(APPEND SPIRV_FILES ${out})
endforeach()
add_custom_target(shaders DEPENDS ${SPIRV_FILES})

# ---------------------------------------------------------------------------
# Engine: `runtime` plays games and needs no window or GPU, `graphics` shows them. Neither knows the editor.
# ---------------------------------------------------------------------------
function(engine_settings target)
    target_include_directories(${target} PUBLIC src)
    target_compile_definitions(${target} PRIVATE GLM_FORCE_DEPTH_ZERO_TO_ONE GLM_FORCE_RADIANS NOMINMAX)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8)
    endif()
endfunction()

add_library(runtime STATIC
    src/game/Input.cpp
    src/animation/Animation.cpp
    src/audio/SoundLibrary.cpp
    src/audio/AudioMixer.cpp
    src/audio/AudioOutput.cpp
    src/audio/GameAudio.cpp
    src/runtime/Runtime.cpp
    src/render/MeshLibrary.cpp
    src/render/TextureLibrary.cpp
    src/scene/Components.cpp
    src/scene/Scene.cpp
    src/scene/WorldTransforms.cpp
    src/scene/Snapshot.cpp
    src/scene/SceneIO.cpp
    src/scene/Camera.cpp
    src/scene/CameraDirector.cpp
    src/physics/Character.cpp
    src/physics/PhysicsWorld.cpp)
engine_settings(runtime)
target_link_libraries(runtime PUBLIC assets EnTT::EnTT glm::glm nlohmann_json::nlohmann_json PRIVATE Jolt miniaudio)

add_library(graphics STATIC
    src/core/Window.cpp
    src/core/InputDevices.cpp
    src/render/VulkanContext.cpp
    src/render/Swapchain.cpp
    src/render/GpuMemory.cpp
    src/render/GpuTextures.cpp
    src/render/GpuScene.cpp
    src/render/Renderer.cpp)
engine_settings(graphics)
target_include_directories(graphics SYSTEM PUBLIC ${vma_SOURCE_DIR}/include)
target_link_libraries(graphics PUBLIC runtime volk glfw imgui)
target_compile_definitions(graphics PRIVATE SHADER_DIR="${SHADER_OUT_DIR}/")
if(WIN32)
    target_link_libraries(graphics PRIVATE dwmapi)  # dark title bar
endif()
add_dependencies(graphics shaders)

# Scripts in Python. The programs that run them need use_python().
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/script/Helpers.py)
file(READ src/script/Helpers.py HELPERS HEX)
string(REGEX REPLACE "0d0a" "0a" HELPERS "${HELPERS}")
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," HELPERS "${HELPERS}")
string(REGEX REPLACE ",$" "" HELPERS "${HELPERS}")
file(CONFIGURE OUTPUT generated/script/Helpers.inc CONTENT "${HELPERS}" @ONLY)
add_library(scripting STATIC
    src/script/Scripting.cpp
    src/script/ScriptHost.cpp
    src/script/Bindings.cpp)
engine_settings(scripting)
target_include_directories(scripting PRIVATE ${CMAKE_BINARY_DIR}/generated)
target_compile_definitions(scripting PRIVATE PYTHON_ZIP="${PYTHON_NAME}.zip")
target_link_libraries(scripting PUBLIC runtime PRIVATE nanobind)

# Puts Python beside a program: its library, and the folder python/ with everything else.
set(PYTHON_FILES ${CMAKE_BINARY_DIR}/python)
file(GLOB PYTHON_PARTS ${python_embed_SOURCE_DIR}/*.pyd ${python_embed_SOURCE_DIR}/*.dll ${python_embed_SOURCE_DIR}/${PYTHON_NAME}.zip ${python_embed_SOURCE_DIR}/LICENSE.txt)
list(FILTER PYTHON_PARTS EXCLUDE REGEX "/(python3[0-9]*|vcruntime[0-9_]*)\\.dll$|/_remote_debugging\\.pyd$")
file(COPY ${PYTHON_PARTS} DESTINATION ${PYTHON_FILES})
function(use_python target)
    target_link_libraries(${target} PRIVATE scripting)
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${python_embed_SOURCE_DIR}/${PYTHON_NAME}.dll ${python_embed_SOURCE_DIR}/python3.dll $<TARGET_FILE_DIR:${target}>
        COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different ${PYTHON_FILES} $<TARGET_FILE_DIR:${target}>/python
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_CURRENT_SOURCE_DIR}/src/script/oryn.pyi $<TARGET_FILE_DIR:${target}>/python/oryn.pyi)
endfunction()

# The agent tools work on the running game, too.
target_link_libraries(agent PUBLIC runtime PRIVATE scripting)

# ---------------------------------------------------------------------------
# The editor, and a player for scenes
# ---------------------------------------------------------------------------
# Code of your own game: every .cpp file in game/ becomes part of the editor and of the player. See src/game/Game.h.
file(GLOB GAME_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/game/*.cpp)

add_executable(VulkanEngine
    ${GAME_SOURCES}
    src/main.cpp
    src/core/FileDialog.cpp
    src/core/ProcessMemory.cpp
    src/editor/Editor.cpp
    src/editor/EditorSession.cpp
    src/editor/EditorGame.cpp
    src/editor/EditorAnimation.cpp
    src/editor/EditorHost.cpp
    src/editor/EditorAssets.cpp
    src/editor/EditorSound.cpp
    src/editor/EditorScripts.cpp
    src/editor/ThumbnailAtlas.cpp
    src/plugins/PluginManager.cpp
    src/plugins/McpPlugin.cpp
    src/editor/Theme.cpp)
engine_settings(VulkanEngine)
target_link_libraries(VulkanEngine PRIVATE graphics agent)
use_python(VulkanEngine)
target_compile_definitions(VulkanEngine PRIVATE ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/assets")
if(WIN32)
    target_link_libraries(VulkanEngine PRIVATE comdlg32 ole32)  # file dialogs
endif()

add_executable(OrynPlayer src/player/main.cpp ${GAME_SOURCES})
engine_settings(OrynPlayer)
target_link_libraries(OrynPlayer PRIVATE graphics)
use_python(OrynPlayer)

if(MSVC)
    set_property(DIRECTORY PROPERTY VS_STARTUP_PROJECT VulkanEngine)
endif()

# ---------------------------------------------------------------------------
# Headless tests (ctest --test-dir build -C Debug)
# ---------------------------------------------------------------------------
enable_testing()
add_executable(engine_tests
    tests/engine_tests.cpp
    tests/agent_tests.cpp
    tests/asset_tests.cpp
    tests/compression_tests.cpp
    tests/game_tests.cpp
    tests/character_tests.cpp
    tests/animation_tests.cpp
    tests/animation_bench.cpp
    tests/audio_tests.cpp
    tests/script_tests.cpp)
target_include_directories(engine_tests PRIVATE src)
target_include_directories(engine_tests SYSTEM PRIVATE ${httplib_SOURCE_DIR})
target_link_libraries(engine_tests PRIVATE runtime agent
    meshoptimizer draco::draco)  # to make compressed test files
use_python(engine_tests)
target_compile_definitions(engine_tests PRIVATE GLM_FORCE_DEPTH_ZERO_TO_ONE GLM_FORCE_RADIANS NOMINMAX TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/data")
if(MSVC)
    target_compile_options(engine_tests PRIVATE /W4 /permissive- /utf-8 /wd4702)  # 4702: unreachable code in httplib
endif()
foreach(suite jobs memory history ecs hierarchy cameras obj io physics character game animation audio scripts tools mcp gltf assets compression)
    add_test(NAME ${suite} COMMAND engine_tests ${suite})
endforeach()
