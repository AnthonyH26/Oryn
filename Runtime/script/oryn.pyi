"""What scripts of the Oryn engine can use.

A script is a .py file with one class that derives from Script. Attach it to an entity by its *Script* component;
one file can be used by many entities, each of which gets an object of its own.

    from oryn import Entity, Script, Vec3, game, input

    class Door(Script):
        '''Opens upwards while something is in its area.'''
        speed = 2.0                  # m/s
        height = 2.5                 # how far it opens
        alarm: Entity | None = None  # makes its sound

        def start(self):
            self.closed = self.entity.position
            self.inside = 0

        def update(self, dt):
            target = self.closed + Vec3(0, self.height if self.inside else 0, 0)
            self.entity.position = self.entity.position.towards(target, self.speed * dt)

        def on_trigger_enter(self, event):
            self.inside += 1
            if self.alarm:
                self.alarm.play_sound()

        def on_trigger_exit(self, event):
            self.inside -= 1

- Numbers, bools, texts, Vec3 and entities that are assigned in the class are properties: they can be set for each entity in
  the Inspector, and the comment behind one explains it there. Names that start with _ or are ALL_CAPS are not shown.
- World: metres, seconds, degrees, Y up. Lights and cameras look along -Z, models along +Z.
- print() writes to View > Game Events. After an error, a script stops until its file is saved again; the game goes on.
- When a file changes during the game, running scripts continue with the new code and keep their values.
- File names are relative to the folder of the script. Scripts in the same folder can import each other.
- Lists of these are properties, too: patrol: list[Entity] = [], drops = ["Coin", "Heart"]. A text that can only be one of several:
  mode: Literal["easy", "hard"] = "easy"  (from typing import Literal)
- Never use time.sleep(): the whole game would stand still. Any function with yield in it takes its time instead, while the game goes on:

        def on_trigger_enter(self, event):
            yield self.entity.move_to((0, 3, 0), seconds=2)  # until it is there
            yield 1.5                                        # seconds
            self.entity.play_sound()

  This works in start(), in all on_...() methods and in functions for game.after() and the like, but not in update(). To begin one
  yourself: game.run(self.open()).
"""

from collections.abc import Callable, Generator, Iterable, Iterator
from typing import Any, Literal, TypeVar, overload

class Vec3:
    """A position, direction or colour. Cannot be changed, only replaced: entity.position += Vec3(0, 1, 0).
    Wherever one is expected, a tuple or list of 3 numbers works too."""
    def __init__(self, x: float = 0, y: float = 0, z: float = 0) -> None: ...
    @property
    def x(self) -> float: ...
    @property
    def y(self) -> float: ...
    @property
    def z(self) -> float: ...
    @property
    def length(self) -> float: ...
    @property
    def normalized(self) -> Vec3:
        """The same direction with length 1; zero stays zero."""
    def replace(self, *, x: float | None = None, y: float | None = None, z: float | None = None) -> Vec3: ...
    def dot(self, other: Vec3Like) -> float: ...
    def cross(self, other: Vec3Like) -> Vec3: ...
    def distance(self, other: Vec3Like) -> float: ...
    def lerp(self, other: Vec3Like, t: float) -> Vec3:
        """0 is this one, 1 the other."""
    def towards(self, target: Vec3Like, distance: float) -> Vec3:
        """Closer to the target by this distance, but not beyond it."""
    def __add__(self, other: Vec3Like) -> Vec3: ...
    def __radd__(self, other: Vec3Like) -> Vec3: ...
    def __sub__(self, other: Vec3Like) -> Vec3: ...
    def __rsub__(self, other: Vec3Like) -> Vec3: ...
    def __mul__(self, factor: float | Vec3Like) -> Vec3: ...
    def __rmul__(self, factor: float) -> Vec3: ...
    def __truediv__(self, divisor: float) -> Vec3: ...
    def __neg__(self) -> Vec3: ...
    def __getitem__(self, index: int) -> float: ...
    def __iter__(self) -> Iterator[float]: ...
    def __len__(self) -> int: ...
    def __eq__(self, other: object) -> bool: ...
    def __hash__(self) -> int: ...
    def __repr__(self) -> str: ...

type Vec3Like = Vec3 | tuple[float, float, float] | list[float]
_F = TypeVar("_F", bound=Callable[..., Any])

