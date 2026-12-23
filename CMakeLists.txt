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
FetchContent_Declare(jolt
    GIT_REPOSITORY https://github.com/jrouwe/JoltPhysics.git
    GIT_TAG        v5.3.0
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  Build
    SYSTEM)

# cpp-httplib - HTTP for the MCP server; stb - screenshots as JPEG
FetchContent_Declare(httplib
    GIT_REPOSITORY https://github.com/yhirose/cpp-httplib.git
    GIT_TAG        v0.72.0
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  _not_a_dir)
FetchContent_Declare(stb
    GIT_REPOSITORY https://github.com/nothings/stb.git
    GIT_TAG        21866938dc8288aec83f31bb02e655a0d3847cd7
    SOURCE_SUBDIR  _not_a_dir)

FetchContent_MakeAvailable(glfw glm imgui imguizmo json jolt httplib stb)

# The agent interface: MCP server and tools. Independent of the editor, so the tests can use it too.
add_library(agent STATIC
    src/agent/AgentTools.cpp
    src/agent/McpServer.cpp
    src/agent/StbImageWrite.cpp)
target_include_directories(agent PUBLIC src)
target_include_directories(agent SYSTEM PRIVATE ${httplib_SOURCE_DIR} ${stb_SOURCE_DIR})
target_link_libraries(agent PUBLIC glm::glm nlohmann_json::nlohmann_json)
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

set(SHADER_FILES mesh.vert mesh.frag shadow.vert)
set(SPIRV_FILES)
foreach(shader ${SHADER_FILES})
    set(out ${SHADER_OUT_DIR}/${shader}.spv)
    add_custom_command(
        OUTPUT  ${out}
        COMMAND ${Vulkan_GLSLC_EXECUTABLE} --target-env=vulkan1.3 -O -o ${out} ${SHADER_SRC_DIR}/${shader}
        DEPENDS ${SHADER_SRC_DIR}/${shader} ${SHADER_SRC_DIR}/frame.glsl
        COMMENT "Compiling shader ${shader}")
    list(APPEND SPIRV_FILES ${out})
endforeach()
add_custom_target(shaders DEPENDS ${SPIRV_FILES})

# ---------------------------------------------------------------------------
# Engine / editor executable
# ---------------------------------------------------------------------------
add_executable(VulkanEngine
    src/main.cpp
    src/core/Window.cpp
    src/render/VulkanContext.cpp
    src/render/Swapchain.cpp
    src/render/Mesh.cpp
    src/render/Renderer.cpp
    src/render/MeshLibrary.cpp
    src/scene/Scene.cpp
    src/scene/SceneIO.cpp
    src/scene/Camera.cpp
    src/physics/PhysicsWorld.cpp
    src/core/FileDialog.cpp
    src/editor/Editor.cpp
    src/editor/EditorSession.cpp
    src/editor/EditorHost.cpp
    src/plugins/PluginManager.cpp
    src/plugins/McpPlugin.cpp
    src/editor/Theme.cpp)

target_include_directories(VulkanEngine PRIVATE src)
target_link_libraries(VulkanEngine PRIVATE volk glfw glm::glm imgui nlohmann_json::nlohmann_json Jolt agent)
if(WIN32)
    target_link_libraries(VulkanEngine PRIVATE dwmapi comdlg32)  # dark title bar, file dialogs
endif()
target_compile_definitions(VulkanEngine PRIVATE
    GLM_FORCE_DEPTH_ZERO_TO_ONE
    GLM_FORCE_RADIANS
    NOMINMAX
    SHADER_DIR="${SHADER_OUT_DIR}/")
add_dependencies(VulkanEngine shaders)

if(MSVC)
    target_compile_options(VulkanEngine PRIVATE /W4 /permissive- /utf-8)
    set_property(DIRECTORY PROPERTY VS_STARTUP_PROJECT VulkanEngine)
endif()

# ---------------------------------------------------------------------------
# Headless tests (ctest --test-dir build -C Debug)
# ---------------------------------------------------------------------------
enable_testing()
add_executable(engine_tests
    tests/engine_tests.cpp
    tests/agent_tests.cpp
    src/render/Mesh.cpp
    src/render/MeshLibrary.cpp
    src/scene/Scene.cpp
    src/scene/SceneIO.cpp
    src/scene/Camera.cpp
    src/physics/PhysicsWorld.cpp)
target_include_directories(engine_tests PRIVATE src)
target_include_directories(engine_tests SYSTEM PRIVATE ${httplib_SOURCE_DIR})
target_link_libraries(engine_tests PRIVATE glm::glm imgui nlohmann_json::nlohmann_json Jolt agent)
target_compile_definitions(engine_tests PRIVATE GLM_FORCE_DEPTH_ZERO_TO_ONE GLM_FORCE_RADIANS NOMINMAX)
if(MSVC)
    target_compile_options(engine_tests PRIVATE /W4 /permissive- /utf-8 /wd4702)  # 4702: unreachable code in httplib
endif()
foreach(suite history obj io physics tools mcp)
    add_test(NAME ${suite} COMMAND engine_tests ${suite})
endforeach()
