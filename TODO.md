# To do

In the order in which it should be done. Every feature has to work for a person in the editor **and** for an agent over MCP,
and be saved in scenes, covered by undo and tested.

| | Topic | What it brings |
|---|---|---|
| **1** | [Multiplayer](#1-multiplayer) | **Next.** For the projects that switch it on |
| 2 | [Agents that see and check their work](#2-agents-that-see-and-check-their-work) | Finding mistakes without the user, prefabs, tests of games |
| 3 | [Larger worlds and terrain](#3-larger-worlds-and-terrain) | Landscapes, and speed in large scenes |
| 4 | [More for the picture](#4-more-for-the-picture) | Decals, water and glass, mirrors, materials as files |
| 5 | [Editor](#5-editor) | Working faster, and visual tools |
| 6 | [Automatic builds and tests](#6-automatic-builds-and-tests) | Comes last |
| – | [Alongside the rest](#alongside-the-rest) | Small steps that protect the work; best done soon |
| ✓ | [Finished steps](#finished-steps) | Done: runtime, animation, audio, characters, Python, projects and builds, building blocks, editor camera and recovery, game settings, picture quality and HDR. Refinements are listed there |

**The engine can do it, the project decides**: settings, HDR and multiplayer are abilities of the engine. Each project chooses in its `.oryn` file which of
them it uses, and a game without them neither shows nor pays for them.

## 1. Multiplayer

A switch in the project. Without it, a game opens no connection and has none of this running.

### The plan

- **Each project decides** between *peer-to-peer* (players connect directly, and one of them hosts), *dedicated servers* (the game started with `--server`, without a window; nobody plays there)
  or both. Either way, one computer decides: what counts happens there; the others send what their player wants to do and show what they are told.
- **Library**: GameNetworkingSockets of Valve (BSD licence), with protobuf. It encrypts, sends both reliably and as fast as possible, and can pretend delay and lost messages. Encryption
  alone doesn't prove who the server is.
- **What is shared**: only entities with a *Network* component. Its owner is a player or the server. Ids of entities differ on each computer, so the server gives those that are shared a
  number of their own. Everything else (menus, cameras, particles, most sounds) stays with each player.
- **Physics** of shared bodies runs on the server. The others see them a moment (about 0.1 s) late, but smooth, as kinematic bodies that their own player still bumps into.
- **Own player**: moves at once, with the same steps of 1/60 s as on the server. Inputs are numbered; when the server's answer differs, the character goes back there and repeats what came
  after. `Character` can do that, because a step depends only on its state, the input and what is around it.
- **Scripts** of shared entities run on the server; a script can say that it runs everywhere. Each player's input reaches the scripts of the entities they own. Marked functions can be
  called on the server or on all players. Only numbers, texts, places, entities and lists of these are sent, never code.
- **Scenes** are changed by the server; everybody loads them from their own copy of the game. Who has another version of the game cannot join.
- **Saved games**: only the server saves and loads. **Pausing** and slow motion are up to the server, too.
- **Limits at first**: up to 16 players, and one who joins later gets the state of all shared entities at once. Joining over the internet needs an open port on the router of the server.

### In this order

- [x] **Connections**: the switch in the project, hosting and joining by address, leaving, losing the connection, different versions; events for all of it. In the editor, scripts, C++ and for agents.
- [x] **Dedicated servers**: `--server`, without a window or graphics card, and *Build server* to give one to others.
- [x] **Text fields in menus**, so that players can type an address and their name.
- [x] **Messages between scripts**, reliable or fast, with limits; closing the server to newcomers.
- [x] **Shared entities**: the *Network* component, creating and removing them, movement, animations, changes of components, and values of scripts. Scripts run on the server or, if they
      say so, everywhere; the scene is that of the server.
- [ ] **Refinements of shared entities**: sounds and bursts of particles that a script on the server starts are only heard and seen there, and what is beneath a shared entity only moves along with it.
- [ ] **Scripts and C++**: who owns what, the input of each player, and calling functions elsewhere.
- [ ] **Players' own movement** without delay, corrected by the server.
- [ ] **Trying it out**: several players from the editor at once, with delay and lost messages on purpose. Agents can control them, too.
- [ ] **Safety**: whatever comes over the network has limits and is checked; tests send damaged and made-up messages.
- [ ] **Documentation**: a guide, and a part of the tutorial in which the gem hunt is played by two.
- [ ] **Finding each other** over the internet needs a service that runs somewhere. Which one is a choice of the project.
- [ ] **Several players at one computer**: all gamepads act as one, and there is one input mapping, one view and no split screen.

## 2. Agents that see and check their work

An agent should be able to look at a scene, change it and prove that it works, without disturbing the user. Most of this helps people, too.

- [ ] **Checking a scene**, as a window and as the tool `check_scene`: missing files, references to entities that are gone, bodies inside of each other, things that float, goals that
      cannot be reached, a camera inside of a wall, no light, parts of menus that cover each other, scripts with errors or values that don't fit.
- [ ] **Pictures from any place**, without moving the view of the user and also while the window is minimized. `screenshot` only sees what is on the screen today.
- [ ] **Explanations in pictures**, if asked for: names and ids, boxes around objects, collision shapes (already there), walkable ground, range of lights.
- [ ] **Finding things in large scenes**: `get_scene` as a short outline (hierarchy, names, components), and only entities with certain components or tags, or within an area. It can only
      search for names today, and always gives all details.
- [ ] **Where things are**: the box that each entity takes up in the world. Only models have a size in the answers today, and without their rotation.
- [ ] **Placing without calculating**: on top of another object, or flush with a surface; several ray casts in one call. The same functions as for people (step 5).
- [ ] **Building blocks for levels**: stairs, ramps, arches, walls with doors and windows, and outlines pulled up to a height, all with adjustable sizes. There are only six simple shapes today.
- [ ] **Prefabs**: a branch of the hierarchy as a file that can be placed many times; changes to it reach all copies.
- [ ] **Duplicating** entities with a tool, also many at once in a row or grid.
- [ ] **Tests of games**: a file with a scene, inputs and clicks at certain times, and what should be true then: places, events, sounds, menus, no errors in scripts. For people, agents and
      automatic builds. The runtime needs no window or graphics card for it.
- [ ] **Without a window**: `VulkanEngine.exe --build "My Game.oryn"` and `--test`, and the server for agents without the editor's window.
- [ ] **Working together**: what an agent has just changed is outlined for a moment, its last steps can be undone together, and what is locked (step 5) it cannot change.
- [ ] **Allowing scripts of a project that an agent has made**: a button in the agent bar. Today the question only comes with Play in a scene that has scripts, so `write_script` fails
      until then. It stays the decision of the user.
- [ ] **Progress of long work**, such as `build_game`, as messages of MCP. After 40 seconds, an agent has to ask again and again.

## 3. Larger worlds and terrain

- [ ] **Terrain**: hills from a height map with several materials, and tools to shape and paint them.
- [ ] **Grass and trees** in large numbers, which move in the wind.
- [ ] **Occlusion culling**: objects hidden behind others are still drawn. Matters most for indoor scenes and cities.
      Idea: test against a depth pyramid of the previous frame in `shaders/cull.comp`.
- [ ] **Streaming**: large worlds cannot be loaded in pieces, and textures are always loaded at full size.
- [ ] **Compressed textures in GPU memory** in the editor, too. Finished games have them.
- [ ] **Transparent objects** are sorted on the CPU and drawn one by one (`Renderer::prepare`, `drawDirect`).
- [ ] **RAM in small scenes**: about 90 MB more than before the GPU-driven renderer (529 MB instead of 436 MB with 400 objects).
      The cause has not been measured. The shadow maps were not it: they are only as large as needed now.
- [ ] **Slow motion when physics cannot keep up**: about 10,000 bodies in one pile take around 15 ms per step.

## 4. More for the picture

What is left of picture quality; the rest is [done](#picture-quality-and-hdr).

- [ ] **Temporal anti-aliasing or upscaling**, for shimmering surfaces and weaker graphics cards.
- [ ] **Decals**, such as dirt and signs on surfaces.
- [ ] **Materials as files**, shared by many objects. Each object has its own copy of the values, and glow and occlusion maps only come from model files.
- [ ] **Cameras that draw into a texture**, for mirrors, screens and small maps, and a view without perspective for strategy games.
- [ ] **Water and glass**: transparent surfaces do not bend what is behind them.
- [ ] **Particles that hit something**, such as sparks that bounce, and sorting smoke within one emitter.
- [ ] **Reflections of what is near**: metals reflect the sky picture, but not the objects around them.

## 5. Editor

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
- [ ] **Licence**: without one, others may not use the code. Finished games include those of the libraries.

Later:
- [ ] **Performance tests** with fixed scenes, so that a change that makes the engine slower is noticed.
- [ ] **Faster start**: keep the compiled shaders of the graphics driver (pipeline cache). How much it saves has to be measured first.
- [ ] **Example projects** and a guide to the first game.
- [ ] **Linux**: the window, file dialog and memory code are the parts to look at.

## 6. Automatic builds and tests

The last thing to do, once everything else is in place.

- [ ] **Builds and tests on GitHub** for every push.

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

- [ ] **Undo steps after a crash**: only the scene comes back, not what could be undone.
- [ ] **Finished games** close with a message when the graphics device is lost; they could start again as well.

### Game settings and collision shapes

Done: settings that each project chooses and each player keeps (display, volumes, camera, keys, and those of the game itself), a menu made of ordinary parts,
the outlines of all collision shapes, shapes of their own for bodies, and bodies that cannot move or turn along some axes.

- [ ] **Full screen in another resolution** has not been tried on a real screen yet, only the one of the desktop.
- [ ] **Two keys for one action** in the settings menu: players can change each key that is there, but not add one.

### Building blocks for games

Done: menus and displays, particles on the GPU, walkable ground with characters that find their way, saved games, joints and collision layers.

- [ ] **Menus**: fonts of your own, lists that scroll, and fields to type text into.
- [ ] **Languages**: texts of a game in a table, with one column for each language.
- [ ] **Vehicles**: wheels can be built from hinges with motors, but there is no suspension, tyre grip or steering made for cars.
- [ ] **Ways that need more than walking**: jumping over gaps, ladders, doors.
- [ ] **Changes to a game after it was saved**: a saved game has the objects as they were, so an update of a level doesn't reach old saves.

### Picture quality and HDR

Done: light in full range with one last pass for tone mapping, contrast and colours; four levels of quality, and a resolution scale; shadow maps only as large and as many as
needed; HDR screens; glow; pictures of the sky that light the scene; ambient occlusion; sun shadows in up to four ranges; and soft particles.

- [ ] **Try HDR on other screens**, and turning it on and off in Windows while a game runs.
- [ ] **Try weaker graphics cards**: what suits them is decided by their memory, not by measuring.
- [ ] **Screenshots of games in HDR** are refused; the editor is never in HDR.