class Script:
    """Base class of all scripts. All of these methods are optional.

    In a multiplayer game, scripts of entities with a network component, or beneath one, only run on the server; elsewhere they are
    there, but nothing of them is called. Two things in the class change that:
        shared = ("health", "target")   # these attributes are the same for everybody: game.find("Boss").get_script("Boss").health
        everywhere = True               # it runs on all computers, and asks game.network.is_server before it decides anything
    Shared attributes can be what messages can be, and entities. Only the server should change them; the others get them soon after.
    What the player of an entity does is in self.entity.input. See also @on_server, @on_everybody and @on_owner."""
    entity: Entity
    shared: tuple[str, ...]
    everywhere: bool
    def start(self) -> None:
        """At the start of the game, or when the entity is created. All other scripts exist already."""
    def update(self, dt: float) -> None:
        """In each frame, before things move. dt is the time since the last one, in seconds."""
    def fixed_update(self, dt: float) -> None:
        """Before each step of the physics, always 60 times per second: in some frames never, in others several times. For what pushes
        bodies again and again, such as a hover engine, so that it does the same at any frame rate."""
    def on_collision(self, event: Event) -> None:
        """Something hits the entity's body."""
    def on_collision_end(self, event: Event) -> None: ...
    def on_trigger_enter(self, event: Event) -> None:
        """Something enters the trigger area of the entity, or the entity enters one; event.other is the other of the two."""
    def on_trigger_exit(self, event: Event) -> None: ...
    def on_animation(self, event: Event) -> None:
        """An event of the entity's animation, such as a step; event.text is its name."""
    def on_sound_end(self, event: Event) -> None: ...
    def on_arrive(self, event: Event) -> None:
        """Its navigator is where it should go; or event.text is "unreachable", and it is as near as it can be."""
    def on_click(self, event: Event) -> None:
        """A button was clicked: of this entity, or anywhere beneath it. So one script on a menu can serve all of its
        buttons: if event.name == "Start": game.load_scene("Level1")"""
    def on_change(self, event: Event) -> None:
        """A slider or toggle was moved, on this entity or beneath it: event.entity.ui.value. Or somebody writes in a text field:
        event.entity.ui.text; Enter then calls on_click()."""
    def on_setting(self, event: Event) -> None:
        """The player has changed a setting: event.name, such as "volume" or one of your own. Every script hears of it.
        game.settings[event.name] is the new value; for the keys, the name is "keys"."""
    # Playing together: every script hears of these. See game.network.
    def on_connected(self, event: Event) -> None:
        """This game hosts now, or has joined another one. event.player is the number of its own player."""
    def on_disconnected(self, event: Event) -> None:
        """The connection has ended, or join() did not work. event.text says why, for the player; it is empty after leave()."""
    def on_player_join(self, event: Event) -> None:
        """Somebody else is here now: event.player and event.name."""
    def on_player_leave(self, event: Event) -> None: ...
    def on_message(self, event: Event) -> None:
        """Somebody has used game.network.send(): event.name, event.data, and the number of the sender in event.player, where 0 is the
        server. On the server, check what players say before believing it."""
    def on_load(self) -> None:
        """A saved game was loaded, instead of start(). All attributes have their values again, and timers and listeners go on; only
        what cannot be saved, such as an open file, has to be set again. self.entity and everything else exists already."""
    def on_joint_break(self, event: Event) -> None:
        """Its joint, or one that is connected to it, broke; the component joint is gone now."""
    def on_destroy(self) -> None:
        """The entity has just been removed. Not called when the game stops."""

# Functions of scripts that do their work on another computer of a multiplayer game. They are called like any other, but return None then.
# Arguments can be what messages can be, and entities; code is never sent. Without a connection, they are ordinary functions.
@overload
def on_server(f: _F) -> _F:
    """The server does it, even if a player calls it, whose entity it has to be:
        @on_server
        def buy(self, item): ...                 # check here whether the player can: anything can arrive
    A menu can call game.find("Hero").get_script("Hero").buy("sword")."""
@overload
def on_server(*, anybody: bool = False) -> Callable[[_F], _F]:
    """@on_server(anybody=True): everybody may call it, whoever the entity belongs to. game.network.caller says who it was."""
def on_everybody(f: _F) -> _F:
    """When the server calls it, everybody does it, such as to show an explosion."""
def on_owner(f: _F) -> _F:
    """When the server calls it, only the player does it to whom the entity belongs, such as to shake their camera."""

class Task:
    """Something that takes a while: see game.run() and Entity.change(). It pauses with its script, and ends with it."""
    done: bool
    def stop(self) -> None:
        """What stands behind finally in it is still done."""

class Component:
    """A part of an entity. Changes take effect at once. The properties are those of scene files, in snake_case; one that
    doesn't exist raises an AttributeError. None means the default."""
    def set(self, **properties: Any) -> None:
        """Several at once, which is faster."""
    def to_dict(self) -> dict[str, Any]: ...

class Mesh(Component):
    shape: Literal["Cube", "Sphere", "Cylinder", "Cone", "Plane", "Torus"]
    model: str | None  # file; instead of a shape
    block: dict[str, Any] | None  # a building block instead, such as {"kind": "stairs", "size": (2, 2, 3.5), "steps": 8}; also ramp, arch, wall, outline
    shadows: bool  # whether it casts them; a lampshade that the light should pass through does not

class Material(Component):
    color: Vec3Like
    gradient: bool
    roughness: float
    metallic: float
    emissive: float
    imported: bool  # uses the materials of the model
    color_map: str | None
    normal_map: str | None
    metallic_roughness_map: str | None
    occlusion_map: str | None
    emissive_map: str | None  # the colours in which it glows, times emissive
    tiling: float
    mirror: bool  # shows what is in front of it; for flat things
    opacity: float  # below 1, one sees through
    refraction: float  # how much it bends what is behind: 1 = not, 1.33 = water, 1.5 = glass
    clarity: float  # metres that one can see into it, as with water; 0 = any
    waves: float  # 0 to 1, on the upper side
    pattern: Literal["none", "patches", "veins", "specks"]  # on top, without a texture: dirt, rust, marble. Also on models
    pattern_color: Vec3Like
    pattern_amount: float  # 0 to 1: how much of the surface it covers. Raise it for something that rusts or gets covered with snow
    pattern_size: float  # metres
    pattern_sharpness: float  # 0 to 1, of its edges
    pattern_roughness: float
    pattern_metallic: float
    pattern_height: float  # metres that it seems to stand out; negative = deeper
    pattern_upward: float  # 1 = only where the surface faces up, like snow
    scatter: float  # 0 to 1: light that passes through it, as with skin, wax and leaves
    scatter_color: Vec3Like
    scatter_depth: float  # metres that the light gets
    file: str | None  # a .material file, whose values it takes. Changes of other values are only about this entity

