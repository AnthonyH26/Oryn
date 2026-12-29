# To do

In the order in which it should be done. Every feature has to work for a person in the editor **and** for an agent over MCP,
and be saved in scenes, covered by undo and tested.

| | Topic | What it brings |
|---|---|---|
| **1** | [Larger worlds](#1-larger-worlds) | **Next.** Textures in the size that is needed, and very many bodies. Loading in pieces is done, as are [terrain and plants](#terrain-and-plants) |
| 2 | [More for the picture](#2-more-for-the-picture) | Decals, water and glass, mirrors, materials as files |
| 3 | [Editor](#3-editor) | Working faster, and visual tools |
| 4 | [Automatic builds and tests](#4-automatic-builds-and-tests) | Comes last |
| – | [Alongside the rest](#alongside-the-rest) | Small steps that protect the work; best done soon |
| ✓ | [Finished steps](#finished-steps) | Done: runtime, terrain, animation, audio, characters, Python, projects and builds, building blocks, editor camera and recovery, game settings, picture quality and HDR, agents that check their work, multiplayer. Refinements are listed there |

**The engine can do it, the project decides**: settings, HDR and multiplayer are abilities of the engine. Each project chooses in its `.oryn` file which of
them it uses, and a game without them neither shows nor pays for them.

## 1. Larger worlds

- [x] **Worlds in pieces**: objects with an *Area* component are loaded and freed while the game runs, without hitches.
- [x] **Compressed textures** in the editor, too, made in the background and kept.
- [x] **Transparent objects** of the same shape that follow each other are drawn together. 4,000 glass cubes: 4 instead of 2,384 draw calls, but only about 10 % less work for the CPU.
- [x] **RAM in small scenes**: the number was misleading. Windows adds the memory on the graphics card to what a program has reserved. About 150 MB are really in RAM; that is shown now.
- [ ] **RAM shared with the graphics card**: about 126 MB more, even in a small scene, which the editor doesn't show. Whether that can be less has not been looked into.
- [ ] **Textures in the size that is needed**: always in full size today, also far away. Small sizes first, the full one when something is near.
- [ ] **Areas**: moving bodies start from rest when they come back; those with shared entities are always there; the terrain itself isn't in pieces; what is far away is missing instead of simpler.
- [ ] **Slow motion when physics cannot keep up**: about 10,000 bodies in one pile take around 15 ms per step.

## 2. More for the picture

What is left of picture quality; the rest is [done](#picture-quality-and-hdr).

- [ ] **Temporal anti-aliasing or upscaling**, for shimmering surfaces and weaker graphics cards.
- [ ] **Decals**, such as dirt and signs on surfaces.
- [ ] **Materials as files**, shared by many objects. Each object has its own copy of the values, and glow and occlusion maps only come from model files.
- [ ] **Cameras that draw into a texture**, for mirrors, screens and small maps, and a view without perspective for strategy games.
- [ ] **Water and glass**: transparent surfaces do not bend what is behind them.
- [ ] **Particles that hit something**, such as sparks that bounce, and sorting smoke within one emitter.
- [ ] **Reflections of what is near**: metals reflect the sky picture, but not the objects around them. Planar reflections for flat floors, mirrors and calm water; probes or the picture on the screen
      for everything else. Planar ones draw the scene a second time, so they are chosen for each surface, and need the cameras that draw into a texture.
- [ ] **Volumetric light**: beams of the sun and of lamps in fog and dust, and fog that lies low or only in some places. Fog only depends on the distance today.
- [ ] **Shadows that get softer with distance** from what casts them, by the size of the light. Their edges are equally soft everywhere today.
- [ ] **Subsurface scattering** for skin, wax and leaves, through which some light passes.
- [ ] **Procedural noise** in materials: dirt, rust, clouds and variation without a texture. `Runtime/core/Noise.h` has it for landscapes already; scripts could use it, too.
- [ ] **A sky without a picture**: sun, blue sky and clouds by the time of day.

## 3. Editor

- [ ] **Selecting several entities**, to move, change and delete them together.
- [ ] **Copy and paste**, also between scenes, and searching the hierarchy.
- [ ] **Hiding** entities in the editor, so that they are not in the way.
- [ ] **Lining things up** with each other while dragging. Agents can put something flush beside another one; people only have the grid.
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

## 4. Automatic builds and tests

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

### Terrain and plants

Done: terrain with brushes, landscapes from a seed or a picture, materials by paint or by rule, plants that grow on them and move in the wind, collisions, walkable ground, scripts, saved games, multiplayer and
agents; and objects hidden behind others are no longer drawn.

- [ ] **The ground of a loaded saved game** for those who join: they get changes made during the game, but not those that were in the saved game.
- [ ] **Holes** for caves and cellars.
- [ ] **Plants that can be cut down**, or placed and removed one by one. Today they only follow the paint and the rules.
- [ ] **Leaves and distant trees**: crowns are closed shapes without single leaves, and far trees are simpler models instead of pictures.
- [ ] **Hidden grass** behind hills is still drawn, and shadow maps draw what is hidden.
- [ ] **Water** for lakes and rivers; see step 2.

### Multiplayer

Done: connections, dedicated servers, shared objects with their sounds, effects and children, characters of players that move at once and are corrected by the server, keys of each player for
scripts on the server, functions that run elsewhere, messages, players in windows and test players for agents and game tests, bad connections on purpose, and a guide with a tutorial for two.

- [ ] **Finding each other** over the internet needs a service that runs somewhere. Which one is a choice of the project. Until then, the router of the host has to pass on a port.
- [ ] **Several players at one computer**: all gamepads act as one, and there is one input mapping, one view and no split screen.
- [ ] **Vehicles and other bodies of a player** follow the server with the delay of the connection. Only characters move at once.
- [ ] **Hits where the player saw them**: the server compares with where everybody is now, not with what a player with a slow connection had on the screen.
- [ ] **Sounds for those who join later**: they don't hear music that a script has started before.
- [ ] **Particles in pictures of test players**: only the game of the user has them on the graphics card.
- [ ] **Try it between two homes**: so far only tested on one computer, with delay and loss on purpose.

How it works:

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

### Agents that see and check their work

Done: checking a scene for mistakes; pictures from any place, with names, boxes, collision shapes, walkable ground and lights drawn in; finding and placing things; stairs, ramps, arches,
walls with openings and outlines; prefabs; copies in rows and grids; tests of games; building and testing without a window; locking; outlines and undo for what agents have changed.

- [ ] **Prefabs within prefabs**: a copy inside of another prefab becomes ordinary parts there, and no longer follows its own file.
- [ ] **Pictures of prefabs** in the Assets panel: they only have a symbol.
- [ ] **Tests with several players**: a test plays one game, without connections.
- [ ] **Agents without the editor's window** still need a graphics card. Only `--build` and `--test` do without one.
