# To do

In the order in which it should be done. Every feature has to work for a person in the editor **and** for an agent over MCP,
and be saved in scenes, covered by undo and tested.

| | Topic | What it brings |
|---|---|---|
| **1** | [Game settings and collision shapes](#1-game-settings-and-collision-shapes) | **Next.** What each project offers its players, and seeing what physics sees |
| 2 | [Picture quality and HDR](#2-picture-quality-and-hdr) | Levels of quality for weak and strong computers, HDR screens, and better light |
| 3 | [Multiplayer](#3-multiplayer) | For the projects that switch it on |
| 4 | [Agents that see and check their work](#4-agents-that-see-and-check-their-work) | Finding mistakes without the user, prefabs, tests of games |
| 5 | [Larger worlds and terrain](#5-larger-worlds-and-terrain) | Landscapes, and speed in large scenes |
| 6 | [Editor](#6-editor) | Working faster, and visual tools |
| – | [Alongside the rest](#alongside-the-rest) | Small steps that protect the work; best done soon |
| ✓ | [Finished steps](#finished-steps) | Done: runtime, animation, audio, characters, Python, projects and builds, building blocks, editor camera and recovery. Refinements are listed there |

**The engine can do it, the project decides**: settings, HDR and multiplayer are abilities of the engine. Each project chooses in its `.oryn` file which of
them it uses, and a game without them neither shows nor pays for them.

## 1. Game settings and collision shapes

- [ ] **Show collision shapes**: a checkbox in the *View* menu that draws the real shapes of all bodies, triggers and players, in the editor and while playing. Off at first.
- [ ] **Settings of a project**: which ones its players can change, and what they are at the start.
- [ ] **Changing them while playing**, from scripts and C++: resolution, full screen, vertical sync, limit of the frame rate, volumes, sensitivity and inversion of the
      camera, and keys. Vertical sync is always on today.
- [ ] **Saved for each player**, apart from the scenes and from saved games.
- [ ] **A settings menu to start from**, made of the parts for game menus, that a project can take over and change.
- [ ] **Shapes and limits of bodies**: a collision shape of its own instead of the one of the mesh, and bodies that cannot move or turn along some axes.

## 2. Picture quality and HDR

The first two are what the others build on.

- [ ] **Light in full range until the end**: each shader turns its colours into those of the screen by itself, so nothing can be done with the whole picture afterwards.
      One last pass should do that, along with contrast, colours and tone mapping. This is inside of the engine and improves the picture on every screen.
- [ ] **Levels of quality**: low, medium, high and very high, for shadows, anti-aliasing, resolution, effects and textures. The project chooses which there are, the player one of them
      (step 1), and the first start suggests one that suits the graphics card.
- [ ] **Shadow maps only when needed**: those of the lights always take 128 MB of GPU memory, and that of the sun 16 MB, even in scenes without lights. Their size should follow the quality.
- [ ] **HDR screens**: a switch in the project for whether the game supports them. If so, it is only used when Windows and the screen offer HDR, and players can turn it off and set
      the brightness. Everyone else sees the normal picture. Screenshots and the editor stay normal.
- [ ] **Bloom** for bright and glowing things.
- [ ] **Sky and environment maps**: light and reflections from an HDR picture; metals have little to reflect today.
- [ ] **Ambient occlusion** in corners and where things touch.
- [ ] **Sun shadows in several ranges** (cascades): they only reach a limited area around the view's focus.
- [ ] **Temporal anti-aliasing or upscaling**, for shimmering surfaces and weaker graphics cards.
- [ ] **Decals**, such as dirt and signs on surfaces.
- [ ] **Materials as files**, shared by many objects. Each object has its own copy of the values, and glow and occlusion maps only come from model files.
- [ ] **Cameras that draw into a texture**, for mirrors, screens and small maps, and a view without perspective for strategy games.
- [ ] **Water and glass**: transparent surfaces do not bend what is behind them.
- [ ] **Soft particles**: smoke has a visible edge where it cuts through the ground or a wall. Needs the depth of the picture, which is multisampled.
- [ ] **Particles that hit something**, such as sparks that bounce, and sorting smoke within one emitter.

## 3. Multiplayer

A switch in the project. Without it, a game opens no connection and has none of this running.

- [ ] **Plan first**: usually, one computer decides what happens (the server), and those of the players show it. How it fits physics, scripts and saved games has to be clear before any code.
- [ ] **Connections**: starting a game that others can join, joining by address, leaving, and losing the connection. With a library for it, encrypted.
- [ ] **What is shared**: a *Network* component that says which objects all players see, and who controls them. Movement is smoothed between messages.
- [ ] **In scripts and C++**: calling functions on the server or on all players, and events for joining and leaving.
- [ ] **Players' own movement** without delay, corrected by the server.
- [ ] **Trying it out**: several players from the editor at once, with delay and lost messages on purpose. Agents can control them, too.
- [ ] **Safety**: whatever comes over the network is checked, and never runs as a script.
- [ ] **Finding each other** over the internet needs a service that runs somewhere. Which one is a choice of the project.
- [ ] **Several players at one computer**: all gamepads act as one, and there is one input mapping, one view and no split screen.

## 4. Agents that see and check their work

An agent should be able to look at a scene, change it and prove that it works, without disturbing the user. Most of this helps people, too.

- [ ] **Checking a scene**, as a window and as the tool `check_scene`: missing files, references to entities that are gone, bodies inside of each other, things that float, goals that
      cannot be reached, a camera inside of a wall, no light, parts of menus that cover each other, scripts with errors or values that don't fit.
- [ ] **Pictures from any place**, without moving the view of the user and also while the window is minimized. `screenshot` only sees what is on the screen today.
- [ ] **Explanations in pictures**, if asked for: names and ids, boxes around objects, collision shapes (step 1), walkable ground, range of lights.
- [ ] **Finding things in large scenes**: `get_scene` as a short outline (hierarchy, names, components), and only entities with certain components or tags, or within an area. It can only
      search for names today, and always gives all details.
- [ ] **Where things are**: the box that each entity takes up in the world. Only models have a size in the answers today, and without their rotation.
- [ ] **Placing without calculating**: on top of another object, or flush with a surface; several ray casts in one call. The same functions as for people (step 6).
- [ ] **Building blocks for levels**: stairs, ramps, arches, walls with doors and windows, and outlines pulled up to a height, all with adjustable sizes. There are only six simple shapes today.
- [ ] **Prefabs**: a branch of the hierarchy as a file that can be placed many times; changes to it reach all copies.
- [ ] **Duplicating** entities with a tool, also many at once in a row or grid.
- [ ] **Tests of games**: a file with a scene, inputs and clicks at certain times, and what should be true then: places, events, sounds, menus, no errors in scripts. For people, agents and
      automatic builds. The runtime needs no window or graphics card for it.
- [ ] **Without a window**: `VulkanEngine.exe --build "My Game.oryn"` and `--test`, and the server for agents without the editor's window.
- [ ] **Working together**: what an agent has just changed is outlined for a moment, its last steps can be undone together, and what is locked (step 6) it cannot change.
- [ ] **Allowing scripts of a project that an agent has made**: a button in the agent bar. Today the question only comes with Play in a scene that has scripts, so `write_script` fails
      until then. It stays the decision of the user.
- [ ] **Progress of long work**, such as `build_game`, as messages of MCP. After 40 seconds, an agent has to ask again and again.

## 5. Larger worlds and terrain

- [ ] **Terrain**: hills from a height map with several materials, and tools to shape and paint them.
- [ ] **Grass and trees** in large numbers, which move in the wind.
- [ ] **Occlusion culling**: objects hidden behind others are still drawn. Matters most for indoor scenes and cities.
      Idea: test against a depth pyramid of the previous frame in `shaders/cull.comp`.
- [ ] **Streaming**: large worlds cannot be loaded in pieces, and textures are always loaded at full size.
- [ ] **Compressed textures in GPU memory** in the editor, too. Finished games have them.
- [ ] **Transparent objects** are sorted on the CPU and drawn one by one (`Renderer::prepare`, `drawDirect`).
- [ ] **RAM in small scenes**: about 90 MB more than before the GPU-driven renderer (529 MB instead of 436 MB with 400 objects).
      The cause has not been measured. One candidate: the shadow maps (step 2).
- [ ] **Slow motion when physics cannot keep up**: about 10,000 bodies in one pile take around 15 ms per step.

## 6. Editor

- [ ] **Selecting several entities**, to move, change and delete them together.
- [ ] **Copy and paste**, also between scenes, and searching the hierarchy.
- [ ] **Hiding and locking** entities in the editor, so that they are not in the way or selected by accident.
- [ ] **Building levels faster**: placing things on the surface below, and lining them up with each other.
- [ ] **List of undo steps** with what each one did, and whether a person or an agent did it.
- [ ] **Moved and renamed files**: scenes refer to paths, so what used a file has to be corrected by hand. Moving it in the Assets panel could do that.
- [ ] Gizmo handles can be drawn over the side panels near the edge of the viewport.
- [ ] Keep the parts of a glTF file as child entities, as an option when importing.
- [ ] WebP textures.
- [ ] **Animation editor**: state machines, blend spaces, events and a timeline.
- [ ] **Visual scripting**: a node graph on the same gameplay API as Python.

## Alongside the rest

Soon:
- [ ] **Automatic builds and tests** on GitHub for every push.
- [ ] **Licence**: without one, others may not use the code. Finished games include those of the libraries.

Later:
- [ ] **Performance tests** with fixed scenes, so that a change that makes the engine slower is noticed.
- [ ] **Faster start**: keep the compiled shaders of the graphics driver (pipeline cache). How much it saves has to be measured first.
- [ ] **Example projects** and a guide to the first game.
- [ ] **Linux**: the window, file dialog and memory code are the parts to look at.

## Finished steps

What is left over is not urgent, and can be done whenever a game needs it.

### Game runtime and gameplay API

Done: runtime library and `OrynPlayer`, input mapping, gameplay API in C++ (`Runtime/game/Game.h`), events, triggers, timers, and bodies that come
and go during a game.

- [ ] **Try a real gamepad**: only tested with simulated values so far.
- [ ] **Tags** for entities, to find "all enemies". Game code can only look for a name or go through all of them.
- [ ] **More ways to look around**: spheres and boxes that are swept through the world, and everything within a radius. There are only ray casts.
- [ ] **Vibration** of gamepads. GLFW cannot do it, so it needs another library or the functions of Windows.

### Animation

Done: skeletal animation and morph targets of glTF files, playback, blending, state machines, layers, events, blend spaces, inverse
kinematics with lowered hips, attaching entities to bones, root motion, clips from separate files, and a human character as the player.

- [ ] **Bodies on bones**: hit boxes and ragdolls. Players collide as a capsule so far, other characters in their default pose.
- [ ] **Retargeting** clips to skeletons with other proportions, bone names or default poses.
- [ ] **Start and landing of jumps**: the mannequin has clips for both, but only the one in the air is used.

### Audio

Done: sound files in the Assets panel, sources and listeners, 3D sound, starting with collisions, triggers and animation events, a mixer with groups,
the gameplay API, and a report for agents of what is playing.

- [ ] **Variation**: several files and a random pitch for one source, so that footsteps don't sound all the same.
- [ ] **Walls and rooms**: sounds are not muffled by what is in the way, and there is no echo.
- [ ] **Music**: fading from one piece to another, and turning it down while someone speaks.
- [ ] **Very long files**: they stay compressed in memory, about 1 MB per minute, instead of being read from disk piece by piece.

### Character controller

Done: a controller of its own with stairs, slopes, acceleration, air control, sprinting, walking, crouching and forgiving jumps; sensitivity and
inversion of cameras, which stay in front of walls.

- [ ] **Try a real gamepad** here, too: sprinting with a press on the left stick, crouching with B.
- [ ] **Stairs cost speed**: a running capsule loses about 10 % on them.

### Python scripting

Done: Python 3.14 with nanobind, a component with values in the Inspector, the gameplay API with type hints, reloading while playing, errors with file
and line, a time limit, asking before scripts from elsewhere run, and tools for agents behind a permission of their own.

- [ ] **Things that take a while**: moving, fading and waiting in one function, instead of a timer or a counter in `update` for each.
- [ ] **Lists and choices** as values in the Inspector, such as waypoints or a difficulty. Only numbers, texts, yes or no, `Vec3` and entities work.
- [ ] **Lines and texts for finding errors**, drawn into the world by scripts, such as what an enemy sees.
- [ ] **Physics steps**: `update` runs once per frame; there is no function for each step of the physics. So code that
      pushes things depends on the frame rate, and can act differently for an agent (always 60 steps per second) than for a player.
- [ ] **Debugger**: stopping at a line and looking at values, from a code editor.
- [ ] **Editor tools in Python**: scripts only run in games so far.
- [ ] **Less to ship**: leave out parts of Python that a game does not use; it is 16 of the 30 MB of a small game.

### Projects and standalone builds

Done: project folders with settings, recent files and tools for agents; `Editor/`, `Runtime/` and `Plugins/`; finished games with only the assets that are
used, prepared for fast loading; going from scene to scene.

- [ ] **Try a finished game on another computer**, best one without Visual Studio and with another graphics card.
- [ ] **Icon and details** (version, author) of the program of a finished game.
- [ ] **Loading screen**: the game stands still while it loads another scene.
- [ ] **One file for the assets**, instead of a folder that anyone can look into. Sounds and scripts are copied as they are.
- [ ] **Settings of plugins in projects**: only once there are plugins for games. A project must not be able to switch on the agent server.
- [ ] **C++ code of a project**: `game/` belongs to the engine folder and is in every game that is built with it.

### Editor camera, recovery

Done: flying, orbiting, a speed for each project, placing the camera as an agent, keeping unsaved changes, an error log, and a new start after a lost graphics device.

- [ ] **Joint motors** work as if a body turned around its middle: a door, which is held at its edge, reaches its place only half as fast, and swings past it
      with the default damping. The strength should follow from the inertia around the axis. Very small doors (25 cm) are slower still; the cause is not known yet.
- [ ] **Undo steps after a crash**: only the scene comes back, not what could be undone.
- [ ] **Finished games** close with a message when the graphics device is lost; they could start again as well.

### Building blocks for games

Done: menus and displays, particles on the GPU, walkable ground with characters that find their way, saved games, joints and collision layers.

- [ ] **Menus**: fonts of your own, lists that scroll, and fields to type text into.
- [ ] **Languages**: texts of a game in a table, with one column for each language.
- [ ] **Vehicles**: wheels can be built from hinges with motors, but there is no suspension, tyre grip or steering made for cars.
- [ ] **Ways that need more than walking**: jumping over gaps, ladders, doors.
- [ ] **Changes to a game after it was saved**: a saved game has the objects as they were, so an update of a level doesn't reach old saves.
