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

# Tracy - shows on a time line what each thread does. Only for looking for what is slow: cmake -B build -DORYN_TRACY=ON
option(ORYN_TRACY "Measure with Tracy" OFF)
if(ORYN_TRACY)
    set(TRACY_ENABLE         ON CACHE BOOL "" FORCE)
    set(TRACY_ON_DEMAND      ON CACHE BOOL "" FORCE)  # nothing is kept until its window connects
    set(TRACY_ONLY_LOCALHOST ON CACHE BOOL "" FORCE)  # not visible to other computers
    set(TRACY_NO_BROADCAST   ON CACHE BOOL "" FORCE)
    FetchContent_Declare(tracy
        GIT_REPOSITORY https://github.com/wolfpld/tracy.git
        GIT_TAG        v0.15.1
        GIT_SHALLOW    TRUE
        SYSTEM)
    FetchContent_MakeAvailable(tracy)
endif()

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

# libwebp - WebP pictures. Only the library: no programs.
foreach(part ANIM_UTILS CWEBP DWEBP GIF2WEBP IMG2WEBP VWEBP WEBPINFO LIBWEBPMUX WEBPMUX EXTRAS)
    set(WEBP_BUILD_${part} OFF CACHE BOOL "" FORCE)
endforeach()
FetchContent_Declare(webp
    GIT_REPOSITORY https://github.com/webmproject/libwebp.git
    GIT_TAG        v1.6.0
    GIT_SHALLOW    TRUE
    EXCLUDE_FROM_ALL
    SYSTEM)

# yyjson - reading JSON fast; fpng - writing PNG fast; earcut - cutting outlines into triangles
FetchContent_Declare(yyjson
    GIT_REPOSITORY https://github.com/ibireme/yyjson.git
    GIT_TAG        0.12.0
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  _not_a_dir)
FetchContent_Declare(fpng
    GIT_REPOSITORY https://github.com/richgel999/fpng.git
    GIT_TAG        925796543b9d26b8edfcdcecd94c1dac280f29fc
    SOURCE_SUBDIR  _not_a_dir)
FetchContent_Declare(earcut
    GIT_REPOSITORY https://github.com/mapbox/earcut.hpp.git
    GIT_TAG        v3.2.5
    GIT_SHALLOW    TRUE
    GIT_SUBMODULES ""
    SOURCE_SUBDIR  _not_a_dir)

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

# Recast and Detour - where characters can walk, and the way from one place to another
FetchContent_Declare(recast
    GIT_REPOSITORY https://github.com/recastnavigation/recastnavigation.git
    GIT_TAG        v1.6.0
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  _not_a_dir)

# bc7e - textures for the GPU, on all lanes of the processor: in the editor, and when a game is built. It is written in ISPC, whose compiler
# comes with it for Windows.
set(BC7E_VERSION b9438627eef73a1157e84201b6fa6eb2ffd6d9f0)
FetchContent_Declare(bc7e
    DOWNLOAD_COMMAND ${CMAKE_COMMAND} -E rm -rf <SOURCE_DIR>
    COMMAND ${GIT_EXECUTABLE} init --quiet <SOURCE_DIR>
    COMMAND ${GIT_EXECUTABLE} -C <SOURCE_DIR> remote add origin https://github.com/richgel999/bc7enc_rdo.git
    COMMAND ${GIT_EXECUTABLE} -C <SOURCE_DIR> fetch --quiet --depth 1 origin ${BC7E_VERSION}
    COMMAND ${GIT_EXECUTABLE} -C <SOURCE_DIR> -c advice.detachedHead=false checkout --quiet FETCH_HEAD
    SOURCE_SUBDIR _not_a_dir)