class Light(Component):
    type: Literal["point", "spot", "directional"]
    color: Vec3Like
    intensity: float
    range: float | None
    angle: float | None
    softness: float | None
    shadows: bool
    size: float  # metres, or degrees in the sky for a directional light. Larger: softer shadows, the farther from what casts them

class RigidBody(Component):
    type: Literal["static", "dynamic", "trigger"]
    mass: float
    friction: float
    bounciness: float
    layer: str | None  # see View > Collision Layers
    shape: Literal["mesh", "box", "sphere", "capsule", "cylinder", "hull"] | None  # None: that of the mesh
    shape_size: Vec3Like | None    # parts of the entity's size: (1, 1, 1) = just as large
    shape_offset: Vec3Like | None  # from its middle, also as parts of its size
    shape_axis: Literal["x", "y", "z"] | None  # along which a capsule or cylinder lies
    lock_move: str | None  # directions of the world in which it cannot move, such as "z" or "xz"; "" or None = free
    lock_turn: str | None  # axes around which it cannot turn; "xz" stays upright

class Joint(Component):
    """Connects the entity's body with another one. A door opens by itself with: entity.joint.goal = 90"""
    type: Literal["fixed", "hinge", "slider", "ball", "spring"]
    target: int | Entity | None  # reads as an id; None = the world
    anchor: Vec3Like
    axis: Vec3Like | None
    limited: bool | None
    min: float | None  # degrees or metres from the start
    max: float | None
    motor: Literal["off", "speed", "position"] | None
    speed: float | None
    goal: float | None  # where the motor "position" goes
    force: float | None  # limit of the motor
    friction: float | None
    stiffness: float | None
    damping: float | None
    target_anchor: Vec3Like | None
    length: float | None
    break_force: float
    collide: bool

class Player(Component):
    move_speed: float
    sprint_speed: float
    walk_speed: float
    crouch_speed: float
    acceleration: float
    air_control: float
    jump_height: float
    jump_buffer: float
    coyote_time: float
    crouch_height: float
    step_height: float
    max_slope: float
    push_force: float
    turn_speed: float

class Navigator(Component):
    """Walks by itself, see Entity.go_to(). An enemy that chases: enemy.navigator.target = player"""
    speed: float
    acceleration: float
    turn_speed: float
    stop_distance: float
    target: int | Entity | None  # follows it; reads as an id
    avoid: bool

class Ui(Component):
    """A part of the game's menus and displays, over the picture. It lies within its parent, if that has one too, and
    otherwise on the screen, which is 1080 units high whatever its size. While a button, slider or toggle can be seen, the
    pointer is free and the player's mouse doesn't turn the view.
        label = game.spawn(name="Score", ui={"kind": "text", "text": "0", "anchor": (1, 0), "offset": (-40, 30), "font_size": 48})
        label.ui.text = str(score)"""
    kind: Literal["panel", "text", "image", "button", "slider", "toggle", "bar", "field"]  # field: a text that the player writes
    visible: bool  # with everything in it
    enabled: bool
    order: int  # higher ones are in front, or come later in a column
    anchor: tuple[float, float]  # (0, 0) upper left corner of the parent, (0.5, 0.5) centre, (1, 1) lower right corner
    offset: tuple[float, float]  # units to the right and down from there
    size: tuple[float, float]  # 0 = as large as its contents
    stretch: tuple[float, float]  # added to it: this part of the parent's size; along a column or row, a share of what is left
    layout: Literal["free", "column", "row"]  # of those within it
    gap: float
    padding: float
    color: Vec3Like
    opacity: float
    radius: float  # of the corners
    text: str
    text_color: Vec3Like
    font_size: float
    font: str | None  # a .ttf or .otf file; None = the font of the engine
    scroll: bool | None  # panels: if there is more in it than fits, players can scroll
    scrolled: float | None  # how far, in units; a very large number means the end
    align: Literal["left", "center", "right"]
    image: str | None  # file
    value: float | None  # of sliders and bars; of toggles, 1 = on
    min: float | None
    max: float | None
    step: float | None  # 0 = any value
    fill_color: Vec3Like | None
    setting: str | None  # shows and changes this setting by itself; also "key:Jump/Space", "defaults" and "close"

class Particles(Component):
    """Sends out fire, smoke, sparks and the like, along its +Y. Setting the effect sets everything else to what suits it.
        game.spawn(name="Smoke", position=(0, 1, 0), particles={"effect": "smoke", "rate": 20})
    For something short, such as a hit, use Entity.burst()."""
    effect: Literal["fire", "smoke", "sparks"]
    active: bool  # sends some out; those that are there live on
    rate: float  # per second
    burst: int  # so many at once when it becomes active
    duration: float  # seconds after which it stops; 0 = never
    warm: bool  # starts as if it had been running for a while
    lifetime: float
    variation: float  # 0 to 1: how much lifetimes, speeds and sizes differ
    area: Vec3Like  # metres: the box in which they start
    speed: float
    spread: float  # degrees: the whole angle of the cone; 360 = in all directions
    gravity: float  # 1 = falls like everything else, negative = rises
    drag: float
    turbulence: float
    hit: Literal["nothing", "bounce", "stick", "vanish"]  # when they hit something that is in the picture
    bounce: float  # 0 to 1: how much of their speed they keep
    size: float
    end_size: float
    stretch: float  # seconds: as long as the way they go in this time
    spin: float
    color: Vec3Like  # at first
    end_color: Vec3Like  # at last
    opacity: float
    fade_in: float  # part of the life
    brightness: float
    additive: bool  # shines, like fire; otherwise it covers what is behind it, like smoke
    lit: bool  # by the lights of the scene
    detail: float  # 0 = smooth and round, 1 = ragged
    attached: bool  # the particles move along with the entity
    texture: str  # file

