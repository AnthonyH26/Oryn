# To do

In the order in which it should be done. Every feature has to work for a person in the editor **and** for an agent over MCP,
and be saved in scenes, covered by undo and tested.

| | Topic | Why at this place |
|---|---|---|
| 1 | [Game runtime and gameplay API](#1-game-runtime-and-gameplay-api) | Done, except for small things |
| 2 | [Animation](#2-animation) | Done, except for refinements |
| 3 | [Audio](#3-audio) | Done, except for refinements |
| 4 | [Character controller](#4-character-controller) | Done, except for refinements |
| 5 | [Python scripting](#5-python-scripting) | Done, except for refinements |
| 6 | [Projects and standalone builds](#6-projects-and-standalone-builds) | Done, except for refinements |
| 7 | [Building blocks for games](#7-building-blocks-for-games) | Done, except for refinements |
| 8 | [Picture quality](#8-picture-quality) | Improves every game, but blocks none |
| 9 | [Larger worlds](#9-larger-worlds) | Performance is good for now; do parts of it earlier if a real scene needs them |
| 10 | [Visual tools](#10-visual-tools) | Editors for systems that have to exist first |
| – | [Alongside the rest](#alongside-the-rest) | Small steps that save work or protect it; the first ones are best done soon |

Done: entity hierarchy with local and world transforms.

## 1. Game runtime and gameplay API

Done: runtime library and `OrynPlayer`, input mapping, gameplay API in C++ (`Runtime/game/Game.h`), events, triggers, timers, and bodies that come
and go during a game. Left over:

- [ ] **Try a real gamepad**: only tested with simulated values so far.

## 2. Animation

Done: skeletal animation and morph targets of glTF files, playback, blending, state machines, layers, events, blend spaces, inverse
kinematics with lowered hips, attaching entities to bones, root motion, clips from separate files, and a human character as the player. Left over:

- [ ] **Bodies on bones**: hit boxes and ragdolls. Players collide as a capsule so far, other characters in their default pose.
- [ ] **Retargeting** clips to skeletons with other proportions, bone names or default poses.
- [ ] **Start and landing of jumps**: the mannequin has clips for both, but only the one in the air is used.

## 3. Audio

Done: sound files in the Assets panel, sources and listeners, 3D sound, starting with collisions, triggers and animation events, a mixer with groups,
the gameplay API, and a report for agents of what is playing. Left over:

- [ ] **Variation**: several files and a random pitch for one source, so that footsteps don't sound all the same.
- [ ] **Walls and rooms**: sounds are not muffled by what is in the way, and there is no echo.
- [ ] **Music**: fading from one piece to another, and turning it down while someone speaks.
- [ ] **Very long files**: they stay compressed in memory, about 1 MB per minute, instead of being read from disk piece by piece.

## 4. Character controller

Done: a controller of its own with stairs, slopes, acceleration, air control, sprinting, walking, crouching and forgiving jumps; sensitivity and
inversion of cameras, which stay in front of walls. Left over:

- [ ] **Try a real gamepad** here, too: sprinting with a press on the left stick, crouching with B.
- [ ] **Stairs cost speed**: a running capsule loses about 10 % on them.
- [ ] **Settings of the user** for sensitivity and inversion, apart from those of the scene. There are menus to build them with now.

## 5. Python scripting

Done: Python 3.14 with nanobind, a component with values in the Inspector, the gameplay API with type hints, reloading while playing, errors with file
and line, a time limit, asking before scripts from elsewhere run, and tools for agents behind a permission of their own. Left over:

- [ ] **Physics steps**: `update` runs once per frame; there is no function for each step of the physics.
- [ ] **Debugger**: stopping at a line and looking at values, from a code editor.
- [ ] **Editor tools in Python**: scripts only run in games so far.
- [ ] **Less to ship**: leave out parts of Python that a game does not use; it is 16 of the 30 MB of a small game.

## 6. Projects and standalone builds

Done: project folders with settings, recent files and tools for agents; `Editor/`, `Runtime/` and `Plugins/`; finished games with only the assets that are
used, prepared for fast loading; going from scene to scene. Left over:

- [ ] **Try a finished game on another computer**, best one without Visual Studio and with another graphics card.
- [ ] **Icon and details** (version, author) of the program of a finished game.
- [ ] **Loading screen**: the game stands still while it loads another scene.
- [ ] **One file for the assets**, instead of a folder that anyone can look into. Sounds and scripts are copied as they are.
- [ ] **Settings of plugins in projects**: only once there are plugins for games. A project must not be able to switch on the agent server.
- [ ] **C++ code of a project**: `game/` belongs to the engine folder and is in every game that is built with it.

## 7. Building blocks for games

Done: menus and displays, particles on the GPU, walkable ground with characters that find their way, saved games, joints and collision layers. Left over:

- [ ] **Menus**: fonts of your own, lists that scroll, and fields to type text into.
- [ ] **Soft particles**: smoke has a visible edge where it cuts through the ground or a wall. Needs the depth of the picture, which is multisampled.
- [ ] **Particles that hit something**, such as sparks that bounce, and sorting smoke within one emitter.
- [ ] **Vehicles**: wheels can be built from hinges with motors, but there is no suspension, tyre grip or steering made for cars.
- [ ] **Ways that need more than walking**: jumping over gaps, ladders, doors.
- [ ] **Changes to a game after it was saved**: a saved game has the objects as they were, so an update of a level doesn't reach old saves.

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
- [ ] **Compressed textures in GPU memory** in the editor, too. Finished games have them.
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
- [ ] **Licence**: without one, others may not use the code. Finished games include those of the libraries.
- [ ] **Selecting several entities**, to move, change and delete them together.

Later:
- [ ] **Prefabs**: a branch of the hierarchy as a file that can be placed many times; changes to it reach all copies.
- [ ] **Copy and paste**, also between scenes, and searching the hierarchy.
- [ ] **Agent tools**: duplicate entities, and a view from any position
      without moving the user's camera.
- [ ] **Performance tests** with fixed scenes, so that a change that makes the engine slower is noticed.
- [ ] **Example projects** and a guide to the first game.
- [ ] **Linux**: the window, file dialog and memory code are the parts to look at.

## Small things, at any time

- [ ] Keep the parts of a glTF file as child entities, as an option when importing.
- [ ] WebP textures.
- [ ] Gizmo handles can be drawn over the side panels near the edge of the viewport.
