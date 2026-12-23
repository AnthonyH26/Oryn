# VulkanEngine

C++20 / Vulkan 1.3 engine with a real-time scene editor (Dear ImGui + ImGuizmo).

## Build (Windows, Visual Studio 2022 + Vulkan SDK)

Requires the [Vulkan SDK](https://vulkan.lunarg.com/) (headers, volk, glslc, validation layers).
GLFW, GLM, Dear ImGui (docking), ImGuizmo, nlohmann/json, Jolt Physics, cpp-httplib and stb are downloaded by CMake.

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Debug
.\build\Debug\VulkanEngine.exe
```

Or open the folder in Visual Studio ("Open a local folder") and press F5.
Debug builds enable the validation layer automatically.

## Editor controls

| Input | Action |
|---|---|
| Hierarchy buttons / **Add** menu | Add Cube, Sphere, Cylinder, Cone, Plane, Torus |
| LMB in viewport | Select object (ray picking) |
| RMB drag | Orbit camera |
| MMB drag / Shift+RMB drag | Pan |
| Mouse wheel | Zoom |
| W / E / R | Move / Rotate / Scale gizmo |
| L | Toggle local/world gizmo space |
| Ctrl (while dragging) | Snap |
| F | Focus selected (also: double-click in hierarchy) |
| Ctrl+D / Del / Esc | Duplicate / Delete / Deselect |

The Inspector edits name, shape, position/rotation/scale, colour, and the wrap-around
rainbow gradient material. Panels are dockable; the layout is saved to `editor_layout_v2.ini`.

## Features

- **Scenes**: JSON `.scene` files (Ctrl+N / Ctrl+O / Ctrl+S / Ctrl+Shift+S), with a prompt for unsaved changes.
  `VulkanEngine.exe scenes\demo.scene` opens one directly.
- **Undo / redo**: Ctrl+Z / Ctrl+Y (or Ctrl+Shift+Z), 100 steps, covers every edit.
- **Play mode**: Ctrl+P or the buttons in the menu bar. Simulates rigid bodies (Jolt Physics); stopping restores the scene.
- **Player**: any object with *Player* ticked is moved with WASD, jumps with Space, and is followed by the camera.
- **Lighting**: sun with soft shadows, up to 16 point lights (no shadows), roughness / metallic / glow materials.
- **Model import**: Wavefront `.obj` geometry (no textures or materials). Models are referenced by the scene, not copied.
  Moving models collide as their convex hull; static ones use their exact triangles.

## Plugins and AI agents

The engine is meant to be used by people and AI agents alike. The **plugin ribbon** below the menu bar holds optional
parts of the editor, each with a switch (*Plugins > Show Ribbon* hides it). Settings are kept in `editor_plugins.json`.

**AI Agent** is an [MCP](https://modelcontextprotocol.io) server built into the editor. It is off until you turn it on.
Agents then work in the same live scene as you: every change they make is visible at once and is one undo step.

1. Turn on *AI Agent* in the ribbon, or start the engine with `VulkanEngine.exe --mcp [port]` (for that run only).
2. Claude Code finds the server through this folder's `.mcp.json`. Elsewhere, run
   `claude mcp add --transport http vulkan-engine http://127.0.0.1:8765/mcp` (*Connect...* has a copy button).

| Tools | |
|---|---|
| `get_scene`, `screenshot` | Look at the scene. The only ones available in *Read-only* mode |
| `create_entities`, `update_entities`, `delete_entities`, `set_environment` | Edit, in all-or-nothing batches |
| `set_camera`, `select_entity` | Show something to the user |
| `control_play`, `step_simulation` | Play in real time, or test by advancing an exact time |
| `undo`, `redo`, `new_scene`, `open_scene`, `save_scene` | History and files |

The server accepts connections only from this computer and refuses requests made by web pages. It has no password, so any
program you run can use it while it is on. Agents cannot discard unsaved changes or replace another file without saying so
explicitly. **When adding an engine feature, add it to `src/agent/AgentTools.cpp` too.**

To add a plugin, derive from `Plugin` (`src/plugins/Plugin.h`) and register it in `PluginManager`'s constructor.

## Tests

Headless tests cover undo, model import, scene files, physics, the agent tools and the MCP server:

```powershell
cmake --build build --config Debug --target engine_tests
ctest --test-dir build -C Debug -j4
```

## Layout

| Path | Purpose |
|---|---|
| `src/core/Window.*` | GLFW window, resize/minimize handling |
| `src/render/VulkanContext.*` | Instance, validation, surface, GPU selection, device/queue, MSAA level |
| `src/render/Swapchain.*` | Swapchain, MSAA colour + depth targets, recreation on resize |
| `src/render/Mesh.*` | Procedural primitives and grid |
| `src/render/MeshLibrary.*` | `.obj` import and cache |
| `src/render/Renderer.*` | Pipelines (solid, outline, lines, sun shadow map), per-frame UBO, draws scene + UI |
| `src/scene/Scene.*`, `Camera.*` | Entities, environment, orbit camera, picking rays |
| `src/scene/SceneIO.*`, `History.h` | Scene files, undo/redo |
| `src/physics/PhysicsWorld.*` | Rigid-body simulation used by play mode (Jolt) |
| `src/editor/Editor.*` | ImGui panels, gizmos, picking, shortcuts |
| `src/editor/EditorSession.cpp` | Scene file handling, play mode |
| `src/editor/Theme.*` | Editor palette, fonts, DPI scaling, vector icons, custom widgets |
| `src/plugins/` | Plugin interface, ribbon, the AI Agent plugin |
| `src/agent/` | MCP server, agent tools, and `EngineHost`, the interface between plugins and the editor |
| `shaders/mesh.vert/.frag` | Lit / rainbow-gradient / unlit shading |