class Terrain(Component):
    """Hills and plains with several materials. Its ground can be changed with Entity.shape_ground()."""
    tiles: int  # along each side; one has 64 heights along its side. Another number keeps the middle
    spacing: float  # metres between two heights
    layers: list[dict]  # name, color, colorMap, normalMap, metallicRoughnessMap, size, roughness, metallic, variation
    plants: list[dict]  # name, kind, model, layer, amount, height, variation, color, tipColor, maxSlope, patches, wind, distance, trunk, seed

class Decal(Component):
    """Puts the material of the entity onto the surfaces within its box: dirt, signs, bullet holes. +Z points away from the surface: place it at a
    point of the surface and turn it with look_at(point + normal, model=True). Its scale is width, height and depth of the box in metres. If its
    parent moves, it only covers that."""
    opacity: float
    angle: float  # degrees; surfaces that are turned away further are not covered
    distance: float  # metres from which on it is not seen; 0 = never
    order: int  # higher ones cover lower ones
    moving: bool  # also covers whatever moves through its box

class Area(Component):
    """What is beneath the entity is only in the scene while the camera or a player is near. See Entity.area_loaded."""
    distance: float  # metres from the outermost things in it

class Camera(Component):
    mode: Literal["fixed", "follow", "firstPerson", "thirdPerson"]
    target: int | Entity | None  # reads as an id, see game.entity()
    offset: Vec3Like | None
    distance: float | None
    avoid_walls: bool | None
    focus: int | Entity | None  # third person: the view turns by itself so that this stays in sight, such as an enemy that is locked on; None = the player turns it
    sensitivity: float | None
    invert_x: bool | None
    invert_y: bool | None
    fov: float
    near: float
    far: float
    orthographic: float  # without perspective: so many metres from top to bottom; 0 = with
    picture: str  # draws into this instead of showing the game; "camera:<name>" is then used like an image file
    picture_width: int | None
    picture_height: int | None
    picture_rate: float | None  # times per second; 0 = in each frame
    automatic: bool
    start_time: float
    duration: float
    blend: float

class Animation(Component):
    """Usually, play() and set_parameter() of the entity are enough."""
    clip: str | None
    speed: float | None
    loop: bool | None
    preset: str | None
    clip_files: list[str] | None
    root_motion: bool | None
    parameters: list[dict[str, Any]] | None
    layers: list[dict[str, Any]] | None
    events: list[dict[str, Any]] | None
    ik: list[dict[str, Any]] | None
    morphs: dict[str, float] | None

class Attachment(Component):
    bone: str

class Sound(Component):
    file: str
    start: Literal["game", "collision", "enter", "animation", "code"]
    event: str | None
    volume: float
    pitch: float
    loop: bool
    group: str
    spatial: bool
    full_distance: float | None
    range: float | None

class Listener(Component): ...

class NetworkObject(Component):
    """The entity is the same for everybody in a multiplayer game: the server decides about it, and the others see it move and change.
        game.spawn("Sphere", (0, 5, 0), network={})   # on the server
    Entities with this component that a script on the server creates or destroys come and go everywhere, with all that is beneath them.
    One can belong to a player: network={"owner": event.player} in on_player_join(). A character with a player component then goes where that
    player wants, without delay on their screen, and a camera beneath it or that follows it is theirs."""
    movement: bool
    animation: bool
    owner: int | None
    """The number of a player; 0 = the server."""
    stays: bool | None
    """When its player leaves, it belongs to the server again. Otherwise it is destroyed, after on_player_leave()."""

class Scripts(Component):
    files: list[dict[str, Any]]

