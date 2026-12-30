# To do

In the order in which it should be done. Every feature has to work for a person in the editor **and** for an agent over MCP,
and be saved in scenes, covered by undo and tested.

| | Topic | What it brings |
|---|---|---|
| **1** | [Automatic builds and tests](#1-automatic-builds-and-tests) | Comes last, after the small steps |
| – | [Alongside the rest](#alongside-the-rest) | Small steps that protect the work; best done soon |
| ✓ | [Finished steps](#finished-steps) | Done: runtime, larger worlds, terrain, animation, audio, characters, Python, projects and builds, building blocks, editor camera and recovery, game settings, picture quality and HDR, agents that check their work, multiplayer, tools of the editor. Refinements are listed there |

**The engine can do it, the project decides**: settings, HDR and multiplayer are abilities of the engine. Each project chooses in its `.oryn` file which of
them it uses, and a game without them neither shows nor pays for them.

## Alongside the rest

Soon:
- [ ] **Licence**: without one, others may not use the code. Finished games include those of the libraries.

Later:
- [ ] **Performance tests** with fixed scenes, so that a change that makes the engine slower is noticed.
- [ ] **Faster start**: keep the compiled shaders of the graphics driver (pipeline cache). How much it saves has to be measured first.
- [ ] **Example projects** and a guide to the first game.
- [ ] **Linux**: the window, file dialog and memory code are the parts to look at.

## 1. Automatic builds and tests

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

### Larger worlds

Done: worlds in pieces that load and free while the game runs, with large things seen from farther away; compressed textures in the editor, on the graphics card only in the size that is needed; transparent
objects drawn together; and faster physics for very many bodies. RAM shared with the graphics card is left as it is: on a laptop with two graphics chips, both of them have some (43 MB
for the Intel chip and 180 MB for the NVIDIA card in one measurement). What the latter consists of was not looked into.

- [ ] **Simpler versions of whole places** far away, such as a town as one mesh. Now, large things are seen from afar and small ones are not.
- [ ] **Shared entities in areas**: in multiplayer games, areas with them are always there.
- [ ] **The terrain in pieces**, for landscapes that don't fit into memory. It already has levels of detail.
- [ ] **More than 10,000 bodies** in one pile take longer than there is time, and the game runs in slow motion.
- [ ] **Textures of terrains and plants** are always in full size, and each texture is still read as a whole when it is loaded.

### Terrain and plants

Done: terrain with brushes, landscapes from a seed or a picture, materials by paint or by rule, plants that grow on them and move in the wind, collisions, walkable ground, scripts, saved games, multiplayer and
agents; and objects hidden behind others are no longer drawn.

- [ ] **The ground of a loaded saved game** for those who join: they get changes made during the game, but not those that were in the saved game.
- [ ] **Holes** for caves and cellars.
- [ ] **Plants that can be cut down**, or placed and removed one by one. Today they only follow the paint and the rules.
- [ ] **Leaves and distant trees**: crowns are closed shapes without single leaves, and far trees are simpler models instead of pictures.
- [ ] **Hidden grass** behind hills is still drawn, and shadow maps draw what is hidden.
- [ ] **Water** for lakes and rivers: a flat surface with waves is there, but no shores with foam, no streams, and nothing swims.

### Multiplayer

Done: connections, dedicated servers, shared objects with their sounds, effects and children, characters of players that move at once and are corrected by the server, keys of each player for
scripts on the server, functions that run elsewhere, messages, players in windows and test players for agents and game tests, bad connections on purpose, and a guide with a tutorial for two.

- [ ] **Finding each other** over the internet needs a service that runs somewhere. Which one is a choice of the project. Until then, the router of the host has to pass on a port.
- [ ] **Several players at one computer**: all gamepads act as one, and there is one input mapping, one view and no split screen.
- [ ] **Vehicles and other bodies of a player** follow the server with the delay of the connection. Only characters move at once.
- [ ] **Hits where the player saw them**: the server compares with where everybody is now, not with what a player with a slow connection had on the screen.
- [ ] **Sounds for those who join later**: they don't hear music that a script has started before.
- [ ] **Particles that hit what is not in the picture**: they fall through a floor that nobody sees at that moment.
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
kinematics with lowered hips, an editor with a picture of the states and a timeline, attaching entities to bones, root motion, clips from separate files, and a human character as the player.

- [ ] **Bodies on bones**: hit boxes and ragdolls. Players collide as a capsule so far, other characters in their default pose.
- [ ] **Making clips in the editor**, such as the way of a lift. Clips come from model files; scripts move everything else.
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

### Scripts as graphs

Done: scripts drawn with nodes and lines, which become Python: 139 nodes, an editor with search, undo and a view of the Python, errors that name the node, values in the Inspector,
changes while the game runs, saved games, finished games, and tools for agents.

- [ ] **Seeing it run**: which nodes are being done and what the values are, while the game plays.
- [ ] **Graphs in graphs**: nodes that are used together as one node of your own. *Function* and *Call function* do some of it.
- [ ] **Try it with several players**: the nodes for playing together are tested only as the Python that they become.

### Projects and standalone builds

Done: project folders with settings, recent files and tools for agents; `Editor/`, `Runtime/` and `Plugins/`; finished games with only the assets that are
used, prepared for fast loading; going from scene to scene.

- [ ] **Try a finished game on another computer**, best one without Visual Studio and with another graphics card.
- [ ] **Icon and details** (version, author) of the program of a finished game.
- [ ] **Loading screen**: the game stands still while it loads another scene.
- [ ] **One file for the assets**, instead of a folder that anyone can look into. Sounds and scripts are copied as they are.
- [ ] **Settings of plugins in projects**: only once there are plugins for games. A project must not be able to switch on the agent server.
- [ ] **C++ code of a project**: `game/` belongs to the engine folder and is in every game that is built with it.

### Working with many things

Done: several entities selected, moved and changed together, copy and paste between scenes, groups, search in the hierarchy, hiding, lining up, and a list of the undo steps
that says what was done and whether an agent did it. Files that are renamed or moved in the Assets panel, with everything in the project that uses them.

- [ ] **Scripts in Python that name a moved file** are only pointed out. Scenes cannot be renamed like this yet.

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
needed; HDR screens; glow; pictures of the sky that light the scene; ambient occlusion; sun shadows in up to four ranges; soft particles; materials as files, with glow and occlusion maps; decals; cameras that draw into a picture, for screens and maps; views without perspective; shadows that get softer with the distance; beams of light in fog, and mist on the ground; flat mirrors; a sky by the time of day with clouds, stars and moon, which scripts can change; reflections of what is in the picture; glass and water that bend what is behind them; and pictures that are mixed with those before, so that nothing shimmers and smaller ones look larger; particles that hit things; light that passes through skin, wax and leaves; and patterns such as dirt, rust and marble without a texture.

- [ ] **Light through the leaves of terrain plants**: only objects with a material of their own have it.
- [ ] **Steadier plants and water**: what sways or flows in a shader, smoke, and what is seen in mirrors and on screens is not followed from one picture to the next, only kept from leaving trails.
- [ ] **Glass in imported models** (transmission and index of refraction of glTF); only materials of the engine can be clear.
- [ ] **Fog only in some places**, such as in one room, and drifting wisps. In mirrors, the pictures of cameras and views without perspective, there are no beams.
- [ ] **More weather**: rain and snow that fall around the camera, wet ground, lightning, and shadows of clouds on the ground.
- [ ] **Reflection probes** for rooms: what is not in the picture reflects the sky, also indoors.
- [ ] **Shadows of glass**, coloured by it, and bright patterns below water.
- [ ] **Decals on glass and grass**, and on characters without sliding when they move.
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
