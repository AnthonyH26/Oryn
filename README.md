# VulkanEngine

[![Build and test](https://github.com/AnthonyH26/Oryn/actions/workflows/build.yml/badge.svg)](https://github.com/AnthonyH26/Oryn/actions/workflows/build.yml)

C++20 / Vulkan 1.3 engine with a real-time scene editor (Dear ImGui + ImGuizmo).

**[Documentation](https://oryn-docs.github.io)**: getting started, a tutorial, scripting and guides. Its source is [here](https://github.com/oryn-docs/oryn-docs.github.io); after changes to `Runtime/script/oryn.pyi`, copy that file to its `tools/`.

## Build (Windows, Visual Studio 2022 + Vulkan SDK)

Requires the [Vulkan SDK](https://vulkan.lunarg.com/) (headers, volk, glslc, validation layers).
GLFW, GLM, EnTT, Dear ImGui (docking), ImGuizmo, nlohmann/json, Jolt Physics, cpp-httplib, cgltf, stb, Draco,
meshoptimizer, Basis Universal, libwebp, miniaudio, nanobind, bc7e, AMD FidelityFX Super Resolution 2, Intel XeGTAO, yyjson, fpng, earcut, Recast/Detour, GameNetworkingSockets with Protocol Buffers, Python 3.14 (for scripts) and the Vulkan Memory Allocator are downloaded by CMake.
Python does not have to be installed; what scripts need is copied beside the programs (16 MB in `python/`, and two DLLs).

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Debug
.\build\Debug\VulkanEngine.exe
```

Or open the folder in Visual Studio ("Open a local folder") and press F5.
Debug builds enable the validation layer automatically.

`Oryn Demo.oryn` is a scene to try things out, and `examples/` has small finished games: *Gem Hunt*, which the [tutorial](https://oryn-docs.github.io/tutorial/) makes, and *Graph Gem*, whose script is drawn as a graph.

## Editor controls

| Input | Action |
|---|---|
| Hierarchy buttons / **Add** menu | Add shapes, lights, cameras, a player, sounds, menus (*UI*) and particles |
| Drag from **Assets** | Models into the viewport; textures and scripts onto an object or an Inspector slot |
| Right-click in **Assets** | *Rename or move*, for files and their folders: everything in the project that uses them is corrected, and scripts that name them are pointed out |
| **File > Rename Scene** | The same for the open scene; *Rename...* in *View > Project* for each other one |
| Drag from Windows Explorer | The same, for files anywhere on disk |
| LMB in viewport | Select object (ray picking) |
| Hold RMB | Fly: the mouse looks around, W A S D move, E and Q go up and down, Shift is faster, the wheel changes the speed |
| Alt+LMB drag | Orbit around the point in the middle |
| MMB drag | Pan |
| Mouse wheel | Zoom |
| W / E / R | Move / Rotate / Scale gizmo |
| L | Toggle local/world gizmo space |
| Ctrl (while dragging) | Snap |
| F | Focus selected (also: double-click in hierarchy) |
| Drag a row in the hierarchy | Onto another: make it a child. Between two: put it there. Into the space below: no parent |
| Ctrl or Shift + click, or drag a box | Select several. Gizmo, Inspector, and the keys below work on all of them |
| Ctrl+C / X / V | Copy, cut and paste, also into other scenes and other windows of the editor |
| Ctrl+G / H / Ctrl+A | Group / Hide or show in the editor / Select all |
| Ctrl+D / Del / Esc | Duplicate / Delete (both with children) / Deselect. *Edit > Duplicate Many* makes rows and grids |
| End | Let the selected object down onto what is below it |
| Right-click in the hierarchy | Also *Lock* (cannot be selected in the viewport, moved or deleted, also not by agents) and *Make prefab* |

The Inspector edits the name, the transform and the components of the selected entity; *Add component* adds more, and
the bin beside a component removes it. Panels are dockable; the layout and all other settings of the editor are kept in `%LOCALAPPDATA%\Oryn Editor`.

## Features

- **Entity component system**: a scene is an [EnTT](https://github.com/skypjack/entt) registry. Every entity has a name and
  a transform, and any combination of *Mesh*, *Material*, *Light*, *Physics*, *Player*, *Camera*, *Sound* and *Scripts*; see [below](#entities-and-components).
- **Hierarchy**: entities can have a parent, whose movement, rotation and scale they follow; see [below](#parents-and-children).
- **Projects**: a folder with everything that belongs to a game, from which *Build Game* makes a program of its own; see [below](#projects-and-finished-games).
- **Scenes**: JSON `.scene` files (Ctrl+N / Ctrl+O / Ctrl+S / Ctrl+Shift+S), with a prompt for unsaved changes.
  `VulkanEngine.exe scenes\demo.scene` opens one directly. Older files (version 1 to 5) still open;
  saving writes version 6, which older builds of the engine cannot read.
- **After a crash**: unsaved changes are kept every few seconds while you work, and the editor offers them at the next start. If the graphics driver
  gives up, the editor starts again by itself with the scene as it was. *View > Error Log* shows what went wrong. All of this stays in `%LOCALAPPDATA%\Oryn Editor`.
- **Undo / redo**: Ctrl+Z / Ctrl+Y (or Ctrl+Shift+Z), 100 steps, covers every edit. *Edit > Undo List* says what each step has done and whether an agent did it, and goes to any of them.
- **Lining up**: what is dragged stops where it is level with something close by. **Search** in the hierarchy finds names, components and scripts.
- **Play mode**: Ctrl+P or the buttons in the menu bar. Simulates rigid bodies (Jolt Physics); stopping restores the scene.
- **Player**: any entity with a *Player* component is moved with WASD, jumps with Space, sprints with Shift, crouches with C and walks slowly with Alt, or with a
  gamepad. It climbs stairs and slopes; see [below](#players). Without a camera in the scene, the view orbits it.
  A new player is a human character that turns to where it goes. `scenes\character.scene` shows it, with stairs, a ramp and a low passage.
- **Input mapping**: *View > Input Mapping* sets which keys, mouse buttons and gamepad controls trigger which actions. It is saved in the scene, or for
  the whole project with *Use for all scenes of the project*.
- **Triggers**: a *Physics* component of type *Trigger* is an area that reports what enters and leaves it. *View > Game Events* lists that and
  all collisions while playing.
- **Collision shapes**: *View > Collision Shapes* draws what bodies really collide as, in the editor and while playing: static ones green, dynamic ones orange, triggers yellow, players blue.
- **Player program**: `OrynPlayer.exe my.scene` or `OrynPlayer.exe "My Game.oryn"` plays without the editor, straight from the files that you edit. Esc frees the mouse, a click catches it again.
- **Cameras**: *Fixed*, *Follow*, *First person* or *Third person*. Add one with *Camera* in the Hierarchy, and *Look through* it in the
  Inspector. In first and third person, click into the game to look around with the mouse; Esc frees it. See [below](#cameras-and-cutscenes).
- **Screens and maps**: a camera with a *Picture* draws what it sees into it, to be used wherever a texture is, in materials and menus. Without *Perspective*, a camera shows a map, a strategy game or a 2D game; see [below](#cameras-that-draw-into-a-picture).
- **Mirrors, glass and water**: *Mirror*, *Opacity*, *Refraction*, *Clarity* and *Waves* of a material, or *Water* and *Mirror* in the list of what to add; see [below](#mirrors-glass-and-water).
- **Lighting**: every new scene has a *Sun*, a directional light that can be moved, changed and deleted like anything else (also under
  *Environment*). The ambient light of the sky comes with it: without any light, a scene is dark. Scenes from before get their sun when opened.
  Point, spot and directional lights with optional shadows; ambient light, fog and exposure.
  With a *Size*, a light casts shadows that are sharp where things touch and get softer farther away; new suns have 1°. A mesh whose *Casts shadows* is off lets light through, such as a lampshade.
  The sun casts shadows in up to four ranges, sharper near the camera; how far is under *Environment*.
- **Fog** can lie on the ground (*Fog height*) and show beams of the sun and of lamps, with shadows in them (*Light in fog*), all under *Environment*. The light is worked out in a coarse
  volume in front of the camera (`shaders/fog.comp`), so that smoke, glass and the sky fade into it, too. Lamps and shadows count up to 100 m.
- **Day and night**: *Environment > Day and night* draws the sky by the time of day: blue air, red evenings, clouds that move with the wind, stars and a moon. It lights the scene, and moves and
  colours the light of the sun. With *Day lasts*, the time goes on while playing. The model of the air is one file, `shaders/daysky.glsl`, which is compiled for the GPU and as C++, so that the light on
  surfaces is that of the sky one sees. Scripts change it, and fog, wind and the rest, with `game.environment`; in a multiplayer game, those of the server are seen by all.
- **Sky pictures**: *Environment > Sky picture* takes a picture of all directions (`.hdr`, or an ordinary one). It is seen behind everything, lights the scene and is reflected by metals.
- **Picture**: light stays in full range until one last pass, with tone mapping, contrast, colours, glow around bright things, darker corners (ambient occlusion) and reflections of what is near, all under *Environment*.
- **Quality**: *View > Picture Quality* for the editor; players have a setting of their own, see [below](#game-settings).
- **Many lights**: up to 4,096 lights in view (32 of them directional). Those with shadows share 48 shadow maps (a point light takes 6, the others 1),
  which go to the lights that look largest; lights beyond that shine without shadows.
- **Model import**: glTF 2.0 (`.glb`, `.gltf`; preferred) and `.obj` with `.mtl`, including materials and textures. A file
  becomes one object, or with *Add to scene in parts* (or Ctrl while dragging) one object for each of its parts, placed as in the file: the door of a house turns around its hinge.
  A part can also be used by itself, as `house.glb#Door`. Models and textures are referenced by the scene, not copied.
  Compressed glTF works too: Draco and meshopt geometry, and Basis Universal (KTX2) and WebP textures.
  Moving models collide as their convex hull in the default pose, and players with a skeleton as an upright capsule; static ones use their exact triangles,
  or, above 2,000 of them, fewer that are right within a centimetre. Walking against a bed of 100,000 triangles took 20 to 90 ms per frame before, and single moments in a furnished house up to 590 ms; now it is about 0.4 ms, and 13 ms at worst.
- **Animation**: skeletons, moving parts and morph targets of glTF files, with state machines, blending and IK; see [below](#animation).
- **Scripts**: game code in Python that belongs to objects, with values in the Inspector, taking effect as soon as the file is saved; see [below](#scripts). They can also be drawn as graphs with nodes and lines, without writing code.
- **Levels**: *Add > Building Block* has stairs, ramps, arches, walls with doors and windows, and outlines pulled up to a height, all adjustable. Prefabs are objects with everything
  beneath them as a file, whose copies follow its changes. *View > Check Scene* finds mistakes. See [below](#levels-prefabs-and-tests).
- **Landscapes**: *Add > Terrain* is ground with hills and up to eight materials. Brushes raise, smooth, flatten, roughen and paint it; hills can also be made from a seed or a greyscale
  picture, and materials spread by slope and height. Grass, trees, bushes, rocks and models grow on the materials that you choose, and move in the wind. See [below](#landscapes).
- **Large worlds** in pieces: a game only loads the areas that are near; see [below](#large-worlds).
- **Tests of games**: *View > Game Tests* plays scenes by itself and says whether everything happened as it should; see [below](#levels-prefabs-and-tests).
- **Building blocks**: menus and displays, particles, characters that find their way, saved games, joints and collision layers; see [below](#building-blocks-for-games).
- **Game settings**: what players can change, such as volumes, full screen and keys, with a menu to start from; see [below](#game-settings).
- **Playing together**: peer-to-peer or with dedicated servers, as each project decides; everybody's character moves at once, objects are shared with a component, and scripts call functions on other computers. To try it out, more players join in windows, or are played by an agent. See [below](#playing-together).
- **Sound**: effects and music that come from objects in the world or are heard everywhere, with volumes for groups; see [below](#sound).

- **Materials**: metallic/roughness with colour, normal, metallic/roughness, occlusion and emissive maps, cut-outs and
  transparency. Use those of the model file, or *Custom* ones with your own textures (PNG, JPEG, WebP, TGA, BMP, HDR, KTX2 with Basis Universal).
  Metallic/roughness maps use the glTF layout (green = roughness, blue = metallic); normal maps are +Y up. As a file, many objects share one material; see [below](#levels-prefabs-and-tests).
- **Patterns without a texture**: dirt, rust, worn paint, snow, moss, marble and terrazzo, worked out for each pixel (`shaders/pattern.glsl`), also on top of the materials of a model. Each object looks a little different. Scripts can let
  something rust or get covered with snow with `entity.material.pattern_amount`, and have the same kind of smooth random numbers with `game.noise()`. A floor that fills most of the view costs about 0.4 ms on a laptop RTX 3070 Ti.
- **Light that passes through** skin, wax, jade and leaves: how much is left follows from the shadow maps, which know where the light gets in. Lights without shadows only soften the edge between light and dark.
- **Decals**: dirt, signs and markings on the surfaces in a box, with all that a material has, also on landscapes. Drag a texture into the view with *Ctrl* held. Attached to something that moves, they cover only that.
- **Assets panel**: finds all models, textures, sounds and scripts in the asset folder (`assets/`, or that of the project; change it with *Folder...*) and its
  subfolders, with thumbnails. Changes on disk show up within seconds, also in the scene. Thumbnails and details are
  cached in `%LOCALAPPDATA%\Oryn Editor\editor_cache`, which can be deleted at any time; models themselves are read again at each start.

## Projects and finished games

A project is one file, such as `My Game.oryn`, like a `.sln` in Visual Studio or a `.uproject` in Unreal. It has the settings (name, first scene, window,
input mapping, what players can change); `assets/` and `scenes/` are beside it and are loaded along with it. *File > New Project* makes them, with a first scene to play at once.

Open it with *File > Open Project*, by dragging it into the editor, with `VulkanEngine.exe "My Game.oryn"`, or by double-clicking it in Windows, once
*File > Open .oryn Files by Double-Click* is ticked. The editor opens the last project when it starts, and remembers the recent projects and the scenes of each. This repository is
a project, too: `Oryn Demo.oryn`. Without a project, everything works on single scenes as before.

*File > Build Game* shows the settings and makes the **finished game**, in `build/<name>` of the project. The folder can be copied to another
computer with Windows and a graphics card for Vulkan 1.3; nothing has to be installed, and neither the editor nor the server for agents is in it.

- **What is in it**: all scenes in `scenes/` (those that you untick stay out), and the models, textures, sounds and scripts that they use. Files that scripts name,
  such as `game.play_sound("../sounds/chime.wav")`, are found, too. If a script puts a name together, add the folder under *Also in the game*.
- **Prepared assets**: models are stored the way the engine needs them, with their levels of detail, and textures as BC7 with all smaller sizes, which take a quarter
  of the GPU memory. The mannequin loads in 3 ms instead of 35, a picture of 2048 x 2048 in 6 ms instead of 83 (`engine_tests benchLoading`). Results are kept
  in the same cache, so the next build only does what has changed.
- **Start**: a small game shows its first picture after 0.6 s, and after about 2 s when it starts for the first time on a computer or after an update of the graphics driver, which then has to compile
  the shaders. All cores share that work, and the driver keeps the result (laptop with an RTX 3070 Ti).
- **Size**: about 14 MB, or 30 MB with scripts because of Python, plus the assets.
- **From scene to scene**: `game.load_scene("Level 2")` in scripts, `Game::loadScene` in C++. `game.quit()` ends the game. In the editor, stopping
  brings back the scene that you were editing.
- **Licences** of the libraries are in `licences.txt`. Texts such as `mannequin_license.txt` beside an asset come along with it. The scripts are in the game as readable files.
- **Errors** of a finished game are written to `%LOCALAPPDATA%\<name>\errors.txt`.
- **Icon and details**: *Icon*, *Version* and *Author* in *View > Project* are what Windows shows about the program, in the Explorer, the taskbar and its properties.
- **A loading screen**: files of the next scene are read on other threads (`Runtime/runtime/LoadingScreen.*`), while a bar shows how far it is, or a prefab of your own. In a test with 16 noisy PNG files of 4096 x 4096, the slowest picture took 42 ms;
  before, the window stood still until all of them were read. What takes less than a quarter of a second shows none.
- **A lost graphics card**, such as after an update of its driver: the game starts again by itself and goes on where it was, unless it was connected to others.
- **Safe to repeat**: a build only replaces files that an earlier one has made, and refuses folders with other things in them.

A project file never switches on plugins, such as the server for agents: that stays a choice of the person at the computer. Files outside of the project folder can be
used, but a build points them out, because they get lost when the folder is moved.

## Performance

*View > Performance*, or the agent tool `get_performance`, shows where the time and memory go. Use a Release build to judge speed.

- **The GPU decides what to draw.** The CPU writes one 144-byte record per object, on all cores. A compute shader checks each against
  the view and every shadow map, and objects with the same mesh are drawn with one indirect draw. All meshes share one vertex
  and one index buffer in GPU memory, and all textures one descriptor array.
- **Levels of detail** are made when a model is imported (up to three simpler versions, by meshoptimizer), and used where the
  difference is below one pixel. Leaves, needles and other parts of hundreds of loose pieces cannot be simplified: there, some pieces are left out and the others
  become larger, so that a crown stays as dense as it was. Materials that call themselves transparent without any transparency are drawn as solid, which is much faster.
- **Lights** are sorted into 16 x 9 x 24 cells of the view, so a pixel only computes those that reach it. A shadow map is drawn again only if
  something in it has changed. While something moves in it, the map is kept a second time without that, so that a frame costs a copy and only what moves. In a furnished house with a player in it, this took
  the shadows from 18.6 to 0.8 ms of each frame, and the whole picture from 27 to 10 ms (High, Full HD, RTX 3070 Ti Laptop). Another level of detail alone doesn't count as a change: one map in twelve frames catches up with that.
- **Memory and start**: the shadow maps of the sun have 16 bits (those of lamps 32, as they would be too rough far away), and the glow 4 bytes for each pixel. KTX2 pictures go straight to
  what the graphics card reads, with their own smaller sizes. Compiled shaders are kept in `%LOCALAPPDATA%\Oryn`, for drivers that don't do that themselves.
- **What is hidden behind other things is not drawn.** The compute shader compares each object with the depth of the picture before. What seems hidden is checked again with the new depth, so that nothing
  appears too late. In a street of a test town with 22,000 objects, 585 are drawn instead of 5,608. With detailed models this took the GPU from about 4 to 3 ms; with simple shapes it makes no measurable difference
  outside of rooms. Used from 200 objects on; shadows and grass are not part of it.
- **Only what is seen is worked out**: how far everything solid is gets drawn first, and the picture goes on from there, so colors and light are calculated once for each place, for what is in front. Of closed shapes
  (`MeshData::closed`, found when a model is read), the backs are left out, unless the camera is inside, or it is mirrored. Together that saves the graphics card between 13 and about 40 % in the scenes of `tests/speed`, except
  where people and smoke fill the picture (no difference).
- **Shadows** are softened with four lookups per pixel that give the same as nine would. Where the sun shines on simple things, the main pass takes half as long.
  The samples of soft ones are shared by blocks of 2 x 2 pixels, which leaves about half the grain and costs about 0.5 ms in that house.
- **Saved games**: 5,000 moving bodies are saved in about 55 ms and loaded in 165 ms (`engine_tests benchSaves`).
- **Making things while playing** doesn't hold up the game: physics has room for 1,024 more bodies than the scene starts with. When that is used up, it makes room for twice as many, which takes a moment.
- **Digging while playing**: only the changed part of the ground's collision shape is made again. On 768 x 768 m with trees that takes under 2 ms, instead of 20 (`engine_tests benchPlayers`, which also shows what 1,000 shared
  things cost a server: 0.6 ms per frame if all of them move).
- **Walkers** get past each other on all cores, and look for a way again only if something has changed: 300 of them take 1.8 ms per step with their physics (`engine_tests benchNavigation`).
- **Big projects in the editor**: in a scene with 20,000 objects, finding out whether there is something new to undo takes 1 ms, and only happens while somebody works. Copying 10,000 objects takes 25 ms.
  Windows tells the editor when something in the assets folder changes, instead of the editor looking at all files again and again (`engine_tests benchEditing`).
- **Movement of other players** is sent to each player by distance: up to 60 m away in every tick, up to 150 m in every second one, beyond that in every fourth. It looks equally smooth, only a little later.
  Of shared things that change, only the components that differ are looked at.
- **5,000 timers** that ring in the same frame take 0.4 ms (`engine_tests benchScripts`). Pictures for agents are packed on another thread, so that the editor doesn't stop for them.
- **Dedicated servers** leave out menus, particles and what only a player would see, and keep an exact pace of 60 steps per second.
- **Particles** are moved and drawn by the GPU: 250,000 at once take about 2 ms on a laptop RTX 3070 Ti, and the CPU next to nothing (`engine_tests benchParticles`).
- **All CPU cores** (`Runtime/core/Jobs.h`) work on preparing frames, undo snapshots, model and texture import, levels of detail, previews
  (half of them) and physics. Use `jobs::parallelFor` for new work on many items.
- **Memory**: undo steps share all entities that did not change. Opening another scene frees the models and textures that it does not use.
  Only 256 thumbnails are kept in RAM. GPU memory that is still allocated when the engine closes is reported as a leak.

- **Compressed textures** in the editor, too: a new texture is shown at once as it is, and compressed to BC7 in the background. The result is kept in `%LOCALAPPDATA%\Oryn Editor\editor_cache\textures`,
  by the contents of the picture. Twelve textures of 4096 x 4096 need 742 instead of 1,384 MB of GPU memory with everything else, and the project opens in 0.8 instead of 1.5 s the next time.
- **Textures in the size that is needed**: compressed textures are only on the graphics card as large as what they are on needs them, in any direction, and are read again in another size on a background
  thread when somebody comes near. Twelve textures of 4096 x 4096 on cubes take 7 instead of 256 MB when one stands in front of them, and 1 MB from 200 m away. Those of terrains, plants, particles and menus are
  always in full size. The performance panel and `get_performance` show both numbers.
- **Very many bodies**: from 3,000 moving bodies on, physics no longer gives exactly the same result each time, which saves a fifth of the time: about 11 instead of 14 ms per step for 10,000 bodies in one pile
  (`engine_tests benchPile`).
- **Files**: scenes, saved games and what goes over the network are read with yyjson, saved games and terrains are packed with Zstandard, thumbnails are written with fpng, and textures are compressed with bc7e, which
  uses all lanes of the processor. A saved game with 5,000 bodies has 300 KB instead of 3.2 MB and is loaded in about 80 ms (`engine_tests benchSaves`); a texture of 2048 x 2048 with all its smaller sizes takes 135 ms
  (`engine_tests benchTextures`). What older versions have saved can still be opened.
- **An even pace**: with vertical sync, the engine waits until earlier pictures are on the screen (`VK_KHR_present_wait`). Otherwise, frames could come in pairs, which looks like stutter.

When physics cannot keep up, as with many more than 10,000 bodies in one pile, the game runs in slow motion.
See also [TODO.md](TODO.md).

## Entities and components

| Component | JSON key | |
|---|---|---|
| `Transform` | `position`, `rotation`, `scale` | Always present, like the name |
| `MeshRenderer` | `mesh` | A primitive, a building block or a model |
| `Surface` | `material` | Without one, a mesh uses the materials of its model, or plain grey |
| `Light` | `light` | Point, spot or directional. The last two shine along the entity's -Z axis |
| `RigidBody` | `rigidBody` | Shaped like the mesh, or as a box, sphere, capsule, cylinder or hull of its own size; without a mesh, an invisible box of the entity's scale. Can be kept from moving or turning along some axes |
| `Joint` | `joint` | Connects its body with another one or with the world |
| `Navigator` | `navigator` | Walks by itself to a goal |
| `ParticleEmitter` | `particles` | Fire, smoke, sparks. Sends them out along the entity's +Y axis |
| `UiElement` | `ui` | A part of a menu or display. Its place comes from its parent, not from the transform |
| `Terrain` | `terrain` | Ground with hills, materials and plants; see [below](#landscapes) |
| `Area` | `area` | What is beneath it is only in a running game while somebody is near; see [below](#large-worlds) |
| `PlayerController` | `player` | How it walks, jumps and crouches; see [below](#players) |
| `GameCamera` | `camera` | Shows the game while playing, or draws a picture for screens and maps. Looks along the entity's -Z axis |
| `Animator` | `animation` | Moves a model that has clips |
| `BoneAttachment` | `attachment` | Follows a bone of the parent |
| `AudioSource` | `sound` | Plays a sound file |
| `AudioListener` | `listener` | The game is heard from here instead of from the camera |
| `Scripts` | `scripts` | Python files or graphs, and their values; see [below](#scripts) |
| `NetworkObject` | `network` | Shared by all players; see [below](#playing-together) |
| `Decal` | `decal` | Puts the `material` of the entity onto the surfaces within its box, seen along its -Z, instead of a mesh |
| `PrefabPart` | `prefab` | Which part of which prefab it is, and what is different about it |
| `Tags` | `tags` | What it is, such as `["enemy"]`, for scripts and agents to find all of a kind. The only one that is a list |
| `Locked` | `locked` | Cannot be changed by accident, with everything beneath it. Finished games leave it out |
| `Hidden` | `hidden` | Not drawn in the editor's own view, with everything beneath it. Finished games leave it out |

Scene files and the agent tools use the same JSON: `{"name": "Lantern", "position": [0, 2, 0], "mesh": {"shape": "Sphere"}, "light": {"intensity": 9}}`.

Systems (renderer, physics, picking) read the registry through EnTT views. Entities are created and destroyed only through
`Scene`, which also keeps their order. Undo, play mode and files work on `EntityData`, a plain copy of an entity. `entt::entity`
handles change when a scene is restored; the `id` that agents see does not, and is never reused while the program runs.
The steps for adding a component are at the top of `Runtime/scene/Components.h`.

## Landscapes

A `Terrain` is a grid of heights around its entity: 64 for each tile along a side, one metre apart unless changed. A new one has 4 x 4 tiles, so it is 255 m long.

- **Files**: heights and paint are in `<scene>.terrain` beside the scene, compressed. A painted terrain of 256 x 256 heights takes about 160 KB, one of 2048 x 2048 about 6.5 MB.
- **Undo** shares all tiles that did not change, so a stroke of the brush only costs those that it touches.
- **Drawing**: patches of 32 x 32 squares, finer near the camera and without gaps between sizes. Only changed tiles go to the GPU.
- **Collision** is a height field of its own in the physics engine, and walkable ground is worked out again only where something changed. With a terrain, a scene has no invisible floor.
- **Plants** are not stored one by one. Where they stand follows from the ground, its paint and a few numbers (`Runtime/terrain/Plants.h`), so the picture, collisions and all computers of a game agree. Trees, bushes,
  rocks and models are ordinary instances with levels of detail; grass is made in the vertex shader from tufts that stay in GPU memory, and thins out with distance. Grass casts no shadows. At most 100,000 plants are solid.
- **Agents** have the tool `terrain` for the same operations as the brushes, along paths too, and set materials and plants with the component.
- **Scripts** change the ground with `shape_ground`, and ask with `ground_height` and `ground_layer`. Saved games keep changes. In multiplayer games, changes on the server reach everybody, also those who join later;
  but not the ground of a saved game that the server has loaded.

## Large worlds

An entity with an `Area` component holds a piece of the world: everything beneath it. In a running game, that is only in the scene while the camera or a player is within its distance
(150 m unless changed) of the outermost things in it. The editor always shows everything.

- **Making them**: *Edit > Split into Areas* sorts a whole scene by squares, and so does the tool `split_into_areas` for agents. Or add the component to an object and drag others onto it. Areas can be in areas.
- **Seen from afar**: large things, such as houses, can get areas of their own with a larger distance (*Large things* in the dialog, `large` and `far_distance` for the tool), so that a town in the distance is
  there without what stands in its rooms.
- **Without hitches**: models, textures, sounds and collision shapes are prepared on background threads, and at most one area changes per frame. Whoever is suddenly within 10 m, such as after
  teleporting, gets it at once. `engine_tests benchAreas`: running at 50 m/s through 7,500 objects with 25 different models of 7 MB, the slowest frame of the game takes 2.3 ms, and at most 4 of the models are in memory.
- **What comes back** is where it was, also if it was moved, and its scripts go on with their values. Meanwhile they are paused. Moving bodies keep their speed.
- **Finished games** and `OrynPlayer` don't even read the files of areas that are far away, and free them afterwards. The editor keeps them.
- **Always there** are areas in which a player is, and in multiplayer games those with shared entities. A dynamic body or a walking character that is still near keeps its area there.
- **Scripts** only find what is there. `entity.area_loaded` tells whether an area is. Saved games contain everything.
- **Not in pieces**: the terrain itself. What comes into view appears at once, so choose the distance larger than one can see, or let fog hide it.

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
playing; *View > Animation* opens the editor for state machines: a picture of the states and transitions, blends by one or two parameters on a line or plane, and a timeline with events. What is clicked is shown on the model at once, and
while the game runs it shows what plays. To try it out, there are `assets/characters/mannequin.glb`, a human with 45 clips, and
`assets/models/robot.glb` (made by `tools/make_robot.mjs`).

- **Characters**: *Set up walking* in the Inspector, or `"preset": "locomotion"` for agents, makes the states for standing, walking, running and
  jumping, and for crouching if there are any, from clips with such names. It measures how fast the feet push the ground in each clip, so that they don't slide. This is also done
  when a model with such clips becomes a player.
- **Clips from other files**: *Add clips from a file*, or drop a file from the Assets panel onto the model. Bones are matched by name, apart from
  upper and lower case, separators and prefixes such as `mixamorig:`. Movements are adapted to the size of the skeleton, but not to other
  proportions or another default pose. Such a file needs no mesh.
- **Root motion**: with this option, clips that lead somewhere, such as `Roll_RM`, move the object itself. Bodies still collide on the way.

- **States** play a clip, or blend several by one or two parameters, such as walking and running by speed.
- **Transitions** fade from one state to another when their conditions apply, or when the state has ended.
- **Parameters** are numbers, yes or no, or triggers. They are set by game code, or fill themselves: with the speed of the object, whether
  it stands on something, or with an action of the input mapping.
- **Layers** play on top of each other. One that is limited to a bone lets a character wave while walking.
- **Events** are reported when a clip reaches a time, for example for footsteps.
- **IK**: a hand reaches for an object, the head looks at one, or a foot stands on the ground below it (only while playing), for
  which the hips go down if a leg is too short. Hands and feet need
  two bones above them. Models are expected to look along +Z, as glTF asks for.
- **Bones**: a child with a *Bone* component follows that bone, such as a sword a hand. Triggers can do so, too; solid bodies stay behind.
- **How it works**: `Runtime/animation` works out all poses on all cores. The vertex shader applies them, so characters with the same model are
  drawn together, and distant ones only cost as much as their simpler mesh. Up to 4 bones for each vertex.
  Clips are shared by all characters. `engine_tests bench` measures the speed.

The mannequin and its animations are the [Universal Animation Library](https://opengameart.org/content/universal-animation-library) by
[Quaternius](https://quaternius.com/packs/universalanimationlibrary.html), in the public domain (CC0).

## Sound

Drag a `.wav`, `.ogg`, `.mp3` or `.flac` file from the Assets panel into the scene, or add a *Sound* component to any object. A double-click on
a file plays it. `scenes/character.scene` has music, footsteps and crates that knock.

- **When it plays**: from the start of the game, when something hits the object (louder if harder), when something enters its trigger area, with an
  event of its animation, or only when game code says so. The object can also be the parent, so that one can have several sounds.
- **In the world**: a sound has its full volume up to one distance, gets quieter from there and is silent at its range, which are shown as circles.
  It is heard from the active camera, or from the object with a *Listener* component. Without this option, it is heard everywhere, such as music.
- **Volumes**: *View > Sound Mixer* has those of the scene for everything and for groups (Music, Effects, Speech, or your own), and shows what is
  playing. *Mute* there is only for you.
- **Game code**: `Entity::playSound` and `stopSound`; `Game::playSound` for sounds without an object; `Game::setVolume`, which can fade; and the
  events `SoundStart` and `SoundEnd`.
- **Agents** cannot hear, but `get_audio` and `step_simulation` tell them what is playing, how loud it is for the listener, and the measured loudness
  of the whole. `preview_asset` shows a file's loudness from start to end.
- **How it works**: `Runtime/audio` mixes on the thread of the sound card. Sounds of up to 10 seconds are decoded when they are loaded; longer ones stay
  compressed in memory and are decoded while they play. The 64 loudest are mixed, and time goes on for the others. The sound card is only used while
  there is something to hear. Without one, and in `step_simulation`, the sounds are mixed all the same, so tests can measure them.
  `engine_tests benchAudio` measures the speed.

The sounds in `assets/sounds` are made by `tools/make_sounds.mjs` and can be used freely.

## Game settings

*View > Game Settings* lists what the engine knows, and the project ticks what its players can change: full screen, resolution, vertical sync, limit of the frame rate, picture quality, volumes (of everything and
of groups), speed and inversion of the camera, and keys. The rest stays as it is set there, and a game that ticks nothing has no settings. A project can add its own, such as a difficulty.

- **A menu**: *UI > Settings menu* in the Hierarchy makes one with everything that is ticked. It works without a script, and consists of ordinary panels, sliders and buttons to change as you like: their
  *Setting* says what they show and change. A script opens it with `game.find("Settings Menu").ui.visible = True`.
- **Keys**: each action has room for a second key in that menu; Backspace takes it away again. Long lists scroll.
- **In scripts**: `game.settings["volume"] = 0.5`, `game.settings["difficulty"]`, and `on_setting` when something has changed. `Game::setting` and `Game::setSetting` in C++.
- **Kept for each player** in `%LOCALAPPDATA%\<name>\settings.json`, apart from saved games. Only what differs from the project is in it. While you test in the editor, your changes go to
  `%LOCALAPPDATA%\Oryn Editor\player settings`; *Forget what I have set* deletes them.
- **In the editor**, window, resolution, vertical sync and frame rate are remembered, but only change something in `OrynPlayer` and finished games.
- **Quality**: *Low*, *Medium*, *High* and *Very high* decide about anti-aliasing, resolution, shadows, ambient occlusion, reflections, soft shadows, light in fog and the size of textures. A project can leave some of them out.
  *Automatic*, which everyone starts with, goes by the memory of the graphics card. *Resolution scale* draws the scene smaller and enlarges it, with sharp menus.
- **Steady picture**, on at first: each picture is shifted by a fraction of a pixel and mixed with those before it (`shaders/steady.comp`). Edges are smooth and thin things don't shimmer, and a scene that is
  drawn smaller has nearly the detail of the full size; *Low* and *Medium* count on that. What moves is followed, animated characters included; what was just uncovered starts anew. In the editor: *View > Steady Picture*.
- **AMD FSR 2** as another way to make a small, steady picture large, chosen by players with *Upscaling* (`upscaling`), in the editor under *View > Resolution*, by agents with `set_quality`. Compared with finely drawn pictures while the
  camera moves, it is about as close as the engine's own way at two thirds of the resolution, and visibly sharper at half of it or less; it takes 0.5 ms more in Full HD (RTX 3070 Ti Laptop). So the engine's own way stays the
  standard. Its shaders are compiled with the engine, only in the variants that are used.
- **Ambient occlusion** comes from Intel's XeGTAO (`shaders/gtao.hlsl`): for every fourth pixel, or for each at *Very high*. In Full HD at *High*, it takes about 0.35 ms longer than what the engine had before, but darkens places where things touch much more
  like real light does. It keeps its own average over the last pictures, which follows the camera, so that dark places are even and don't flicker. Cameras without perspective still use `shaders/ao.comp`.
- **HDR** is a switch of the project (*View > Project*), off at first. It is only used where Windows shows HDR on that screen, and players can turn it off and set the brightness.
  The editor and its screenshots always show the usual picture.
- **The volumes** of the player multiply those of the scene, so `game.set_volume` can fade music without touching what the player wants.

## Languages

*View > Languages* makes a table of the texts in a game, with a column for each language: a `.csv` file, so spreadsheets and translators can work on it, too. *Find texts* collects what menus and scripts say. A game
starts in the language of the player's Windows if the table has it, and the settings menu has a *Language* once players may choose. Menus look up whole texts by themselves; scripts write `game.translate("Points: {}").format(points)`.
What isn't translated stays as it is. Chinese, Japanese, Korean, Thai and others come from the fonts of Windows. Scripts that are written from right to left, and those whose letters join, are not supported.

## Playing together

*View > Project > Multiplayer* turns it on for a project and decides how: **peer-to-peer** (players connect directly, and one of them hosts), **dedicated servers** (nobody plays there), or both.
Off, which is how projects start, the game opens no connection. The documentation has a [guide](https://oryn-docs.github.io/guides/multiplayer/) and a [tutorial for two players](https://oryn-docs.github.io/tutorial/7-two-players/).

- **In scripts**, `game.network.host("Ada")` and `game.network.join("192.168.1.20", "Ben")` connect; `on_connected`, `on_disconnected`, `on_player_join` and `on_player_leave` tell what happens,
  and `game.network.players` who is there. The connection stays when the scene changes.
- **Shared objects** have a *Network* component (*Add component > Network*, `network={}` in scripts). The server decides about them, and everybody sees the same: where they move, their animations, changes of
  their components, sounds and bursts of particles that scripts on the server start, and that these create or destroy them, all with what is beneath them. Whoever joins later gets everything as it is now. Players see it 0.1 s late but smooth, and bump into it with what is only theirs.
- **Characters of players**: a script on the server gives a shared object to a player with `hero.network.owner = event.player`. Its *Player* component then follows the keys of that player at once, in the same steps
  of 1/60 s as on the server, whose answer corrects it if something was different there. The camera beneath it is theirs. When they leave, it is removed, or stays if the component says so.
  Vehicles and other bodies of a player are not predicted; they follow the server.
- **Keys of each player** are in `self.entity.input`, for scripts that run on the server.
- **Functions elsewhere**: `@on_server`, `@on_everybody` and `@on_owner` above a function of a script say where it runs. The server only does what the owner may call, or everybody with `@on_server(anybody=True)`.
- **Scripts of shared objects** only run on the server, or everywhere with `everywhere = True` in the class. `shared = ("health",)` makes attributes the same for everybody.
- **The scene** is that of the server: `game.load_scene()` there takes everybody along.
- **Messages**: `game.network.send("take", 5)` calls `on_message` elsewhere. Players tell the server, and the server tells everybody or one of them. With `fast=True` they may get lost, which suits positions.
  What arrives is checked for its form and size, but whether it is allowed is up to the script on the server. `game.network.open = False` lets nobody else in, such as during a round.
- **A dedicated server** is made with *Build server* below *Build* in *View > Project*, if the project uses dedicated servers: `build/<name> Server`, whose program needs no window, sound or graphics card,
  and leaves out the textures and skies of scenes. `--port 7778` chooses another port, and `--local` only lets this computer join. While you work, `OrynPlayer "My Game.oryn" --server` does the same without a build.
- **To try it**, *View > Multiplayer* adds players in windows of their own, and makes the connection slower or lossy on purpose. Agents add players that they control and see through; game tests do, too.
  `OrynPlayer "My Game.oryn" --join 127.0.0.1 --name Ben` joins from a terminal, with `--delay 50 --loss 2` over a worse connection.
- Up to 16 players with the same *Version* of the game. Connections are encrypted, but nothing proves who the server is. To be reached over the internet, the router of the server has to let the port (UDP) through.

## Building blocks for games

**Menus and displays** are drawn by the engine itself, in the editor as well as in a finished game. *UI* in the Hierarchy adds panels, texts, pictures, buttons, sliders,
toggles, bars and text fields. One within another in the hierarchy also lies within it on the screen; a panel puts its contents in a column, a row, or anywhere.

- **Sizes** are in units of which the screen is always 1080 high, so a menu looks the same on every screen. The nine squares under *Place* choose the edge or corner that it keeps to.
- **In the editor** they can be selected and dragged in the viewport; *View > Game UI* hides them.
- **Lists that scroll**: a panel with *Scroll* and a size of its own, by mouse wheel, by dragging its bar, or by going through it with keys or a gamepad.
- **Fonts**: drop a `.ttf` or `.otf` file into the assets and choose it under *Font*. Letters that it doesn't have come from the usual one.
- **Clicks** call `on_click` in a script on the button or on anything above it, sliders and toggles `on_change`, and so do text fields while the player writes; Enter then calls `on_click`. The mouse, the keyboard (arrows and Enter) and a gamepad all work.
  While something can be clicked, the pointer is free and doesn't turn the view. `entity.ui.visible = False` closes a menu, `game.time_scale = 0` pauses the game.

**Particles**: *Particles* in the Hierarchy adds fire (with a light), smoke or sparks. The effect only sets the values below it, so rain, snow, dust or an explosion are
a matter of changing them. `entity.burst(50)` sends some out at once, also right before the entity is destroyed. Smoke is lit by the lights of the scene,
and fades out where it touches the ground. *When they hit* lets them bounce (as sparks do), stay (snow) or disappear (rain) at floors, walls, landscapes and characters. The graphics card finds
them in the depth of the last picture, so it costs next to nothing, but only what is in the picture is hit. Up to 4,096 particles of smoke are drawn in the right order, for each view.

**Finding the way**: a *Navigator* walks to where a script sends it with `entity.go_to(place)`, or follows another object. It climbs stairs, avoids others, and calls `on_arrive`.
Walkable is what the size of a character under *Environment > Walkable Ground* allows, on the floor and on static bodies; *View > Walkable Ground* shows it in blue.
Only the parts in which something static has changed are worked out again, the nearest to the walkers first and only some in each frame: 1,000 new obstacles at once cost at most 5 ms per frame instead of 97 in one. `game.find_path` and `game.random_walkable` ask for ways and places.

**Saved games** hold everything about a running game: objects, movement, animations, sounds, cameras, timers and the attributes of scripts. `game.save_game("Slot 1")`,
`game.load_game` and `game.saved_games` are for scripts; *View > Saved Games* does the same by hand, which also helps to try out one place of a level again and again. Finished games keep them in
`%LOCALAPPDATA%\<name>\saves`. They can only run scripts that belong to the game. `engine_tests benchSaves`: 5,000 bodies are saved in about 0.06 s and loaded in 0.17 s.

**Joints** connect a body with another one or with the world: *Hinge* (doors, wheels), *Slider* (drawers, lifts), *Ball* (chains), *Spring* and *Fixed*, with limits, motors, friction
and a force at which they break. A door opens when a script changes `entity.joint.goal`.

**Collision layers**: *View > Collision Layers* has a table of which layers touch each other. Every *Physics* component is in one of them; ray casts can be limited to some.

## Levels, prefabs and tests

**Building blocks** (`"mesh": {"block": {"kind": "stairs", "size": [2, 2, 3.5], "steps": 8}}`; also `ramp`, `arch`, `wall` with `openings`, and `outline`) are made from their numbers
(`Runtime/render/Blocks.*`). The same numbers share one mesh, and bodies collide exactly as they look.

**Prefabs** are `.prefab` files in the asset folder. *Make prefab* in the hierarchy makes one, and dragging it from the Assets panel places a copy. In the Inspector, *Apply* writes the changes of a copy
into the file, and all others follow, also those in scenes that are opened later. What was changed about a copy itself stays; its name, place and rotation are always its own.
The Assets panel shows a picture of each prefab. Copies are complete in scene files, so a lost prefab breaks nothing. `game.place("../prefabs/Guard.prefab", (4, 0, -8))` places one in a script.

**Materials** can be `.material` files in the asset folder (`Runtime/scene/Materials.*`), which any number of objects use: *File > Save as a new material* in the Inspector makes one. Whoever changes one of the objects changes the
file, and with it all others in all scenes, at once; undo goes back there, too. Scene files only have its name (`"material": {"file": "../assets/materials/brick.material"}`) and values that a script has changed, which stay with that
one object: `entity.material.file = "../materials/lamp.material"`.

**Check Scene** looks for missing files, bodies inside of each other, things that float or lie below the floor, goals that cannot be reached, covered buttons, a scene without light, and scripts with errors.

**Tests** are `.test` files in the folder `tests/` of a project: a scene, steps (hold keys, walk, wait, click, type) and what has to be so then. The window under *View > Game Tests* edits and runs them.
They need no window, sound or graphics card, take exact steps of 1/60 s, and are much faster than the game. A step can also take a *Picture* of what the player sees
(`{"picture": "fight"}`), into the folder `build/test pictures` or wherever `--pictures` says; these tests do need a graphics card, and pass without their pictures otherwise. The format is at the top of `Runtime/check/GameTest.h`.

**From a terminal**, for scripts and automatic builds:

```powershell
VulkanEngine.exe --test "My Game.oryn"               # all tests, or name some: tests/Door.test; also: --pictures folder
VulkanEngine.exe --build "My Game.oryn"              # also: --server, --output folder
VulkanEngine.exe --measure "My Game.oryn" --output before.json   # how fast its scenes are; later: --compare before.json
VulkanEngine.exe "My Game.oryn" --mcp 8766 --hidden  # for agents alone, without a window; needs a graphics card
```

The exit code is 0 if everything went well, 1 if a test or the build failed or something is slower than before, and 2 if something is wrong with the call. `--test` runs the scripts of the project without asking, unless `--only-trusted` is there.

## Scripts

Games are written in Python. A script is a `.py` file with one class; objects run it by their *Scripts* component.

```python
from oryn import Entity, Script

class Spinner(Script):
    """Turns, and vanishes when it is touched."""
    speed = 90.0                  # degrees per second
    target: Entity | None = None  # chosen in the Inspector

    def update(self, dt):
        self.entity.rotate((0, 1, 0), self.speed * dt)

    def on_collision(self, event):
        print("touched by", event.other_name)
        self.entity.destroy()
```

- **Make one** with *Add component > Scripts > New script...*. It opens in the program that you edit such files with. The file `oryn.pyi` that is
  put beside it describes [everything that scripts can use](Runtime/script/oryn.pyi), for completion and checks in code editors.
- **Values** at the top of the class that are numbers, texts, true/false, `Vec3` or entities can be set for each object in the Inspector. The comment
  behind one is its tooltip. Lists of these (`way: list[Entity] = []`) and choices (`mode: Literal["easy", "hard"] = "easy"`) work, too. Names that start with `_` or are all capitals are left out. The editor reads them without running the file.
- **Functions** that are called if they exist: `start`, `update`, `fixed_update` (before each step of the physics), `on_collision`, `on_collision_end`, `on_trigger_enter`, `on_trigger_exit`,
  `on_animation`, `on_sound_end`, `on_arrive`, `on_click`, `on_change`, `on_setting`, `on_joint_break`, `on_load`, `on_destroy`.
- **Things that take a while**: a function with `yield` in it waits without stopping the game: `yield 1.5`, `yield self.entity.move_to(place, 2)`.
  `entity.change("light.intensity", 0, seconds=2)` changes any number, vector or colour bit by bit.
- **Looking around**: `game.raycast`, `game.sweep` (a ball or box that moves along), `game.overlap` (all bodies in a ball or box) and `game.tagged("enemy", near=..., radius=...)`.
- **To find errors**, `game.draw_line`, `draw_sphere`, `draw_box` and `draw_text` draw into the world, in the editor only (*View > Drawings of Scripts*).
- **Changes** take effect when the file is saved, also while playing: running scripts get the new functions and keep their values.
- **Errors** stop only the script that made them. They are shown with file and line in the status bar, in the Inspector and in *View > Game Events*,
  where `print` writes to as well. A script that keeps the game waiting for 3 seconds is stopped, unless it is stuck inside of a library, such as in `time.sleep`.
- **Safety**: scripts can do anything that you can. Those in the engine's own `assets/` and in projects that you have made with *New Project* run at once. For any other project or folder, the editor asks when you
  press Play, and remembers it for everything beneath that folder. `OrynPlayer` does not ask.
- **Agents** can use scripts that are there. To let them write some, choose *Can edit and write scripts* in the ribbon; they can only do so in an
  asset folder that you have allowed.
- **Speed**: 1,000 scripts take about 0.1 ms per frame if they do nothing, and 0.7 to 1.2 ms if each turns, moves or changes a light
  (`engine_tests benchScripts`).
- Python's standard library is there, but no packages from elsewhere. Scripts can import other files from their own folder.

### Scripts as graphs

Tick *As a graph* when you make a script, or open *View > Graph*. Green nodes say when something happens, white lines lead to what is done, and coloured lines carry values.
The [guide](https://oryn-docs.github.io/scripting/graphs/) goes through an example and lists all nodes.

- **Drawing**: right-click for a new node, or drag from a dot to an empty place and choose from what fits there. Everything is saved at once; the window has an undo of its own.
- **It becomes Python** when it is loaded (`Runtime/script/Graph.*`), so it is as fast as a script and works wherever scripts do. *Show as Python* shows it, to learn from or to go on with by hand.
- **Mistakes** are shown with the node, such as `gem.graph, node 6 (Set text): ...`.
- **Seeing it run**: while the game plays, the window outlines what is being done, counts how often, and shows the last values. Select an object to see its own. Only the graph that
  is looked at is followed; the others, and finished games, run the same code as always. Agents get the same with `graph` in `step_simulation`.
- **Files** are JSON (`.graph`) with one line for each node and line. When assets are renamed or moved, graphs that use them are corrected.
- **Agents** see all nodes with `get_graph_nodes` and write graphs with `write_script`, under the same permission as Python, because graphs can contain it.

`assets/scripts` has a gem to collect and a sliding door, both used in `scenes\character.scene`.

## Game code in C++

What needs the most speed can be written in C++ against [`Runtime/game/Game.h`](Runtime/game/Game.h), which scripts are based on, too. It has an example at the top. Put your `.cpp` files into a folder `game/`
beside `Runtime/`: they become part of the editor's play mode and of `OrynPlayer`. The API offers entities, components, input actions, timers,
events, forces, ray casts, sounds and cameras, and shows nothing of Vulkan, EnTT or Jolt.

- **Libraries**: `runtime` (scene, physics, input, game API) needs no window or GPU; `graphics` (window, renderer) shows it. The editor, the player
  and the tests all use the same `Runtime` class.
- **Order in a frame**: input, timers, `onUpdate`, scripts, physics (with `onStep` before each of its steps), events, cameras, sound.
- **Changes during the game** are gone when it stops, as in the editor's play mode in general.
- **Agents** hold down actions with `step_simulation`, act on the running game with `change_game`, and look with `raycast` and `get_events`.

## Players

Players are not pushed around as rigid bodies. A controller (`Runtime/physics/Character.*`, on top of Jolt's `CharacterVirtual`) looks at what is in
their way and moves them, 60 times per second. All of it can be set in the Inspector, by agents and with `Entity::set`, and takes effect at once.

- **Ground**: walks up steps of up to *Steps* and slopes of up to *Slopes*, and slides down steeper ones. It stays on the ground when going down, and
  what is shown glides over the steps.
- **Speeds**: normal, sprinting, walking and crouching. A stick that is not pushed all the way is slower, too. *Acceleration* applies to starting,
  stopping and turning; a part of it is left in the air.
- **Jumping**: also if the key is pressed a moment too early, before landing, or too late, after walking over an edge.
- **Crouching** makes the body lower. It stays down for as long as there is no room to stand up. First- and third-person cameras go down with it;
  shapes without a skeleton look the same as before.
- **Other bodies**: pushes dynamic ones with a limited force, goes along with what it stands on, and is stopped by other players. It collides as an
  upright capsule if it has a skeleton, otherwise as its shape. Bodies beneath it, such as a sword, can be hit, but do not hold it up.
- **Animations** can depend on `grounded` and `crouching`.
- **Scenes with an input mapping of their own** from before these actions existed get them with *Add Sprint, Crouch, Walk* in *View > Input Mapping*.

## Cameras and cutscenes

In first and third person, *Sensitivity* and *Invert* set how the mouse and the stick turn the view. Third-person cameras come closer while
something that doesn't move is in between (*Avoid walls*), and hide the player when they get too close. With a *Focus*, they turn by themselves to keep it in
sight, such as an enemy that is locked on; a script sets `camera.focus`. `game.turn_view(direction)` turns the player's view once, as the mouse would. So does the view without a camera, which stays
in front of walls as well. This only works with objects that have a *Physics* component.

While playing, the camera that *started last* is used. Each has a start time, how long it lasts (0 = until another one starts), and
the time to glide to it from the previous camera (0 = cut). When one has run out, the camera before it returns. For example:

| Camera | View | Starts at | Lasts | Glide |
|---|---|---|---|---|
| Eyes | First person | 0 | 0 | 1 |
| Shot 1 | Fixed | 0 | 3 | 0 |
| Shot 2 | Fixed | 3 | 4 | 2 |

This opens on *Shot 1*, moves over to *Shot 2*, and glides into the eyes of the player after 7 seconds. The list at the top of the
viewport switches cameras by hand while playing. The player can already move during a cutscene. The logic is in `Runtime/scene/CameraDirector.*`.

### Cameras that draw into a picture

A camera with a name under *Picture* no longer shows the game, but draws what it sees into a picture. `camera:NAME` goes wherever the path of an image does: choose it in the
list of a texture, for the material of a screen or for a picture in a menu.

- **Only what is needed**: nothing is drawn while nobody uses the picture, or while all objects with it are out of view. *Drawn* limits how often, and *Size* how many pixels.
- **A little simpler**: without ambient occlusion, with fewer and smaller shadow maps, and without lines and menus. Grass grows around the camera of the game, so a picture of a faraway place has none.
- **At most eight** at once. A picture within itself shows the one of the last frame.
- **Like a file**: scenes, prefabs and materials store `camera:NAME`. *Check Scene* finds pictures that no camera draws, and two cameras with the same name.
- **Without perspective** (*Height* = metres from top to bottom; `orthographic` in files) works for each camera, whether it has a picture or not.

What belongs to one view (pictures before the last pass, shadow maps, lists of what is visible) is in `Renderer::View`; the window and each camera with a picture have their own.

### Mirrors, glass and water

All of it is part of a material, so it can be in a material file, and scripts and agents can change it.

- **Mirror** is for flat things. The scene is drawn once more for each plane, from behind it, and only the largest and shiniest planes in view get that: 1 to 4, by the picture
  quality (`Quality::mirrorCount`). The others reflect the sky, as everything else does. Things in the same plane share one picture. Roughness blurs it, and from about 0.8 none is seen.
- **Opacity**, **Refraction** and **Clarity** make a surface clear. It is drawn after everything else and looks up what is behind it in a copy of the picture, bent by its index of
  refraction. The copy is renewed for the first clear thing and the nearest ones, at most four times, so that one sees glass through glass.
- **Waves** only tilt the light: the surface stays flat, and nothing swims by itself.

**Reflections** under *Environment* are for everything else that is smooth (roughness below 0.6), of any shape: the reflected light is followed through the depth of the picture, and
shows what the last picture had there. That costs little, but only knows what is in the picture: what is outside, hidden, or turned away reflects the sky. New scenes have it on.

Limits: a mirror within a mirror, or on the screen of a camera, reflects the sky. Clear things cast no shadow. What is outside of the window cannot be seen through glass. The materials of
imported models cannot be clear yet: choose *Custom* for them.

## Plugins and AI agents

The engine is meant to be used by people and AI agents alike. The **plugin ribbon** below the menu bar holds optional
parts of the editor, each with a switch (*Plugins > Show Ribbon* hides it).

**AI Agent** is an [MCP](https://modelcontextprotocol.io) server built into the editor. It is off until you turn it on.
Agents then work in the same live scene as you: every change they make is visible at once and is one undo step.

1. Turn on *AI Agent* in the ribbon, or start the engine with `VulkanEngine.exe --mcp [port]` (for that run only).
2. Claude Code finds the server through this folder's `.mcp.json`. Elsewhere, run
   `claude mcp add --transport http vulkan-engine http://127.0.0.1:8765/mcp` (*Connect...* has a copy button).

Outlines show for a few seconds what an agent has just changed. *Undo its last steps* in the ribbon takes back all that agents did since your last own change, and *Allow scripts...* lets the scripts of
a project run before anything is played. What you lock, agents cannot change.

| Tools | |
|---|---|
| `add_model_parts` | Adds a glTF file as one entity for each of its parts, placed as in the file |
| `move_asset` | Renames or moves an asset or a folder, or renames a scene, and corrects everything that refers to it |
| `get_scene`, `screenshot`, `list_assets`, `preview_asset`, `get_performance` | Look at the scene, the assets and the speed. `get_scene` returns 500 entities at a time. These are available in *Read-only* mode, like `check_scene`. `screenshot` can look from any place without moving your view, also while the window is minimized, and draw in names, boxes, collision shapes, walkable ground and lights |
| `check_scene` | Finds mistakes in the scene |
| `get_script_api`, `get_graph_nodes`, `read_script`, `write_script` | Game code in Python or as graphs. Writing needs the permission *Can edit and write scripts* |
| `create_entities`, `update_entities`, `delete_entities`, `set_environment` | Edit, in all-or-nothing batches. Things can be put on or beside others without calculating |
| `terrain` | Shape and paint the ground with brushes, along paths or by rule, and ask how high it is |
| `duplicate_entities`, `prefab` | Copies in rows, grids or at places; making, placing and changing prefabs |
| `material` | Make and change material files that many entities share, and see who uses them |
| `game_tests` | Write and run tests of the game |
| `set_camera`, `view_camera`, `select_entity` | Show something to the user; look through a camera of the scene or switch to it |
| `control_play`, `step_simulation` | Play in real time, or test by advancing an exact time, and see what a graph did in it |
| `find_path`, `get_ui`, `saved_games` | Ways on the walkable ground; where menus and buttons are on the screen, which `change_game` can click; saving and loading the running game |
| `set_quality` | How finely the editor draws, to compare the levels |
| `multiplayer` | Host the running game, join another one, and see who is there; add players, control them and look at their copy of the game, also with a bad connection |
| `set_asset_folder` | Choose where to look for assets |
| `get_project`, `create_project`, `open_project`, `set_project`, `build_game` | Projects, and making finished games. These only go into the folder of the project |
| `add_settings_menu`, `player_settings` | A menu for what players can change (which `set_project` decides), and what the player has set |
| `texts` | What the texts of the game are called in other languages: finding them, translating them, and what is missing |
| `copy_entities`, `paste_entities` | Copies entities into another scene or project |
| `undo_list` | What each edit has done, and who made it; `undo` goes to any of them |
| `undo`, `redo`, `new_scene`, `open_scene`, `save_scene`, `recover_scene` | History and files |

The server accepts connections only from this computer and refuses requests made by web pages. It has no password, so any
program you run can use it while it is on. Agents cannot discard unsaved changes or replace another file without saying so
explicitly. **When adding an engine feature, add it to `Plugins/agent/AgentTools.cpp` too.**

To add a plugin, derive from `Plugin` (`Plugins/plugins/Plugin.h`) and register it in `PluginManager`'s constructor.

## Tests

Headless tests cover the job system, levels of detail, memory leaks (counted in Debug builds), undo, entities and components, cameras, picture quality and skies, model and texture import, compressed files, the asset folder and its cache, scene files, physics, joints, navigation, particles, building blocks, prefabs, tests of games, menus, game settings, saved games, sound, scripts, projects and finished games, the agent tools and the MCP server:

```powershell
cmake --build build --config Debug --target engine_tests
ctest --test-dir build -C Debug -j4
```

Every push to GitHub is built and tested there, in Release and Debug (`.github/workflows/build.yml`).

**Speed**: five fixed scenes in `tests/speed` show whether a change has made something slower: many objects, falling bodies, lights with mirror, glass and fog, a crowd with fires, and a landscape. Measure before and
after, in a Release build and with nothing else running; it takes about a minute:

```powershell
build\Release\VulkanEngine.exe --measure tests/speed/Speed.oryn --output before.json
build\Release\VulkanEngine.exe --measure tests/speed/Speed.oryn --compare before.json
```

Each scene is played several times in exact steps at 1920 x 1080 without being seen, and the best run counts, as other programs only ever make it slower. What is more than 15 to 20 % slower is measured again before it
is reported. Results are only compared with those of the same computer, driver and quality. `tools/make_speed_scenes.mjs` makes the scenes.

To see on a time line what each thread does, configure with `-DORYN_TRACY=ON`, and connect the [Tracy](https://github.com/wolfpld/tracy) profiler 0.15.1 to the
running editor or game. The marks are `PROFILE("Name")` from `Runtime/core/Profile.h`. Without the option, nothing is left of them.

## Layout

`Runtime/` is what a finished game consists of, `Editor/` what is needed to make one, and `Plugins/` the optional parts of the editor.

| Path | Purpose |
|---|---|
| `Runtime/network/Session.*`, `Packet.h` | Connections between players; reading messages that may be damaged |
| `Runtime/check/` | Checking a scene for mistakes, and tests of games |
| `Runtime/render/Blocks.*`, `Runtime/scene/Prefabs.*`, `Runtime/scene/Materials.*` | Stairs, walls and other building blocks; prefabs; materials as files |
| `Runtime/scene/Decals.*` | Where decals are put and what they cover. They are drawn by `cover()` in `shaders/mesh.frag`, with the lists that `lights.comp` makes for each part of the view |
| `Runtime/physics/Placement.*` | Where things are in the world, and putting them on or beside each other |
| `Editor/CommandLine.*`, `Editor/measure/` | Building, testing and measuring the speed from a terminal |
| `Editor/editor/Explain.*`, `EditorTests.cpp` | What is drawn into pictures to explain them; the window for tests |
| `Runtime/project/Moves.*` | Moving files with everything that refers to them |
| `Runtime/project/Project.*` | Project folders and their settings |
| `Runtime/player/main.cpp` | `OrynPlayer`, which finished games are a copy of |
| `Runtime/assets/Prepared.*` | Models and textures as they are in finished games |
| `Editor/build/` | Preparing assets, and putting finished games together |
| `Editor/editor/EditorProject.cpp` | Project menu and window, recent files, *Build Game* |
| `Runtime/core/Window.*` | GLFW window, resize/minimize handling |
| `Runtime/core/Jobs.*` | One thread per core for work that can be split up |
| `Runtime/render/VulkanContext.*` | Instance, validation, surface, GPU selection, device/queue |
| `Runtime/render/GpuMemory.cpp` | Buffers and images in GPU memory, leak report |
| `Runtime/render/GpuScene.*` | All meshes and textures on the GPU, following the libraries below |
| `Runtime/render/Swapchain.*` | Swapchain, normal or HDR, recreation on resize |
| `Runtime/render/PostProcess.*` | Pictures that a scene is drawn into, ambient occlusion, glow, and the last pass to the screen |
| `Runtime/render/Quality.*` | What the levels of quality mean, and which one suits a graphics card |
| `Runtime/render/DaySky.*`, `shaders/daysky.glsl` | The sky by the time of day: where the sun is, and the light of everything |
| `Runtime/render/SkyLibrary.*`, `SkyMap.*` | Pictures of the sky: loading and their light; the GPU side |
| `Runtime/render/DxgiPresenter.*` | HDR through Direct3D, for laptops in which another graphics chip drives the screen |
| `Runtime/core/HdrScreen.*` | Whether the screen of a window shows HDR, and how bright |
| `Runtime/render/Mesh.*` | Procedural primitives and grid |
| `Runtime/assets/` | glTF / OBJ / image import, decompression, levels of detail, previews and their cache, `AssetDatabase` (watches the asset folder) |
| `Runtime/render/MeshLibrary.*`, `TextureLibrary.*` | Models and textures in use, loaded once each, freed when no longer needed |
| `Runtime/render/GpuTextures.*` | Texture upload, mipmaps |
| `Runtime/render/Renderer.*` | Pipelines, instances, lights and shadow maps of each frame, indirect draws, UI, statistics |
| `Runtime/scene/Components.*` | The components, and `EntityData`, an entity as a plain value |
| `Runtime/scene/Scene.*`, `Camera.*` | Registry, entity order, environment, camera of the editor, picking rays |
| `Runtime/scene/CameraDirector.*` | Which camera shows the game, and how it moves |
| `Runtime/scene/SceneIO.*`, `Snapshot.*`, `History.h` | Scene files (and their JSON, shared with the agent tools), undo/redo |
| `Runtime/audio/` | Sounds in use, the mixer, the sound card, and `GameAudio`, which plays the sounds of a game |
| `Runtime/script/` | Python: starting it, the module `oryn`, running the scripts of a game; `Graph.*` turns graphs into Python |
| `Editor/editor/GraphWindow.*`, `Canvas.*` | The window for graphs; the plane with nodes and lines that it shares with the animation editor |
| `Runtime/physics/PhysicsWorld.*` | Rigid-body simulation used by play mode (Jolt) |
| `Runtime/physics/Shapes.*`, `BodyOutlines.*` | The collision shape of each body, and the lines that show it |
| `Runtime/navigation/` | Walkable ground and paths (Recast/Detour), and those who walk on it |
| `Runtime/particles/`, `shaders/particles.*` | How many particles are born and when; moving and drawing them on the GPU |
| `Runtime/ui/`, `shaders/ui.*` | Menus and displays of games: layout, input, text, the settings menu |
| `Runtime/game/Texts.*`, `Runtime/project/GameTexts.*`, `Editor/editor/EditorTexts.cpp` | The table of texts in several languages, finding what belongs into it, and its window |
| `Runtime/assets/FontFile.*` | Font files: shapes of letters, and their distances |
| `Runtime/runtime/LoadingScreen.*` | Reading the next scene in the background, and what is seen meanwhile |
| `Editor/build/ProgramDetails.*` | Icon, version and author of a finished program |
| `Runtime/game/GameSettings.*`, `Runtime/core/Display.*` | What players can set, and where it is kept; doing what it says with the window and the frame rate |
| `Runtime/runtime/` | `Runtime`, which brings everything in a running game together, and saved games |
| `Editor/editor/EditorBlocks.cpp` | Inspector and windows for joints, layers, navigation, particles, menus and saved games |
| `Editor/editor/Editor.*` | ImGui panels, picking, shortcuts |
| `Editor/editor/EditorSelection.cpp`, `Runtime/scene/Editing.*` | Several objects at once: gizmo, box, clipboard, lining up, search, undo list |
| `Editor/editor/EditorSession.cpp` | Scene file handling, play mode |
| `Editor/editor/EditorAssets.cpp`, `ThumbnailAtlas.*` | Assets panel, drag and drop, texture slots |
| `Editor/editor/EditorSound.cpp` | Sound component, listening to files, Sound Mixer |
| `Editor/editor/EditorScripts.cpp` | Scripts component, making and reloading scripts, asking which may run |
| `Editor/editor/Recovery.*`, `EditorLog.*` | Unsaved changes and errors, for the case of a crash |
| `Editor/editor/Theme.*` | Editor palette, fonts, DPI scaling, vector icons, custom widgets |
| `Plugins/plugins/` | Plugin interface, ribbon, the AI Agent plugin |
| `Plugins/agent/` | MCP server, agent tools, and `EngineHost`, the interface between plugins and the editor |
| `Runtime/render/Gtao.*`, `Upscaler.*` | Ambient occlusion by XeGTAO and enlarging by FSR 2 |
| `shaders/steady.comp`, `motion.*` | Mixes each picture with those before it; where things that move were in the last one |
| `shaders/cull.comp`, `lights.comp` | Which objects are visible, which lights reach which cell |
| `shaders/mesh.vert/.frag` | Lit / rainbow-gradient / unlit shading, normal maps |