class Entity:
    """Something in the world. Can be kept: once it is gone, it is false in conditions, has default values and does nothing."""
    @property
    def id(self) -> int: ...
    @property
    def exists(self) -> bool: ...
    name: str
    # What it is, such as ("enemy", "flying"), for game.tagged().
    @property
    def tags(self) -> tuple[str, ...]: ...
    @tags.setter
    def tags(self, value: Iterable[str]) -> None: ...
    def has_tag(self, tag: str) -> bool: ...
    def add_tag(self, tag: str) -> None: ...
    def remove_tag(self, tag: str) -> None: ...
    # In the world. Setting the position of a body puts it there at once; use velocity to let it collide on the way.
    @property
    def position(self) -> Vec3: ...
    @position.setter
    def position(self, value: Vec3Like) -> None: ...
    @property
    def rotation(self) -> Vec3:
        """Degrees around X, Y and Z. To turn something, rotate() and look_at() are easier."""
    @rotation.setter
    def rotation(self, value: Vec3Like) -> None: ...
    @property
    def scale(self) -> Vec3: ...
    @scale.setter
    def scale(self, value: Vec3Like) -> None: ...
    # Relative to the parent.
    @property
    def local_position(self) -> Vec3: ...
    @local_position.setter
    def local_position(self, value: Vec3Like) -> None: ...
    @property
    def local_rotation(self) -> Vec3: ...
    @local_rotation.setter
    def local_rotation(self, value: Vec3Like) -> None: ...
    @property
    def local_scale(self) -> Vec3: ...
    @local_scale.setter
    def local_scale(self, value: Vec3Like) -> None: ...
    @property
    def forward(self) -> Vec3:
        """-Z: where lights shine and cameras look. Models look the other way."""
    @property
    def right(self) -> Vec3: ...
    @property
    def up(self) -> Vec3: ...
    def rotate(self, axis: Vec3Like, degrees: float) -> None:
        """Around an axis of the world."""
    def look_at(self, point: Vec3Like, model: bool = False) -> None:
        """Turns -Z there or, for models, +Z."""

    # Over time. They begin at once and go on by themselves; with yield in front, a function waits until they are done.
    # ease: "linear", "smooth" (slowly at both ends), "in" (slowly at first) or "out" (slowly at last).
    def change(self, property: str, to: Any, seconds: float = 1, ease: Literal["linear", "smooth", "in", "out"] = "smooth") -> Task:
        """Any number, vector or colour bit by bit: change("light.intensity", 0, seconds=2), change("ui.opacity", 1, 0.3),
        change("material.color", (1, 0, 0)). Another change of the same property takes over."""
    def move_to(self, position: Vec3Like, seconds: float = 1, ease: Literal["linear", "smooth", "in", "out"] = "smooth") -> Task:
        """Through everything that is in the way; go_to() walks."""
    def turn_to(self, degrees: Vec3Like, seconds: float = 1, ease: Literal["linear", "smooth", "in", "out"] = "smooth") -> Task:
        """The shortest way to this rotation."""

    @property
    def parent(self) -> Entity | None: ...
    @parent.setter
    def parent(self, value: Entity | None) -> None:
        """Stays where it is in the world."""
    @property
    def children(self) -> list[Entity]: ...

    # Components, or None. Assign a dict to add or replace one, None to remove it:
    # entity.light = {"color": (1, 0.5, 0), "intensity": 20}
    mesh: Mesh | None
    material: Material | None
    light: Light | None
    rigid_body: RigidBody | None
    joint: Joint | None
    player: Player | None
    navigator: Navigator | None
    ui: Ui | None
    particles: Particles | None
    terrain: Terrain | None
    area: Area | None
    decal: Decal | None
    camera: Camera | None
    animation: Animation | None
    attachment: Attachment | None
    sound: Sound | None
    listener: Listener | None
    scripts: Scripts | None
    network: NetworkObject | None

    # Physics, for dynamic bodies.
    @property
    def velocity(self) -> Vec3: ...
    @velocity.setter
    def velocity(self, value: Vec3Like) -> None: ...
    @property
    def angular_velocity(self) -> Vec3:
        """Radians per second."""
    @angular_velocity.setter
    def angular_velocity(self, value: Vec3Like) -> None: ...
    @property
    def grounded(self) -> bool:
        """Whether the body stands on something."""
    @property
    def crouching(self) -> bool: ...
    def apply_force(self, newtons: Vec3Like) -> None:
        """For this frame; call it in each update()."""
    def apply_impulse(self, newton_seconds: Vec3Like, point: Vec3Like | None = None) -> None: ...
    @property
    def joint_position(self) -> float:
        """Of its joint: degrees or metres from where it started; of springs, the length."""

    # Walking by itself, with a navigator.
    def go_to(self, goal: Vec3Like) -> bool:
        """To a place on the ground, or above it. False if there is no way; then it goes as near as it can. See on_arrive()."""
    def stop(self) -> None:
        """Stands still, and no longer follows anybody."""
    @property
    def navigating(self) -> bool:
        """Whether it is on its way."""

    def burst(self, count: int, everybody: bool | None = None) -> None:
        """So many particles at once, also if its emitter is not active. They live on if the entity is destroyed.
        everybody: in a multiplayer game, the server's burst is seen by all; so it is by default in scripts that only the server runs."""

    # Of a terrain.
    def ground_height(self, point: Vec3Like) -> float | None:
        """How high the ground is above or below this point; None beside the terrain."""
    def ground_layer(self, point: Vec3Like) -> str:
        """The name of the material there, such as for the sound of footsteps; "" beside the terrain."""
    def shape_ground(self, op: Literal["raise", "smooth", "flatten", "roughen", "paint", "landscape", "cover", "height_map"], *, everybody: bool | None = None, **values: Any) -> None:
        """Changes the ground during the game, for whoever stands on it, too:
            land.shape_ground("raise", at=self.position, radius=3, strength=-1)  # a crater, 1 m deep
            land.shape_ground("flatten", path=[(0, 0), (20, 10)], radius=4)  # a way
            land.shape_ground("paint", at=(5, 8), radius=2, layer="Earth", strength=0.5)
        at: (x, z) or a Vec3; path: several of them. falloff: 0 to 1, the part of the radius over which it fades out. height: for flatten, in the world.
        landscape: seed, height, hills, roughness, ridges, erosion, flat. cover: layer, slope=(from, to), heights=(from, to), patches.
        everybody: as for burst(); those who join later get all the changes, too."""

    # Animation.
    def play(self, state: str, fade: float = 0.2, layer: int = 0) -> bool:
        """A state or clip. False if there is neither."""
    def playing(self, layer: int = 0) -> str:
        """The name of the state or clip."""
    def set_parameter(self, name: str, value: float) -> bool: ...
    def parameter(self, name: str) -> float: ...
    def bone_position(self, bone: str) -> Vec3: ...

    # Its sound component.
    def play_sound(self, everybody: bool | None = None) -> bool:
        """everybody: as for burst()."""
    def stop_sound(self, fade: float = 0.05, everybody: bool | None = None) -> None: ...
    @property
    def sound_playing(self) -> bool: ...

    def get_script(self, name: str = "") -> Any:
        """The running script whose class has this name, or the first one; None if there is none."""
    @property
    def area_loaded(self) -> bool:
        """For an entity with an area: whether what is in it is in the scene now. game.find() and children only know what is there."""

    # In a multiplayer game.
    @property
    def owner(self) -> int:
        """The number of the player that it belongs to, or that something above it does; 0 = the server. Set it with network.owner."""
    @property
    def mine(self) -> bool:
        """Whether it belongs to the player at this computer. Without a connection, everything does."""
    @property
    def input(self) -> Input:
        """What its player does with keys, mouse and gamepad: if self.entity.input.pressed("Fire"). On the server, it works for all players;
        elsewhere only for the own one. Without a connection, it is the same as oryn.input."""

    def destroy(self) -> None:
        """With everything beneath it."""
    def __bool__(self) -> bool: ...
    def __eq__(self, other: object) -> bool: ...
    def __hash__(self) -> int: ...
    def __repr__(self) -> str: ...

