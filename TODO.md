# To do

In the order in which it should be done. Every feature has to work for a person in the editor **and** for an agent over MCP,
and be saved in scenes, covered by undo and tested.

| | Topic | Why at this place |
|---|---|---|
| 1 | [Game runtime and gameplay API](#1-game-runtime-and-gameplay-api) | All that follows builds on it, and moving it gets harder with every new system |
| 2 | [Animation](#2-animation) | The largest gap in what can be shown |
| 3 | [Audio](#3-audio) | Small and independent; can be moved forward at any time |
| 4 | [Character controller](#4-character-controller) | Needs input mapping (1); looks right only with animation (2) |
| 5 | [Python scripting](#5-python-scripting) | Exposes the API of 1, which by then has been proven by 2 to 4 |
| 6 | [Projects and standalone builds](#6-projects-and-standalone-builds) | Needs the separate runtime (1), and to know what scripts have to be shipped (5) |
| 7 | [Building blocks for games](#7-building-blocks-for-games) | What most games need next; menus before the first game is released |
| 8 | [Picture quality](#8-picture-quality) | Improves every game, but blocks none |
| 9 | [Larger worlds](#9-larger-worlds) | Performance is good for now; do parts of it earlier if a real scene needs them |
| 10 | [Visual tools](#10-visual-tools) | Editors for systems that have to exist first |
| – | [Alongside the rest](#alongside-the-rest) | Small steps that save work or protect it; the first ones are best done soon |

Done: entity hierarchy with local and world transforms.

## 1. Game runtime and gameplay API

Today the game loop is part of the `Editor` class (`EditorSession.cpp`), and game input is read through ImGui.

- [ ] **Runtime without the editor**: a library that loads a scene and runs physics, cameras and players. The editor's play mode uses it.
- [ ] **Input mapping**: named actions and axes ("Jump", "Move") for keyboard, mouse and gamepad, which can be changed and saved.
      Agents trigger actions by name in `step_simulation`.
- [ ] **Gameplay API** in C++: scene, entities, components, physics (forces, ray casts), input, time; later animation and audio.
      It shows nothing of Vulkan, EnTT or Jolt.
- [ ] **Events**: collisions, triggers, timers, and entities created or removed while playing. Physics cannot add or remove bodies during a game yet.

## 2. Animation

The glTF importer turns a file into one mesh in its default pose, so skeletons are read but not kept.

High:
- [ ] **glTF skeletal animation**: import skeletons, skin weights and clips; skin on the GPU (compute), so that culling, shadows and
      levels of detail keep working. Includes models with animated but unskinned parts.
- [ ] **Playback**: an animation component with clip, speed, loop and time; preview in the editor without playing.
- [ ] **Blending**: cross-fades, and layers for parts of the body.
- [ ] **State machines**: states, transitions and parameters, as data that agents can write.

Medium:
- [ ] **Attaching entities to bones**, such as a sword to a hand.
- [ ] **Animation events**, for example for footsteps; uses the events of 1.
- [ ] **Blend spaces** (1D and 2D).
- [ ] **Morph targets**.
- [ ] **Inverse kinematics**: feet on the ground, looking at something.

## 3. Audio

[miniaudio](https://miniaud.io) is the first candidate: to be checked for its 3D sound, mixing, file formats and licence.

- [ ] **Sound effects and music**: short sounds in memory, music streamed from disk. Audio files in the Assets panel.
- [ ] **Audio source** component: sound, volume, pitch, loop, start with the game.
- [ ] **Audio listener** component; without one, the active camera listens.
- [ ] **3D sound**: position and attenuation with distance, following the entity's world transform.
- [ ] **Mixer**: groups such as music, effects and speech, with volumes.
- [ ] Agents cannot hear: a tool should report what is playing, and how loud.

## 4. Character controller

The `PlayerController` is driven from within `PhysicsWorld` and pushed around as a rigid body.

- [ ] **Separate controller** on top of the physics, with its own collision (Jolt's `CharacterVirtual` is a candidate).
- [ ] **Ground detection, slopes and stairs**.
- [ ] **Movement settings**: acceleration, air control, sprinting, crouching.
- [ ] **Jump buffering**, and jumping shortly after leaving an edge.
- [ ] **Camera controls**: sensitivity, inversion, and third-person cameras that do not pass through walls.

## 5. Python scripting

- [ ] **Decide how to embed it**: binding library, size of what has to be shipped, and what it costs per frame with many scripts.
- [ ] **Script component** with start, update and event functions, and values that can be edited in the Inspector.
- [ ] **Bindings of the gameplay API only**, with type hints, so that people and agents get completion and checks.
- [ ] **Reloading** changed scripts; errors with file and line in the editor and for agents, without stopping the engine.
- [ ] **Safety**: a script can do anything its user can. Ask before running those of a project from someone else.

## 6. Projects and standalone builds

- [ ] **Project folder**: settings, start scene, input mapping, assets and plugins; the asset folder and recent files belong to it.
- [ ] **Code layout**: `Editor/`, `Runtime/` and `Plugins/` as separate parts; the first step is taken in 1.
- [ ] **Standalone executable**: the runtime with only the assets that are used, without editor and MCP server.
- [ ] **Prepared assets**: models and textures converted once at build time, for fast loading (see compressed textures in 9).

## 7. Building blocks for games

- [ ] **In-game UI**: text, images, buttons and layouts for menus and displays, independent of ImGui.
- [ ] **Particles**, simulated on the GPU: fire, smoke, sparks.
- [ ] **Navigation**: walkable areas and path finding, so that characters can find their way (Recast/Detour is a candidate).
- [ ] **Saved games**: the state of a running game, separate from the scene file.
- [ ] **Joints**: hinges, springs and sliders between bodies, for doors and vehicles.
- [ ] **Trigger zones and collision layers**: areas that only report what enters, and what collides with what.

## 8. Picture quality

- [ ] **Sky and environment maps**: light and reflections from an HDR picture; metals have little to reflect today.
- [ ] **Bloom** for bright and glowing things.
- [ ] **Ambient occlusion** in corners and where things touch.
- [ ] **Sun shadows in several ranges** (cascades): they only reach a limited area around the view's focus.
- [ ] **Temporal anti-aliasing or upscaling**, for shimmering surfaces and weaker graphics cards.
- [ ] **Decals**, such as dirt and signs on surfaces.

## 9. Larger worlds

- [ ] **Occlusion culling**: objects hidden behind others are still drawn. Matters most for indoor scenes and cities.
      Idea: test against a depth pyramid of the previous frame in `shaders/cull.comp`.
- [ ] **Compressed textures in GPU memory**: KTX2 textures are unpacked to RGBA when loaded.
- [ ] **Streaming**: large worlds cannot be loaded in pieces, and textures are always loaded at full size.
- [ ] **Transparent objects** are sorted on the CPU and drawn one by one (`Renderer::prepare`, `drawDirect`).
- [ ] **RAM in small scenes**: about 90 MB more than before the GPU-driven renderer (529 MB instead of 436 MB with 400 objects).
      The cause has not been measured. One candidate: the 32 shadow maps for lights (128 MB of GPU memory) are always
      allocated, and could be made when needed.
- [ ] **Slow motion when physics cannot keep up**: about 10,000 bodies in one pile take around 15 ms per step.

## 10. Visual tools

- [ ] **Animation editor**: state machines, blend spaces, events and a timeline.
- [ ] **Visual scripting**: a node graph on the same gameplay API as Python.

## Alongside the rest

Soon:
- [ ] **Automatic builds and tests** on GitHub for every push.
- [ ] **Autosave and recovery** after a crash, and a log file with what went wrong.
- [ ] **Licence**: without one, others may not use the code. Also list the licences of the libraries, which releases have to include.
- [ ] **Selecting several entities**, to move, change and delete them together.

Later:
- [ ] **Prefabs**: a branch of the hierarchy as a file that can be placed many times; changes to it reach all copies.
- [ ] **Copy and paste**, also between scenes, and searching the hierarchy.
- [ ] **Agent tools**: duplicate entities, ray casts and measurements ("what is below this?"), and a view from any position
      without moving the user's camera.
- [ ] **Performance tests** with fixed scenes, so that a change that makes the engine slower is noticed.
- [ ] **Example projects** and a guide to the first game.
- [ ] **Linux**: the window, file dialog and memory code are the parts to look at.

## Small things, at any time

- [ ] Keep the parts of a glTF file as child entities, as an option when importing.
- [ ] WebP textures.
- [ ] Gizmo handles can be drawn over the side panels near the edge of the viewport.
