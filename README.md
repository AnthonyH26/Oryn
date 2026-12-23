# VulkanEngine

C++20 / Vulkan 1.3 engine with a real-time scene editor (Dear ImGui + ImGuizmo).

## Build (Windows, Visual Studio 2022 + Vulkan SDK)

Requires the [Vulkan SDK](https://vulkan.lunarg.com/) (headers, volk, glslc, validation layers).
GLFW, GLM, EnTT, Dear ImGui (docking), ImGuizmo, nlohmann/json, Jolt Physics, cpp-httplib, cgltf, stb, Draco,
meshoptimizer, Basis Universal and the Vulkan Memory Allocator are downloaded by CMake.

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
| Drag from **Assets** | Models into the viewport; textures onto an object or an Inspector slot |
| Drag from Windows Explorer | The same, for files anywhere on disk |
| LMB in viewport | Select object (ray picking) |
| RMB drag | Orbit camera |
| MMB drag / Shift+RMB drag | Pan |
| Mouse wheel | Zoom |
| W / E / R | Move / Rotate / Scale gizmo |
| L | Toggle local/world gizmo space |
| Ctrl (while dragging) | Snap |
| F | Focus selected (also: double-click in hierarchy) |
| Drag a row in the hierarchy | Onto another: make it a child. Between two: put it there. Into the space below: no parent |
| Ctrl+D / Del / Esc | Duplicate / Delete (both with children) / Deselect |

The Inspector edits the name, the transform and the components of the selected entity; *Add component* adds more, and
the bin beside a component removes it. Panels are dockable; the layout is saved to `editor_layout_v2.ini`.

## Features

- **Entity component system**: a scene is an [EnTT](https://github.com/skypjack/entt) registry. Every entity has a name and
  a transform, and any combination of *Mesh*, *Material*, *Light*, *Physics*, *Player* and *Camera*; see [below](#entities-and-components).
- **Hierarchy**: entities can have a parent, whose movement, rotation and scale they follow; see [below](#parents-and-children).
- **Scenes**: JSON `.scene` files (Ctrl+N / Ctrl+O / Ctrl+S / Ctrl+Shift+S), with a prompt for unsaved changes.
  `VulkanEngine.exe scenes\demo.scene` opens one directly. Older files (version 1 to 4) still open;
  saving writes version 5, which older builds of the engine cannot read.
- **Undo / redo**: Ctrl+Z / Ctrl+Y (or Ctrl+Shift+Z), 100 steps, covers every edit.
- **Play mode**: Ctrl+P or the buttons in the menu bar. Simulates rigid bodies (Jolt Physics); stopping restores the scene.
- **Player**: any entity with a *Player* component is moved with WASD and jumps with Space, or with a gamepad. Without a camera in the scene, the view orbits it.
- **Input mapping**: *View > Input Mapping* sets which keys, mouse buttons and gamepad controls trigger which actions. It is saved in the scene.
- **Triggers**: a *Physics* component of type *Trigger* is an area that reports what enters and leaves it. *View > Game Events* lists that and
  all collisions while playing.
- **Player program**: `OrynPlayer.exe my.scene` plays a scene without the editor. Esc frees the mouse, a click catches it again.
- **Cameras**: *Fixed*, *Follow*, *First person* or *Third person*. Add one with *Camera* in the Hierarchy, and *Look through* it in the
  Inspector. In first and third person, click into the game to look around with the mouse; Esc frees it. See [below](#cameras-and-cutscenes).
- **Lighting**: sun with soft shadows; point, spot and directional lights with optional shadows; ambient light, fog and exposure.
  Up to 4,096 lights in view (32 of them directional). Those with shadows share 32 shadow maps (a point light takes 6, the others 1),
  which go to the lights that look largest; lights beyond that shine without shadows.
- **Model import**: glTF 2.0 (`.glb`, `.gltf`; preferred) and `.obj` with `.mtl`, including materials and textures. A file
  becomes one object. Models and textures are referenced by the scene, not copied.
  Compressed glTF works too: Draco and meshopt geometry, and Basis Universal (KTX2) textures.
  Not supported: WebP textures.
  Moving models collide as their convex hull in the default pose; static ones use their exact triangles.
- **Animation**: skeletons, moving parts and morph targets of glTF files, with state machines, blending and IK; see [below](#animation).

- **Materials**: metallic/roughness with colour, normal, metallic/roughness, occlusion and emissive maps, cut-outs and
  transparency. Use those of the model file, or *Custom* ones with your own textures (PNG, JPEG, TGA, BMP, KTX2 with Basis Universal).
  Metallic/roughness maps use the glTF layout (green = roughness, blue = metallic); normal maps are +Y up.
- **Assets panel**: finds all models and textures in the asset folder (`assets/`, change it with *Folder...*) and its
  subfolders, with thumbnails. Changes on disk show up within seconds, also in the scene. Thumbnails and details are
  cached in `editor_cache/`, which can be deleted at any time; models themselves are read again at each start.

## Performance

*View > Performance*, or the agent tool `get_performance`, shows where the time and memory go. Use a Release build to judge speed.

- **The GPU decides what to draw.** The CPU writes one 144-byte record per object, on all cores. A compute shader checks each against
  the view and every shadow map, and objects with the same mesh are drawn with one indirect draw. All meshes share one vertex
  and one index buffer in GPU memory, and all textures one descriptor array.
- **Levels of detail** are made when a model is imported (up to three simpler versions, by meshoptimizer), and used where the
  difference is below one pixel.
- **Lights** are sorted into 16 x 9 x 24 cells of the view, so a pixel only computes those that reach it. A shadow map is drawn again only if
  something in it has changed.
- **All CPU cores** (`src/core/Jobs.h`) work on preparing frames, undo snapshots, model and texture import, levels of detail, previews
  (half of them) and physics. Use `jobs::parallelFor` for new work on many items.
- **Memory**: undo steps share all entities that did not change. Opening another scene frees the models and textures that it does not use.
  Only 256 thumbnails are kept in RAM. GPU memory that is still allocated when the engine closes is reported as a leak.

Not there yet: skipping objects hidden behind others (occlusion culling), streaming parts of a world or of a texture, and compressed
textures in GPU memory. Transparent objects are sorted and drawn one by one. When physics cannot keep up, the game runs in slow motion.
See also [TODO.md](TODO.md).

## Entities and components

| Component | JSON key | |
|---|---|---|
| `Transform` | `position`, `rotation`, `scale` | Always present, like the name |
| `MeshRenderer` | `mesh` | A primitive or a model |
| `Surface` | `material` | Without one, a mesh uses the materials of its model, or plain grey |
| `Light` | `light` | Point, spot or directional. The last two shine along the entity's -Z axis |
| `RigidBody` | `rigidBody` | Shaped like the mesh; without one, an invisible box of the entity's scale |
| `PlayerController` | `player` | Always moves as a dynamic body |
| `GameCamera` | `camera` | Shows the game while playing. Looks along the entity's -Z axis |
| `Animator` | `animation` | Moves a model that has clips |
| `BoneAttachment` | `attachment` | Follows a bone of the parent |

Scene files and the agent tools use the same JSON: `{"name": "Lantern", "position": [0, 2, 0], "mesh": {"shape": "Sphere"}, "light": {"intensity": 9}}`.

Systems (renderer, physics, picking) read the registry through EnTT views. Entities are created and destroyed only through
`Scene`, which also keeps their order. Undo, play mode and files work on `EntityData`, a plain copy of an entity. `entt::entity`
handles change when a scene is restored; the `id` that agents see does not, and is never reused while the program runs.
The steps for adding a component are at the top of `src/scene/Components.h`.

## Parents and children

A `Transform` is relative to the parent (`parent` in scene files is its id). `Scene::world(e)` returns where the entity is in the
world, and `Scene::setWorld` puts it somewhere. The Inspector shows either, and agents choose with `space`.

- **Changing the parent** (`Scene::setParent`) leaves the entity where it is in the world.
- **Position, rotation and scale are combined separately**, so a rotated child of an unevenly scaled parent is not skewed; its scale
  is along its own axes.
- **Physics**: bodies beneath a dynamic one become part of it, whatever their own type, and add their mass if they are dynamic.
  Players always have a body of their own. Beneath anything that does not move, bodies are independent.
- **Cameras** can be children, too: a *Fixed* one beneath the player goes along with it.
- **Order**: `Scene::entities()` lists each entity directly before its children. The renderer works out all world transforms once per
  frame, level by level on all cores (`WorldTransforms`).

## Animation

A model with clips gets an *Animation* component that plays the first one. The Inspector chooses another and previews all of them without
playing; *View > Animation* shows the rest. `assets/models/robot.glb` is there to try it out (made by `tools/make_robot.mjs`).

- **States** play a clip, or blend several by one or two parameters, such as walking and running by speed.
- **Transitions** fade from one state to another when their conditions apply, or when the state has ended.
- **Parameters** are numbers, yes or no, or triggers. They are set by game code, or fill themselves: with the speed of the object, or with an
  action of the input mapping.
- **Layers** play on top of each other. One that is limited to a bone lets a character wave while walking.
- **Events** are reported when a clip reaches a time, for example for footsteps.
- **IK**: a hand reaches for an object, the head looks at one, or a foot stands on the ground below it (only while playing). Hands and feet need
  two bones above them. Models are expected to look along +Z, as glTF asks for.
- **Bones**: a child with a *Bone* component follows that bone, such as a sword a hand. Triggers can do so, too; solid bodies stay behind.
- **How it works**: `src/animation` works out all poses on all cores. The vertex shader applies them, so characters with the same model are
  drawn together, and distant ones only cost as much as their simpler mesh. Up to 4 bones for each vertex.

## Game code

Games are written in C++ against [`src/game/Game.h`](src/game/Game.h), which has an example at the top. Put your `.cpp` files into a folder `game/`
beside `src/`: they become part of the editor's play mode and of `OrynPlayer`. The API offers entities, components, input actions, timers,
events, forces, ray casts and cameras, and shows nothing of Vulkan, EnTT or Jolt.

- **Libraries**: `runtime` (scene, physics, input, game API) needs no window or GPU; `graphics` (window, renderer) shows it. The editor, the player
  and the tests all use the same `Runtime` class.
- **Order in a frame**: input, timers, `onUpdate`, physics, events, cameras.
- **Changes during the game** are gone when it stops, as in the editor's play mode in general.
- **Agents** hold down actions with `step_simulation`, act on the running game with `change_game`, and look with `raycast` and `get_events`.

## Cameras and cutscenes

While playing, the camera that *started last* is used. Each has a start time, how long it lasts (0 = until another one starts), and
the time to glide to it from the previous camera (0 = cut). When one has run out, the camera before it returns. For example:

| Camera | View | Starts at | Lasts | Glide |
|---|---|---|---|---|
| Eyes | First person | 0 | 0 | 1 |
| Shot 1 | Fixed | 0 | 3 | 0 |
| Shot 2 | Fixed | 3 | 4 | 2 |

This opens on *Shot 1*, moves over to *Shot 2*, and glides into the eyes of the player after 7 seconds. The list at the top of the
viewport switches cameras by hand while playing. The player can already move during a cutscene. The logic is in `src/scene/CameraDirector.*`.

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
| `get_scene`, `screenshot`, `list_assets`, `preview_asset`, `get_performance` | Look at the scene, the assets and the speed. `get_scene` returns 500 entities at a time. The only ones available in *Read-only* mode |
| `create_entities`, `update_entities`, `delete_entities`, `set_environment` | Edit, in all-or-nothing batches |
| `set_camera`, `view_camera`, `select_entity` | Show something to the user; look through a camera of the scene or switch to it |
| `control_play`, `step_simulation` | Play in real time, or test by advancing an exact time |
| `set_asset_folder` | Choose where to look for assets |
| `undo`, `redo`, `new_scene`, `open_scene`, `save_scene` | History and files |

The server accepts connections only from this computer and refuses requests made by web pages. It has no password, so any
program you run can use it while it is on. Agents cannot discard unsaved changes or replace another file without saying so
explicitly. **When adding an engine feature, add it to `src/agent/AgentTools.cpp` too.**

To add a plugin, derive from `Plugin` (`src/plugins/Plugin.h`) and register it in `PluginManager`'s constructor.

## Tests

Headless tests cover the job system, levels of detail, memory leaks (counted in Debug builds), undo, entities and components, cameras, model and texture import, compressed files, the asset folder and its cache, scene files, physics, the agent tools and the MCP server:

```powershell
cmake --build build --config Debug --target engine_tests
ctest --test-dir build -C Debug -j4
```

## Layout

| Path | Purpose |
|---|---|
| `src/core/Window.*` | GLFW window, resize/minimize handling |
| `src/core/Jobs.*` | One thread per core for work that can be split up |
| `src/render/VulkanContext.*` | Instance, validation, surface, GPU selection, device/queue, MSAA level |
| `src/render/GpuMemory.cpp` | Buffers and images in GPU memory, leak report |
| `src/render/GpuScene.*` | All meshes and textures on the GPU, following the libraries below |
| `src/render/Swapchain.*` | Swapchain, MSAA colour + depth targets, recreation on resize |
| `src/render/Mesh.*` | Procedural primitives and grid |
| `src/assets/` | glTF / OBJ / image import, decompression, levels of detail, previews and their cache, `AssetDatabase` (watches the asset folder) |
| `src/render/MeshLibrary.*`, `TextureLibrary.*` | Models and textures in use, loaded once each, freed when no longer needed |
| `src/render/GpuTextures.*` | Texture upload, mipmaps |
| `src/render/Renderer.*` | Pipelines, instances, lights and shadow maps of each frame, indirect draws, UI, statistics |
| `src/scene/Components.*` | The components, and `EntityData`, an entity as a plain value |
| `src/scene/Scene.*`, `Camera.*` | Registry, entity order, environment, orbit camera, picking rays |
| `src/scene/CameraDirector.*` | Which camera shows the game, and how it moves |
| `src/scene/SceneIO.*`, `Snapshot.*`, `History.h` | Scene files (and their JSON, shared with the agent tools), undo/redo |
| `src/physics/PhysicsWorld.*` | Rigid-body simulation used by play mode (Jolt) |
| `src/editor/Editor.*` | ImGui panels, gizmos, picking, shortcuts |
| `src/editor/EditorSession.cpp` | Scene file handling, play mode |
| `src/editor/EditorAssets.cpp`, `ThumbnailAtlas.*` | Assets panel, drag and drop, texture slots |
| `src/editor/Theme.*` | Editor palette, fonts, DPI scaling, vector icons, custom widgets |
| `src/plugins/` | Plugin interface, ribbon, the AI Agent plugin |
| `src/agent/` | MCP server, agent tools, and `EngineHost`, the interface between plugins and the editor |
| `shaders/cull.comp`, `lights.comp` | Which objects are visible, which lights reach which cell |
| `shaders/mesh.vert/.frag` | Lit / rainbow-gradient / unlit shading, normal maps |