class Event:
    @property
    def type(self) -> str:
        """Such as "collisionBegin", see Game.on()."""
    @property
    def time(self) -> float: ...
    @property
    def entity(self) -> Entity | None:
        """In methods of scripts, the script's own entity."""
    @property
    def other(self) -> Entity | None:
        """What it touches. None for the floor, or if it is gone."""
    @property
    def name(self) -> str: ...
    @property
    def other_name(self) -> str: ...
    @property
    def point(self) -> Vec3:
        """Where a collision was."""
    @property
    def normal(self) -> Vec3:
        """Direction of a collision, from entity to other."""
    @property
    def speed(self) -> float:
        """Of a collision, in m/s."""
    @property
    def text(self) -> str:
        """Name of an animation event, file of a sound, or a message."""
    @property
    def player(self) -> int:
        """The number of the player who joined or left, whose name is `name`, or who sent the message; 0 = the server."""
    @property
    def data(self) -> Any:
        """What was sent with a message. Three numbers become a Vec3, tuples a list."""

class Hit:
    @property
    def entity(self) -> Entity | None:
        """None for the floor."""
    @property
    def point(self) -> Vec3: ...
    @property
    def normal(self) -> Vec3: ...
    @property
    def distance(self) -> float: ...

type EventType = Literal["collisionBegin", "collisionEnd", "triggerEnter", "triggerExit", "created", "destroyed",
                         "animation", "soundStart", "soundEnd", "jointBreak", "arrive", "click", "change", "setting", "log", "error",
                         "connected", "disconnected", "playerJoin", "playerLeave", "message"]

class SavedGame:
    name: str
    scene: str  # such as "Level1"
    date: float  # as in time.time()
    time: float  # of the game, in seconds

class Environment:
    """The sky, the light and the air of the scene, as under Environment in the editor. Changes last until the game ends. In a multiplayer game,
    those of the server are seen by all, except for `sky`."""
    day_night: bool  # a sky with sun, clouds and stars by the time of day
    time: float  # hours, 0 to 24; larger ones start again
    day_length: float  # minutes that a whole day takes; 0 = the time stands still
    clouds: float  # 0 to 1
    sky: str  # a picture of the sky instead; "" = none
    sky_brightness: float
    sky_rotation: float  # degrees
    ambient: float
    background: Vec3Like
    fog: float  # density per metre; 0 = none
    fog_color: Vec3Like
    fog_height: float
    fog_base: float
    fog_light: float
    wind: float  # m/s
    wind_direction: float  # degrees
    gravity: float
    exposure: float
    contrast: float
    saturation: float
    tone_mapping: Literal["none", "neutral", "filmic"]
    bloom: float
    occlusion: float
    reflections: float
    shadow_distance: float

class Settings:
    """What the player can set, kept for each of them, apart from saved games. View > Game Settings says which ones players can change
    and what they are at first. The engine sees to its own: fullscreen, resolution, vsync, fps_limit, volume, volume:Music (and so on for
    each group of sounds), sensitivity, invert_x, invert_y and vibration. Those of the display only take effect in the finished game."""
    def __getitem__(self, name: str) -> Any:
        """game.settings["difficulty"]: a bool, a number or one of the options."""
    def __setitem__(self, name: str, value: bool | float | str) -> None:
        """A ValueError if players cannot change it in this project, or not to this. Numbers are brought into their range."""
    def __contains__(self, name: str) -> bool: ...
    def names(self) -> list[str]: ...
    def can_change(self, name: str) -> bool:
        """Also with "keys"."""
    def options(self, name: str) -> list[str]:
        """What it can be; empty for numbers and for what is on or off."""
    def text(self, name: str) -> str:
        """The value for people, such as "80 %" or "On"."""
    def reset(self) -> None:
        """Everything as it was at first, also the keys."""
    def key(self, binding: str) -> str:
        """The key that the player uses now, by its action and its key in the input mapping: key("Jump/Space")"""
    def set_key(self, binding: str, key: str) -> None:
        """set_key("Jump/Space", "F"). An action that uses this key already gets the old one."""

class NetworkPlayer:
    @property
    def id(self) -> int: ...
    @property
    def name(self) -> str: ...
    @property
    def ping(self) -> int:
        """Milliseconds to the server and back. The server knows those of everybody, the others only their own; otherwise -1."""