# FSR 2 (AMD FidelityFX Super Resolution) - a large, steady picture out of small ones
declare_sparse(fsr2 https://github.com/GPUOpen-Effects/FidelityFX-FSR2.git v2.2.1 "src/ffx-fsr2-api;tools" SOURCE_SUBDIR _not_a_dir)

# XeGTAO - ambient occlusion for each pixel
FetchContent_Declare(xegtao
    DOWNLOAD_COMMAND ${CMAKE_COMMAND} -E rm -rf <SOURCE_DIR>
    COMMAND ${GIT_EXECUTABLE} init --quiet <SOURCE_DIR>
    COMMAND ${GIT_EXECUTABLE} -C <SOURCE_DIR> remote add origin https://github.com/GameTechDev/XeGTAO.git
    COMMAND ${GIT_EXECUTABLE} -C <SOURCE_DIR> sparse-checkout set Source/Rendering/Shaders
    COMMAND ${GIT_EXECUTABLE} -C <SOURCE_DIR> fetch --quiet --depth 1 --filter=blob:none origin a5b1686c7ea37788eeb3576b5be47f7c03db532c
    COMMAND ${GIT_EXECUTABLE} -C <SOURCE_DIR> -c advice.detachedHead=false checkout --quiet FETCH_HEAD
    SOURCE_SUBDIR _not_a_dir)

# GameNetworkingSockets - encrypted connections between players; protobuf - what it needs
set(protobuf_BUILD_TESTS          OFF CACHE BOOL "" FORCE)
set(protobuf_WITH_ZLIB            OFF CACHE BOOL "" FORCE)
set(protobuf_MSVC_STATIC_RUNTIME  OFF CACHE BOOL "" FORCE)
set(Protobuf_USE_STATIC_LIBS      ON  CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIB              OFF CACHE BOOL "" FORCE)
if(WIN32)  # with the cryptography of Windows
    set(USE_CRYPTO      BCrypt    CACHE STRING "" FORCE)
    set(USE_CRYPTO25519 Reference CACHE STRING "" FORCE)
endif()
FetchContent_Declare(Protobuf
    GIT_REPOSITORY https://github.com/protocolbuffers/protobuf.git
    GIT_TAG        v21.12
    GIT_SHALLOW    TRUE
    GIT_SUBMODULES ""
    EXCLUDE_FROM_ALL
    SYSTEM
    OVERRIDE_FIND_PACKAGE)
FetchContent_Declare(gamenetworkingsockets
    GIT_REPOSITORY https://github.com/ValveSoftware/GameNetworkingSockets.git
    GIT_TAG        v1.6.1
    GIT_SHALLOW    TRUE
    GIT_SUBMODULES ""
    EXCLUDE_FROM_ALL
    SYSTEM)
FetchContent_MakeAvailable(Protobuf)
# Comes with protobuf only if that is installed.
function(protobuf_generate_cpp sources headers)
    foreach(file ${ARGN})
        get_filename_component(file ${file} ABSOLUTE)
        get_filename_component(name ${file} NAME_WE)
        get_filename_component(folder ${file} DIRECTORY)
        set(out ${CMAKE_CURRENT_BINARY_DIR}/${name}.pb)
        add_custom_command(OUTPUT ${out}.cc ${out}.h
            COMMAND protobuf::protoc --cpp_out ${CMAKE_CURRENT_BINARY_DIR} -I ${folder} ${file}
            DEPENDS ${file} protobuf::protoc)
        list(APPEND cc ${out}.cc)
        list(APPEND h ${out}.h)
    endforeach()
    set(${sources} ${cc} PARENT_SCOPE)
    set(${headers} ${h} PARENT_SCOPE)
endfunction()
FetchContent_MakeAvailable(gamenetworkingsockets)

FetchContent_MakeAvailable(bc7e vma glfw glm imgui imguizmo json jolt entt httplib stb cgltf meshoptimizer draco basisu webp miniaudio python_dev python_embed nanobind recast yyjson fpng earcut fsr2 xegtao)

add_library(recast STATIC
    ${recast_SOURCE_DIR}/Recast/Source/Recast.cpp
    ${recast_SOURCE_DIR}/Recast/Source/RecastAlloc.cpp
    ${recast_SOURCE_DIR}/Recast/Source/RecastArea.cpp
    ${recast_SOURCE_DIR}/Recast/Source/RecastAssert.cpp
    ${recast_SOURCE_DIR}/Recast/Source/RecastContour.cpp
    ${recast_SOURCE_DIR}/Recast/Source/RecastFilter.cpp
    ${recast_SOURCE_DIR}/Recast/Source/RecastLayers.cpp
    ${recast_SOURCE_DIR}/Recast/Source/RecastMesh.cpp
    ${recast_SOURCE_DIR}/Recast/Source/RecastMeshDetail.cpp
    ${recast_SOURCE_DIR}/Recast/Source/RecastRasterization.cpp
    ${recast_SOURCE_DIR}/Recast/Source/RecastRegion.cpp
    ${recast_SOURCE_DIR}/Detour/Source/DetourAlloc.cpp
    ${recast_SOURCE_DIR}/Detour/Source/DetourAssert.cpp
    ${recast_SOURCE_DIR}/Detour/Source/DetourCommon.cpp
    ${recast_SOURCE_DIR}/Detour/Source/DetourNavMesh.cpp
    ${recast_SOURCE_DIR}/Detour/Source/DetourNavMeshBuilder.cpp
    ${recast_SOURCE_DIR}/Detour/Source/DetourNavMeshQuery.cpp
    ${recast_SOURCE_DIR}/Detour/Source/DetourNode.cpp
    ${recast_SOURCE_DIR}/DetourCrowd/Source/DetourObstacleAvoidance.cpp)
target_include_directories(recast SYSTEM PUBLIC ${recast_SOURCE_DIR}/Recast/Include ${recast_SOURCE_DIR}/Detour/Include ${recast_SOURCE_DIR}/DetourCrowd/Include)
target_compile_definitions(recast PUBLIC DT_POLYREF64)
if(MSVC)
    target_compile_options(recast PRIVATE /w)
endif()

add_library(nanobind STATIC ${nanobind_SOURCE_DIR}/src/nb_combined.cpp)
target_include_directories(nanobind SYSTEM PUBLIC ${nanobind_SOURCE_DIR}/include ${python_dev_SOURCE_DIR}/tools/include PRIVATE ${nanobind_SOURCE_DIR}/ext/robin_map/include)
target_compile_definitions(nanobind PRIVATE NB_BUILD _CRT_SECURE_NO_WARNINGS $<$<NOT:$<CONFIG:Debug>>:NB_COMPACT_ASSERTIONS> PUBLIC Py_NO_LINK_LIB)
target_link_directories(nanobind PUBLIC ${python_dev_SOURCE_DIR}/tools/libs)
target_link_libraries(nanobind PUBLIC ${PYTHON_NAME})
if(MSVC)
    target_compile_options(nanobind PRIVATE /w /utf-8)
endif()

add_library(miniaudio STATIC Runtime/audio/Miniaudio.c)
target_include_directories(miniaudio SYSTEM PUBLIC ${miniaudio_SOURCE_DIR})
target_compile_definitions(miniaudio PUBLIC MA_NO_ENCODING MA_NO_GENERATION MA_NO_RESOURCE_MANAGER MA_NO_NODE_GRAPH MA_NO_ENGINE)
if(MSVC)
    target_compile_options(miniaudio PRIVATE /w)
endif()

# Its Zstandard also packs saved games and terrains.
add_library(basisu_transcoder STATIC ${basisu_SOURCE_DIR}/transcoder/basisu_transcoder.cpp ${basisu_SOURCE_DIR}/zstd/zstd.c)
target_include_directories(basisu_transcoder SYSTEM PUBLIC ${basisu_SOURCE_DIR}/transcoder ${basisu_SOURCE_DIR}/zstd)
target_compile_definitions(basisu_transcoder PUBLIC BASISD_SUPPORT_KTX2=1 BASISD_SUPPORT_KTX2_ZSTD=1)
if(MSVC)
    target_compile_options(basisu_transcoder PRIVATE /w /utf-8)
endif()

# Importing models and images, and the watched asset folder. Needs no window or GPU.
find_package(Threads REQUIRED)
add_library(assets STATIC
    Runtime/core/Jobs.cpp
    Runtime/assets/Lods.cpp
    Runtime/assets/Clips.cpp
    Runtime/assets/ThirdParty.cpp
    Runtime/assets/Files.cpp
    Runtime/assets/JsonText.cpp
    ${yyjson_SOURCE_DIR}/src/yyjson.c
    ${fpng_SOURCE_DIR}/src/fpng.cpp
    Runtime/assets/Image.cpp
    Runtime/assets/Sound.cpp
    Runtime/assets/FontFile.cpp
    Runtime/assets/Prepared.cpp
    Runtime/assets/TextureCache.cpp
    Runtime/assets/Compression.cpp
    Runtime/assets/ModelImporter.cpp
    Runtime/assets/GltfImporter.cpp
    Runtime/assets/ObjImporter.cpp
    Runtime/assets/Preview.cpp
    Runtime/assets/AssetDatabase.cpp
    Runtime/render/Blocks.cpp
    Runtime/render/Mesh.cpp)
target_include_directories(assets PUBLIC Runtime)
target_include_directories(assets SYSTEM PRIVATE ${stb_SOURCE_DIR} ${cgltf_SOURCE_DIR} ${yyjson_SOURCE_DIR}/src ${fpng_SOURCE_DIR}/src ${earcut_SOURCE_DIR}/include)
if(MSVC)
    set_source_files_properties(${yyjson_SOURCE_DIR}/src/yyjson.c ${fpng_SOURCE_DIR}/src/fpng.cpp PROPERTIES COMPILE_OPTIONS "/w")
endif()
target_link_libraries(assets PUBLIC glm::glm PRIVATE nlohmann_json::nlohmann_json Threads::Threads
    meshoptimizer draco::draco basisu_transcoder webp miniaudio)
if(ORYN_TRACY)
    target_link_libraries(assets PUBLIC TracyClient)
endif()
target_compile_definitions(assets PRIVATE GLM_FORCE_DEPTH_ZERO_TO_ONE GLM_FORCE_RADIANS NOMINMAX)
if(MSVC)
    target_compile_options(assets PRIVATE /W4 /permissive- /utf-8)
endif()

# The agent interface: MCP server and tools. Independent of the editor, so the tests can use it too.
add_library(agent STATIC
    Plugins/agent/AgentTools.cpp
    Plugins/agent/McpServer.cpp)
target_include_directories(agent PUBLIC Plugins)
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
set(SHADER_OUT_DIR ${CMAKE_BINARY_DIR}/generated/shaders)  # as lists of numbers, which become part of the program
file(MAKE_DIRECTORY ${SHADER_OUT_DIR})

set(SHADER_FILES grass.vert mesh.vert mesh.frag shadow.vert shadow.frag cull.comp pyramid.comp lights.comp fog.comp ui.vert ui.frag lines.vert lines.frag particles.comp particles.vert particles.frag
    depth.frag resolve.comp bloom.comp ao.comp ao_blur.comp final.vert final.frag sky.frag sky.comp daysky.comp motion.vert motion.frag steady.comp way.comp particlesort.comp)
file(GLOB SHADER_PARTS CONFIGURE_DEPENDS ${SHADER_SRC_DIR}/*.glsl)
set(SPIRV_FILES)
foreach(shader ${SHADER_FILES})
    set(out ${SHADER_OUT_DIR}/${shader}.inc)
    add_custom_command(
        OUTPUT  ${out}
        COMMAND ${Vulkan_GLSLC_EXECUTABLE} --target-env=vulkan1.3 -O -mfmt=num -o ${out} ${SHADER_SRC_DIR}/${shader}
        DEPENDS ${SHADER_SRC_DIR}/${shader} ${SHADER_PARTS}
        COMMENT "Compiling shader ${shader}")
    list(APPEND SPIRV_FILES ${out})
endforeach()
find_program(DXC dxc HINTS "${Vulkan_INCLUDE_DIR}/../Bin" REQUIRED)  # for the shaders of XeGTAO, which are written in HLSL
foreach(pass 0 1 2 3 4)
    add_custom_command(OUTPUT ${SHADER_OUT_DIR}/gtao${pass}.h
        COMMAND ${DXC} -nologo -T cs_6_0 -E main -spirv -fspv-target-env=vulkan1.3 -O3 -D PASS=${pass} -I ${xegtao_SOURCE_DIR}/Source/Rendering/Shaders -Vn gtao${pass} -Fh ${SHADER_OUT_DIR}/gtao${pass}.h ${SHADER_SRC_DIR}/gtao.hlsl
        DEPENDS ${SHADER_SRC_DIR}/gtao.hlsl
        COMMENT "Compiling shader gtao.hlsl, pass ${pass}"
        VERBATIM)
    list(APPEND SPIRV_FILES ${SHADER_OUT_DIR}/gtao${pass}.h)
endforeach()
add_custom_target(shaders DEPENDS ${SPIRV_FILES})

# FSR 2, with only the variants of its shaders that the engine uses. Its own CMake files would make eight times as many.
set(FSR2_SOURCE ${fsr2_SOURCE_DIR}/src/ffx-fsr2-api)
set(FSR2_FOLDER ${CMAKE_BINARY_DIR}/generated/fsr2)
file(MAKE_DIRECTORY ${FSR2_FOLDER})
file(READ ${FSR2_SOURCE}/vk/shaders/ffx_fsr2_shaders_vk.cpp text)
foreach(option HDR_COLOR_INPUT LOW_RESOLUTION_MOTION_VECTORS JITTERED_MOTION_VECTORS INVERTED_DEPTH)  # always the same here
    string(REGEX REPLACE "\n *key\\.FFX_FSR2_OPTION_${option} [^\n]*" "" text "${text}")
endforeach()
file(CONFIGURE OUTPUT ${FSR2_FOLDER}/ffx_fsr2_shaders_vk.cpp CONTENT "${text}" @ONLY)
# Two pictures have another format than its shaders say, which Vulkan doesn't allow.
file(COPY ${FSR2_SOURCE}/shaders DESTINATION ${FSR2_FOLDER} FILES_MATCHING PATTERN "*.h" PATTERN "*.glsl")
file(READ ${FSR2_SOURCE}/shaders/ffx_fsr2_callbacks_glsl.h text)
string(REGEX REPLACE "r16f\\)([a-z ]*image2D +rw_dilatedDepth;)" "r32f)\\1" text "${text}")
string(REGEX REPLACE "rgba16\\)([a-z ]*image2D +rw_prepared_input_color;)" "rgba16f)\\1" text "${text}")
file(CONFIGURE OUTPUT ${FSR2_FOLDER}/shaders/ffx_fsr2_callbacks_glsl.h CONTENT "${text}" @ONLY)
set(FSR2_SHADERS)
foreach(pass tcr_autogen autogen_reactive accumulate compute_luminance_pyramid depth_clip lock reconstruct_previous_depth rcas)
    set(half {0,1})
    if(pass STREQUAL compute_luminance_pyramid)
        set(half 0)
    endif()
    add_custom_command(OUTPUT ${FSR2_FOLDER}/ffx_fsr2_${pass}_pass_permutations.h
        COMMAND ${fsr2_SOURCE_DIR}/tools/sc/FidelityFX_SC.exe -reflection -deps=gcc -DFFX_GPU=1 -DFFX_FSR2_OPTION_UPSAMPLE_SAMPLERS_USE_DATA_HALF=0 -DFFX_FSR2_OPTION_ACCUMULATE_SAMPLERS_USE_DATA_HALF=0
            -DFFX_FSR2_OPTION_REPROJECT_SAMPLERS_USE_DATA_HALF=1 -DFFX_FSR2_OPTION_POSTPROCESSLOCKSTATUS_SAMPLERS_USE_DATA_HALF=0 -DFFX_FSR2_OPTION_UPSAMPLE_USE_LANCZOS_TYPE=2
            -compiler=glslang -e main --target-env vulkan1.1 -S comp -Os -DFFX_GLSL=1 -DFFX_FSR2_OPTION_HDR_COLOR_INPUT=1 -DFFX_FSR2_OPTION_LOW_RESOLUTION_MOTION_VECTORS=1
            -DFFX_FSR2_OPTION_JITTERED_MOTION_VECTORS=0 -DFFX_FSR2_OPTION_INVERTED_DEPTH=0 -DFFX_FSR2_OPTION_REPROJECT_USE_LANCZOS_TYPE={0,1} -DFFX_FSR2_OPTION_APPLY_SHARPENING={0,1} -DFFX_HALF=${half}
            -name=ffx_fsr2_${pass}_pass -I${FSR2_FOLDER}/shaders -output=${FSR2_FOLDER} ${FSR2_FOLDER}/shaders/ffx_fsr2_${pass}_pass.glsl
        DEPENDS ${FSR2_FOLDER}/shaders/ffx_fsr2_${pass}_pass.glsl ${FSR2_FOLDER}/shaders/ffx_fsr2_callbacks_glsl.h
        WORKING_DIRECTORY ${FSR2_FOLDER}
        COMMENT "Compiling FSR 2: ${pass}")
    list(APPEND FSR2_SHADERS ${FSR2_FOLDER}/ffx_fsr2_${pass}_pass_permutations.h)
endforeach()
add_library(fsr2 STATIC ${FSR2_SOURCE}/ffx_fsr2.cpp ${FSR2_SOURCE}/ffx_assert.cpp ${FSR2_SOURCE}/vk/ffx_fsr2_vk.cpp ${FSR2_FOLDER}/ffx_fsr2_shaders_vk.cpp ${FSR2_SHADERS})
target_include_directories(fsr2 SYSTEM PUBLIC ${FSR2_SOURCE} PRIVATE ${FSR2_FOLDER} ${FSR2_SOURCE}/vk/shaders)
target_link_libraries(fsr2 PUBLIC volk)
if(MSVC)
    target_compile_options(fsr2 PRIVATE /w /FIvolk.h)
endif()

# ---------------------------------------------------------------------------
# Runtime/: `runtime` plays games and needs no window or GPU, `graphics` shows them. Neither knows the editor.
# ---------------------------------------------------------------------------
function(engine_settings target)
    target_include_directories(${target} PUBLIC Runtime)
    target_compile_definitions(${target} PRIVATE GLM_FORCE_DEPTH_ZERO_TO_ONE GLM_FORCE_RADIANS NOMINMAX)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8)
    endif()
endfunction()

add_library(runtime STATIC
    Runtime/game/Input.cpp
    Runtime/game/GameSettings.cpp
    Runtime/game/Texts.cpp
    Runtime/animation/Animation.cpp
    Runtime/audio/SoundLibrary.cpp
    Runtime/audio/AudioMixer.cpp
    Runtime/audio/AudioOutput.cpp
    Runtime/audio/GameAudio.cpp
    Runtime/network/Session.cpp
    Runtime/runtime/Runtime.cpp
    Runtime/runtime/SharedWorld.cpp
    Runtime/runtime/Areas.cpp
    Runtime/runtime/LoadingScreen.cpp
    Runtime/scene/AssetUse.cpp
    Runtime/scene/SplitAreas.cpp
    Runtime/runtime/TestPlayers.cpp
    Runtime/runtime/SavedGames.cpp
    Runtime/project/GameTexts.cpp
    Runtime/project/Moves.cpp
    Runtime/script/Graph.cpp
    Runtime/project/Project.cpp
    Runtime/render/MeshLibrary.cpp
    Runtime/render/TextureLibrary.cpp
    Runtime/render/TextureSizes.cpp
    Runtime/render/Quality.cpp
    Runtime/terrain/TerrainData.cpp
    Runtime/terrain/TerrainEdit.cpp
    Runtime/terrain/Plants.cpp
    Runtime/render/SkyLibrary.cpp
    Runtime/render/DaySky.cpp
    Runtime/scene/Components.cpp
    Runtime/scene/Scene.cpp
    Runtime/scene/Editing.cpp
    Runtime/scene/WorldTransforms.cpp
    Runtime/scene/Snapshot.cpp
    Runtime/scene/SceneIO.cpp
    Runtime/scene/Prefabs.cpp
    Runtime/scene/PrefabPreview.cpp
    Runtime/scene/Materials.cpp
    Runtime/scene/ModelParts.cpp
    Runtime/scene/Decals.cpp
    Runtime/scene/Camera.cpp
    Runtime/scene/CameraDirector.cpp
    Runtime/physics/Character.cpp
    Runtime/physics/PhysicsWorld.cpp
    Runtime/physics/Shapes.cpp
    Runtime/physics/BodyOutlines.cpp
    Runtime/physics/Placement.cpp
    Runtime/check/SceneCheck.cpp
    Runtime/check/GameTest.cpp
    Runtime/navigation/NavMesh.cpp
    Runtime/navigation/Navigators.cpp
    Runtime/particles/Particles.cpp
    Runtime/ui/Font.cpp
    Runtime/ui/GameUi.cpp
    Runtime/ui/SettingsMenu.cpp)
engine_settings(runtime)
if(MSVC)
    set_source_files_properties(Runtime/runtime/Runtime.cpp PROPERTIES COMPILE_OPTIONS /bigobj)  # many small templates, in Debug
endif()
target_include_directories(runtime SYSTEM PRIVATE ${stb_SOURCE_DIR})
# The font of games' user interfaces, which comes with Dear ImGui, as a list of numbers.
if(NOT EXISTS ${CMAKE_BINARY_DIR}/generated/fonts/Roboto-Medium.inc)
    file(READ ${imgui_SOURCE_DIR}/misc/fonts/Roboto-Medium.ttf FONT HEX)
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," FONT "${FONT}")
    string(REGEX REPLACE "(0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,0x..,)" "\\1\n" FONT "${FONT}")
    file(WRITE ${CMAKE_BINARY_DIR}/generated/fonts/Roboto-Medium.inc "${FONT}")
endif()
target_include_directories(runtime PRIVATE ${CMAKE_BINARY_DIR}/generated)
target_link_libraries(runtime PUBLIC assets EnTT::EnTT glm::glm nlohmann_json::nlohmann_json PRIVATE meshoptimizer Jolt miniaudio recast GameNetworkingSockets::static)

add_library(graphics STATIC
    Runtime/core/Window.cpp
    Runtime/core/InputDevices.cpp
    Runtime/core/Display.cpp
    Runtime/core/HdrScreen.cpp
    Runtime/render/VulkanContext.cpp
    Runtime/render/Swapchain.cpp
    Runtime/render/PostProcess.cpp
    Runtime/render/Upscaler.cpp
    Runtime/render/Gtao.cpp
    Runtime/render/SkyMap.cpp
    Runtime/render/DxgiPresenter.cpp
    Runtime/render/GpuMemory.cpp
    Runtime/render/GpuTerrains.cpp
    Runtime/render/GpuPlants.cpp
    Runtime/render/GpuTextures.cpp
    Runtime/render/GpuScene.cpp
    Runtime/render/Renderer.cpp)
engine_settings(graphics)
target_include_directories(graphics SYSTEM PUBLIC ${vma_SOURCE_DIR}/include)
target_link_libraries(graphics PUBLIC runtime volk glfw imgui PRIVATE fsr2)
target_include_directories(graphics PRIVATE ${CMAKE_BINARY_DIR}/generated)
if(WIN32)
    target_link_libraries(graphics PRIVATE dwmapi dxgi d3d11)  # dark title bar, and what the screen can show
endif()
add_dependencies(graphics shaders)

# Scripts in Python. The programs that run them need use_python().
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/Runtime/script/Helpers.py)
file(READ Runtime/script/Helpers.py HELPERS HEX)
string(REGEX REPLACE "0d0a" "0a" HELPERS "${HELPERS}")
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," HELPERS "${HELPERS}")
string(REGEX REPLACE ",$" "" HELPERS "${HELPERS}")
file(CONFIGURE OUTPUT generated/script/Helpers.inc CONTENT "${HELPERS}" @ONLY)
add_library(scripting STATIC
    Runtime/script/Scripting.cpp
    Runtime/script/ScriptHost.cpp
    Runtime/script/Bindings.cpp)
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
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_CURRENT_SOURCE_DIR}/Runtime/script/oryn.pyi $<TARGET_FILE_DIR:${target}>/python/oryn.pyi)
endfunction()

# What a finished game needs besides the player, in the folder redist/ beside the editor: the libraries of Visual C++, and
# the licences of everything that is in the program.
set(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS_SKIP TRUE)
include(InstallRequiredSystemLibraries)
set(REDIST_FILES ${CMAKE_BINARY_DIR}/redist)
foreach(file ${CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS})
    if(file MATCHES "/(msvcp140|msvcp140_atomic_wait|vcruntime140|vcruntime140_1)\\.dll$")
        file(COPY "${file}" DESTINATION ${REDIST_FILES})
    endif()
endforeach()
set(LICENCES "This program contains the following libraries.\n")
foreach(library glfw glm imgui json jolt entt vma cgltf stb meshoptimizer draco basisu webp miniaudio nanobind recast protobuf gamenetworkingsockets yyjson earcut fsr2 xegtao)
    file(GLOB licence LIST_DIRECTORIES false ${${library}_SOURCE_DIR}/LICENSE* ${${library}_SOURCE_DIR}/License.txt ${${library}_SOURCE_DIR}/copying.txt ${${library}_SOURCE_DIR}/COPYING)
    if(licence)
        list(GET licence 0 licence)
        file(READ "${licence}" text)
        string(APPEND LICENCES "\n\n======== ${library} ========\n\n${text}")
    else()
        message(WARNING "No licence found for ${library}")
    endif()
endforeach()
string(APPEND LICENCES "\n\n======== fpng ========\n\nBy Richard Geldreich, Jr.; public domain (unlicense.org).\n")
string(APPEND LICENCES "\n\n======== Zstandard ========\n\nCopyright (c) Meta Platforms, Inc. and affiliates. All rights reserved. Licensed under the BSD licence; its text is above, with basisu.\n")
string(APPEND LICENCES "\n\n======== Roboto ========\n\nThe font of games' user interfaces. Copyright Google, licensed under the Apache License, Version 2.0; its text is above, with draco.\n")
file(READ ${nanobind_SOURCE_DIR}/ext/robin_map/LICENSE text)
string(APPEND LICENCES "\n\n======== robin-map ========\n\n${text}")
file(STRINGS ${Vulkan_INCLUDE_DIR}/Volk/volk.h text REGEX "Copyright")
list(JOIN text "\n" text)
string(APPEND LICENCES "\n\n======== volk (MIT licence) ========\n\n${text}\n")
file(CONFIGURE OUTPUT ${REDIST_FILES}/licences.txt CONTENT "${LICENCES}" @ONLY)

# Making a finished game from a project: only for the editor and the tests.
# The code is there once for each kind of processor; the best that this one can do is chosen when it runs.
if(WIN32)
    set(ISPC ${bc7e_SOURCE_DIR}/ispc.exe)
else()
    find_program(ISPC ispc REQUIRED)
endif()
set(BC7E_FOLDER ${CMAKE_CURRENT_BINARY_DIR}/bc7e)
file(MAKE_DIRECTORY ${BC7E_FOLDER})
set(BC7E_OBJECTS ${BC7E_FOLDER}/bc7e.obj ${BC7E_FOLDER}/bc7e_sse2.obj ${BC7E_FOLDER}/bc7e_sse4.obj ${BC7E_FOLDER}/bc7e_avx2.obj)
add_custom_command(OUTPUT ${BC7E_OBJECTS} ${BC7E_FOLDER}/bc7e_ispc.h
    COMMAND ${ISPC} --quiet -O2 --arch=x86-64 --target=sse2,sse4,avx2 --opt=disable-assertions ${bc7e_SOURCE_DIR}/bc7e.ispc -o ${BC7E_FOLDER}/bc7e.obj -h ${BC7E_FOLDER}/bc7e_ispc.h
    DEPENDS ${bc7e_SOURCE_DIR}/bc7e.ispc
    COMMENT "Compiling bc7e.ispc"
    VERBATIM)
set_source_files_properties(${BC7E_OBJECTS} PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)
add_library(building STATIC Editor/build/GameBuilder.cpp Editor/build/PrepareAssets.cpp Editor/build/ProgramDetails.cpp Editor/build/TextureCompressor.cpp ${BC7E_OBJECTS} ${BC7E_FOLDER}/bc7e_ispc.h)
engine_settings(building)
target_include_directories(building PUBLIC Editor)
target_include_directories(building SYSTEM PRIVATE ${BC7E_FOLDER})
target_link_libraries(building PUBLIC runtime PRIVATE meshoptimizer)

# The agent tools work on the running game, too.
target_link_libraries(agent PUBLIC runtime PRIVATE scripting)

# ---------------------------------------------------------------------------
# The editor, and a player for scenes
# ---------------------------------------------------------------------------
# Code of your own game: every .cpp file in game/ becomes part of the editor and of the player. See Runtime/game/Game.h.
file(GLOB GAME_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/game/*.cpp)

add_executable(VulkanEngine
    ${GAME_SOURCES}
    Editor/main.cpp
    Editor/CommandLine.cpp
    Editor/measure/Measure.cpp
    Editor/measure/MeasureResults.cpp
    Editor/measure/TestPictures.cpp
    Editor/core/Process.cpp
    Editor/core/FileDialog.cpp
    Editor/core/FileTypes.cpp
    Editor/core/ProcessMemory.cpp
    Editor/editor/Editor.cpp
    Editor/editor/EditorSession.cpp
    Editor/editor/EditorGame.cpp
    Editor/editor/EditorAnimation.cpp
    Editor/editor/EditorAnimationWindow.cpp
    Editor/editor/GraphWindow.cpp
    Editor/editor/Canvas.cpp
    Editor/editor/EditorHost.cpp
    Editor/editor/Explain.cpp
    Editor/editor/EditorAssets.cpp
    Editor/editor/EditorSound.cpp
    Editor/editor/EditorTerrain.cpp
    Editor/editor/EditorBlocks.cpp
    Editor/editor/EditorTexts.cpp
    Editor/editor/EditorSelection.cpp
    Editor/editor/EditorScripts.cpp
    Editor/editor/EditorProject.cpp
    Editor/editor/EditorTests.cpp
    Editor/editor/ScriptTrust.cpp
    Editor/editor/EditorLog.cpp
    Editor/editor/Recovery.cpp
    Editor/editor/ThumbnailAtlas.cpp
    Plugins/plugins/PluginManager.cpp
    Plugins/plugins/McpPlugin.cpp
    Editor/editor/Theme.cpp)
engine_settings(VulkanEngine)
target_include_directories(VulkanEngine PRIVATE Editor)
target_link_libraries(VulkanEngine PRIVATE graphics agent building)
use_python(VulkanEngine)
add_custom_command(TARGET VulkanEngine POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different ${REDIST_FILES} $<TARGET_FILE_DIR:VulkanEngine>/redist)
add_dependencies(VulkanEngine OrynPlayer)  # finished games are copies of it
target_compile_definitions(VulkanEngine PRIVATE ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/assets")
if(WIN32)
    target_link_libraries(VulkanEngine PRIVATE comdlg32 ole32)  # file dialogs
endif()

add_executable(OrynPlayer Runtime/player/main.cpp ${GAME_SOURCES})
engine_settings(OrynPlayer)
if(MSVC)  # a game has no console window
    target_link_options(OrynPlayer PRIVATE /SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup)
endif()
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
    tests/building_tests.cpp
    tests/gametest_tests.cpp
    tests/asset_tests.cpp
    tests/compression_tests.cpp
    tests/game_tests.cpp
    tests/character_tests.cpp
    tests/animation_tests.cpp
    tests/animation_bench.cpp
    tests/audio_tests.cpp
    tests/script_tests.cpp
    tests/gameplay_tests.cpp
    tests/graph_tests.cpp
    tests/measure_tests.cpp
    tests/example_tests.cpp
    tests/project_tests.cpp
    tests/terrain_tests.cpp tests/area_tests.cpp tests/block_tests.cpp tests/ui_tests.cpp tests/network_tests.cpp tests/players_tests.cpp tests/settings_tests.cpp tests/save_tests.cpp
    tests/recovery_tests.cpp tests/picture_tests.cpp
    Editor/editor/Recovery.cpp
    Editor/measure/MeasureResults.cpp
    Editor/core/FileTypes.cpp)
target_include_directories(engine_tests SYSTEM PRIVATE ${bc7e_SOURCE_DIR})  # bc7decomp
target_sources(engine_tests PRIVATE ${bc7e_SOURCE_DIR}/bc7decomp.cpp)
if(MSVC)
    set_source_files_properties(${bc7e_SOURCE_DIR}/bc7decomp.cpp PROPERTIES COMPILE_OPTIONS "/w")
endif()
target_include_directories(engine_tests PRIVATE Editor)
target_include_directories(engine_tests SYSTEM PRIVATE ${httplib_SOURCE_DIR})
target_link_libraries(engine_tests PRIVATE runtime agent building webp $<$<PLATFORM_ID:Windows>:version>
    GameNetworkingSockets::static   # to send damaged messages
    meshoptimizer draco::draco)     # to make compressed test files
use_python(engine_tests)
target_compile_definitions(engine_tests PRIVATE GLM_FORCE_DEPTH_ZERO_TO_ONE GLM_FORCE_RADIANS NOMINMAX TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/data")
if(MSVC)
    target_compile_options(engine_tests PRIVATE /W4 /permissive- /utf-8 /wd4702)  # 4702: unreachable code in httplib
endif()
foreach(suite terrain areas blocks prefabs materials decals gametests network players calls cheats party picture jobs memory history recovery ecs hierarchy cameras obj io physics joints shapes navigation gameui settings particles saves character game animation audio scripts gameplay graphs nodes measuring examples tools mcp gltf assets compression project)
    add_test(NAME ${suite} COMMAND engine_tests ${suite})
endforeach()