class Network:
    """Playing together, if it is on in View > Project. The connection stays when the scene changes."""
    def host(self, name: str = "") -> None:
        """Others can join this game from now on. `name` is that of the player. A RuntimeError says why it is not possible."""
    def join(self, address: str, name: str = "") -> None:
        """Joins the game at an address such as "192.168.1.20" or "example.com:7777". on_connected() or on_disconnected() follows."""
    def leave(self) -> None: ...
    def send(self, name: str, data: Any = None, to: int = 0, fast: bool = False) -> None:
        """Calls on_message() in all scripts elsewhere, not here. Players can only tell the server; the server tells everybody, or the player
        `to`. data can be numbers, texts, bools, Vec3, and lists and dicts of them. fast: may get lost or come late, which is right for what is
        soon out of date: send("position", self.entity.position, fast=True). Does nothing without a connection."""
    @property
    def state(self) -> Literal["off", "hosting", "joining", "joined"]: ...
    @property
    def is_server(self) -> bool:
        """Whether this computer decides what happens: while hosting, on a dedicated server, and in a game that nobody else is in."""
    @property
    def is_dedicated(self) -> bool:
        """A server on which nobody plays: started with --server."""
    open: bool
    """On the server: whether others can join. For whoever tries while it is False, on_disconnected() has the text
    "The server lets nobody in at the moment". True again after leave()."""
    def remove(self, player: int) -> None:
        """On the server: ends the connection of a player."""
    @property
    def caller(self) -> int:
        """In a function with @on_server: the number of the player who has called it; 0 = the server itself."""
    @property
    def me(self) -> int:
        """The number of the player at this computer; 0 without a connection and on a dedicated server."""
    @property
    def players(self) -> list[NetworkPlayer]:
        """Everybody, with this one."""

class Game:
    @property
    def time(self) -> float:
        """Seconds since the start of the game."""
    @property
    def delta_time(self) -> float: ...
    time_scale: float
    """How fast time passes: 1 = normal, 0.5 = slow motion, 0 = everything stands still, such as behind a menu. update() is
    still called then, with dt = 0, and the user interface still works."""
    def click(self, element: Entity) -> bool:
        """As if the player had clicked this button or toggle. False if it cannot be clicked at the moment."""
    @property
    def entities(self) -> list[Entity]: ...
    def find(self, name: str) -> Entity | None: ...
    def entity(self, id: int) -> Entity | None: ...
    def spawn(self, shape: str | None = None, position: Vec3Like = (0, 0, 0), *, rotation: Vec3Like = (0, 0, 0),
              scale: Vec3Like | float = 1, name: str = "", parent: Entity | None = None, **components: dict[str, Any] | None) -> Entity:
        """Creates an entity. With a shape such as "Sphere", it is a dynamic body unless rigid_body is given.
        spawn("Sphere", (0, 5, 0), scale=0.5, material={"color": (1, 0, 0)}, light={"intensity": 5})"""
    def place(self, prefab: str, position: Vec3Like = (0, 0, 0), rotation: Vec3Like | None = None) -> Entity:
        """A copy of a .prefab file with everything beneath it. The file is named relative to the script, like sounds.
        place("../prefabs/crate.prefab", (0, 5, 0))"""
    def clone(self, entity: Entity) -> Entity | None:
        """With everything beneath it, at the same place."""
    def after(self, seconds: float, function: Callable[[], Any]) -> int:
        """Calls it once, later. Returns a number for cancel()."""
    def every(self, seconds: float, function: Callable[[], Any]) -> int: ...
    def cancel(self, timer: int) -> None: ...
    def on(self, type: EventType, function: Callable[[Event], Any], entity: Entity | None = None) -> int:
        """Calls it for all such events, or only for those of one entity. Returns a number for off(). Ends by itself when that
        entity is destroyed, or the one whose script the function is a method of."""
    def off(self, listener: int) -> None: ...
    def run(self, steps: Generator[Any, None, None]) -> Task:
        """Begins a function with yield in it: self.opening = game.run(self.open()); later self.opening.stop().
        yield 2 goes on in 2 seconds of the game's time, yield in the next frame, yield some_function as soon as that returns true,
        yield game.run(...) or yield self.other() when that is done. Saved games keep what change() does, but not where a function waits."""
    def tagged(self, tag: str, near: Vec3Like | None = None, radius: float | None = None) -> list[Entity]:
        """All with this tag. With near, the nearest first, by their positions: game.tagged("enemy", self.entity.position, 10)"""
    def raycast(self, origin: Vec3Like, direction: Vec3Like, distance: float = 1000, ignored: Entity | None = None,
                layers: list[str] | None = None) -> Hit | None:
        """The first body on the way. Only in the given collision layers, if any."""
    def sweep(self, origin: Vec3Like, direction: Vec3Like, distance: float = 1000, radius: float = 0.5, box: Vec3Like | None = None,
              rotation: Vec3Like = (0, 0, 0), ignored: Entity | None = None, layers: list[str] | None = None) -> Hit | None:
        """Like raycast(), but with a ball, or a box of this size, that moves along there: whether something fits through, or what a sword
        hits. hit.distance is how far it gets; 0 if something is there at once."""
    def overlap(self, at: Vec3Like, radius: float = 0.5, box: Vec3Like | None = None, rotation: Vec3Like = (0, 0, 0),
                ignored: Entity | None = None, layers: list[str] | None = None) -> list[Entity]:
        """All whose bodies are in or at a ball, or a box of this size, such as what an explosion reaches. Neither triggers nor the floor."""
    # To find errors: over the world in the editor, never in a finished game. seconds=0: only in this frame.
    def draw_line(self, start: Vec3Like, end: Vec3Like, color: Vec3Like = (1, 0.9, 0.1), seconds: float = 0) -> None: ...
    def draw_sphere(self, center: Vec3Like, radius: float = 0.5, color: Vec3Like = (1, 0.9, 0.1), seconds: float = 0) -> None: ...
    def draw_box(self, center: Vec3Like, size: Vec3Like = (1, 1, 1), rotation: Vec3Like = (0, 0, 0), color: Vec3Like = (1, 0.9, 0.1),
                 seconds: float = 0) -> None: ...
    def draw_text(self, at: Vec3Like, text: object, color: Vec3Like = (1, 1, 1), seconds: float = 0) -> None: ...
    def translate(self, text: object) -> str:
        """What a text is called in the language of the player, from the table of the project; the text itself if it isn't in there. Menus do
        this by themselves with whole texts, so this is for texts that are put together:
            label.ui.text = game.translate("Points: {}").format(points)"""
    @property
    def language(self) -> str: ...  # that is shown, as it is called in the table; "" without one
    def noise(self, x: float, y: float = 0, seed: int = 0, octaves: int = 1) -> float:
        """A smooth random number, about -1 to 1, that is always the same at the same place: for lamps that flicker, hands that shake, and levels
        that a script builds. It changes a lot over a distance of 1; more octaves add finer details:
            self.entity.light.intensity = 4 + 2 * game.noise(game.time * 5)"""
    # The ground that characters can walk on: see View > Walkable Ground.
    def find_path(self, start: Vec3Like, end: Vec3Like) -> list[Vec3]:
        """The corners of the way; empty if there is none."""
    def nearest_walkable(self, point: Vec3Like) -> Vec3 | None:
        """Within 4 metres."""
    def random_walkable(self, around: Vec3Like, radius: float) -> Vec3 | None:
        """A place that can be reached from there, to wander about: self.entity.go_to(game.random_walkable(self.entity.position, 10))"""
    def play_sound(self, file: str, volume: float = 1, pitch: float = 1, loop: bool = False, group: str = "Effects",
                   position: Vec3Like | None = None, full_distance: float = 2, range: float = 30, everybody: bool | None = None) -> int:
        """Without a position, it is heard everywhere in the scene. Returns a number for stop_sound(), or 0. everybody: as for Entity.burst()."""
    def stop_sound(self, sound: int, fade: float = 0.05) -> None: ...
    def set_volume(self, group: str, volume: float, fade: float = 0) -> bool:
        """Of a group such as "Music", or of everything with "Master"."""
    def volume(self, group: str) -> float: ...
    def view_camera(self, camera: Entity | None, blend: float = -1) -> None:
        """None to follow the start times of the cameras again."""
    def turn_view(self, direction: Vec3Like) -> None:
        """Where the player looks from now on, as if the mouse had turned the view: game.turn_view(-door.forward). In first and third person."""
    @property
    def scene(self) -> str:
        """The name of the current scene, such as "Level1"."""
    def load_scene(self, file: str) -> None:
        """Goes on in another scene after this frame: load_scene("Level2") for one in the same folder as the current one. Nothing of
        the current scene stays, and its scripts end without on_destroy(). In a multiplayer game, only the server can do it, and takes everybody along."""
    data: dict[Any, Any]
    """For whatever belongs to the whole game, such as the score: it stays when another scene is loaded (except for entities), and
    is a part of saved games. game.data["coins"] = game.data.get("coins", 0) + 1"""
    def save_game(self, name: str) -> None:
        """Saves everything as it is at the end of this frame, under a name such as "Slot 1". Attributes of scripts can be simple
        values, lists, dicts, sets, entities, other scripts, objects of classes in script files, and methods. Timers and listeners are
        saved if they call a method, such as self.explode, but not with a lambda. What is left out is logged."""
    def load_game(self, name: str) -> bool:
        """Goes on in a saved game after this frame; scripts can react in on_load(). False if there is none with this name."""
    @property
    def saved_games(self) -> list[SavedGame]:
        """The latest first: for a menu, or to continue with game.saved_games[0].name"""
    def delete_saved_game(self, name: str) -> bool: ...
    @property
    def settings(self) -> Settings:
        """Volumes, keys and more, as the player wants them."""
    @property
    def network(self) -> Network:
        """Playing together with others."""
    @property
    def environment(self) -> Environment: ...
    def quit(self) -> None:
        """Ends the program, or play mode in the editor."""
    def log(self, text: str) -> None: ...

class Input:
    """The actions of View > Input Mapping: Move, Look, Jump, Sprint, Crouch, Walk and your own."""
    def held(self, action: str) -> bool: ...
    def pressed(self, action: str) -> bool:
        """Only in the frame in which it goes down."""
    def released(self, action: str) -> bool: ...
    @property
    def aim(self) -> Vec3:
        """The direction in which the player looks, of length 1."""
    def value(self, action: str) -> tuple[float, float]:
        """-1 to 1 to the right and forward; the second is 0 for buttons and axes."""
    def motion(self, action: str) -> tuple[float, float]:
        """What the mouse has moved in this frame."""
    def vibrate(self, strong: float = 0.5, weak: float = 0.5, seconds: float = 0.2) -> None:
        """The gamepad shakes, from 0 to 1 with its heavy and its light motor. Not if the player has turned the setting vibration off.
        entity.input.vibrate() does so only on the computer whose player the entity belongs to."""

game: Game
input: Input
