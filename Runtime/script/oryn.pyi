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
- Do not wait or sleep: the game waits, too. Use game.after() instead.
"""

from collections.abc import Callable, Iterator
from typing import Any, Literal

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

class Script:
    """Base class of all scripts. All of these methods are optional."""
    entity: Entity
    def start(self) -> None:
        """At the start of the game, or when the entity is created. All other scripts exist already."""
    def update(self, dt: float) -> None:
        """In each frame, before things move. dt is the time since the last one, in seconds."""
    def on_collision(self, event: Event) -> None:
        """Something hits the entity's body."""
    def on_collision_end(self, event: Event) -> None: ...
    def on_trigger_enter(self, event: Event) -> None:
        """Something enters the trigger area of the entity, or the entity enters one; event.other is the other of the two."""
    def on_trigger_exit(self, event: Event) -> None: ...
    def on_animation(self, event: Event) -> None:
        """An event of the entity's animation, such as a step; event.text is its name."""
    def on_sound_end(self, event: Event) -> None: ...
    def on_destroy(self) -> None:
        """The entity has just been removed. Not called when the game stops."""

class Component:
    """A part of an entity. Changes take effect at once. The properties are those of scene files, in snake_case; one that
    doesn't exist raises an AttributeError. None means the default."""
    def set(self, **properties: Any) -> None:
        """Several at once, which is faster."""
    def to_dict(self) -> dict[str, Any]: ...

class Mesh(Component):
    shape: Literal["Cube", "Sphere", "Cylinder", "Cone", "Plane", "Torus"]
    model: str | None  # file; instead of a shape

class Material(Component):
    color: Vec3Like
    gradient: bool
    roughness: float
    metallic: float
    emissive: float
    imported: bool | None  # uses the materials of the model
    color_map: str | None
    normal_map: str | None
    metallic_roughness_map: str | None
    tiling: float | None

class Light(Component):
    type: Literal["point", "spot", "directional"]
    color: Vec3Like
    intensity: float
    range: float | None
    angle: float | None
    softness: float | None
    shadows: bool

class RigidBody(Component):
    type: Literal["static", "dynamic", "trigger"]
    mass: float
    friction: float
    bounciness: float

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

class Camera(Component):
    mode: Literal["fixed", "follow", "firstPerson", "thirdPerson"]
    target: int | Entity | None  # reads as an id, see game.entity()
    offset: Vec3Like | None
    distance: float | None
    avoid_walls: bool | None
    sensitivity: float | None
    invert_x: bool | None
    invert_y: bool | None
    fov: float
    near: float
    far: float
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

class Scripts(Component):
    files: list[dict[str, Any]]

class Entity:
    """Something in the world. Can be kept: once it is gone, it is false in conditions, has default values and does nothing."""
    @property
    def id(self) -> int: ...
    @property
    def exists(self) -> bool: ...
    name: str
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
    player: Player | None
    camera: Camera | None
    animation: Animation | None
    attachment: Attachment | None
    sound: Sound | None
    listener: Listener | None
    scripts: Scripts | None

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

    # Animation.
    def play(self, state: str, fade: float = 0.2, layer: int = 0) -> bool:
        """A state or clip. False if there is neither."""
    def playing(self, layer: int = 0) -> str:
        """The name of the state or clip."""
    def set_parameter(self, name: str, value: float) -> bool: ...
    def parameter(self, name: str) -> float: ...
    def bone_position(self, bone: str) -> Vec3: ...

    # Its sound component.
    def play_sound(self) -> bool: ...
    def stop_sound(self, fade: float = 0.05) -> None: ...
    @property
    def sound_playing(self) -> bool: ...

    def get_script(self, name: str = "") -> Any:
        """The running script whose class has this name, or the first one; None if there is none."""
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
                         "animation", "soundStart", "soundEnd", "log", "error"]

class Game:
    @property
    def time(self) -> float:
        """Seconds since the start of the game."""
    @property
    def delta_time(self) -> float: ...
    @property
    def entities(self) -> list[Entity]: ...
    def find(self, name: str) -> Entity | None: ...
    def entity(self, id: int) -> Entity | None: ...
    def spawn(self, shape: str | None = None, position: Vec3Like = (0, 0, 0), *, rotation: Vec3Like = (0, 0, 0),
              scale: Vec3Like | float = 1, name: str = "", parent: Entity | None = None, **components: dict[str, Any] | None) -> Entity:
        """Creates an entity. With a shape such as "Sphere", it is a dynamic body unless rigid_body is given.
        spawn("Sphere", (0, 5, 0), scale=0.5, material={"color": (1, 0, 0)}, light={"intensity": 5})"""
    def clone(self, entity: Entity) -> Entity | None:
        """With everything beneath it, at the same place."""
    def after(self, seconds: float, function: Callable[[], Any]) -> int:
        """Calls it once, later. Returns a number for cancel()."""
    def every(self, seconds: float, function: Callable[[], Any]) -> int: ...
    def cancel(self, timer: int) -> None: ...
    def on(self, type: EventType, function: Callable[[Event], Any], entity: Entity | None = None) -> None:
        """Calls it for all such events, or only for those of one entity."""
    def raycast(self, origin: Vec3Like, direction: Vec3Like, distance: float = 1000, ignored: Entity | None = None) -> Hit | None:
        """The first body on the way."""
    def play_sound(self, file: str, volume: float = 1, pitch: float = 1, loop: bool = False, group: str = "Effects",
                   position: Vec3Like | None = None, full_distance: float = 2, range: float = 30) -> int:
        """Without a position, it is heard everywhere. Returns a number for stop_sound(), or 0."""
    def stop_sound(self, sound: int, fade: float = 0.05) -> None: ...
    def set_volume(self, group: str, volume: float, fade: float = 0) -> bool:
        """Of a group such as "Music", or of everything with "Master"."""
    def volume(self, group: str) -> float: ...
    def view_camera(self, camera: Entity | None, blend: float = -1) -> None:
        """None to follow the start times of the cameras again."""
    @property
    def scene(self) -> str:
        """The name of the current scene, such as "Level1"."""
    def load_scene(self, file: str) -> None:
        """Goes on in another scene after this frame: load_scene("Level2") for one in the same folder as the current one. Nothing of
        the current scene stays, and its scripts end without on_destroy()."""
    def quit(self) -> None:
        """Ends the program, or play mode in the editor."""
    def log(self, text: str) -> None: ...

class Input:
    """The actions of View > Input Mapping: Move, Look, Jump, Sprint, Crouch, Walk and your own."""
    def held(self, action: str) -> bool: ...
    def pressed(self, action: str) -> bool:
        """Only in the frame in which it goes down."""
    def released(self, action: str) -> bool: ...
    def value(self, action: str) -> tuple[float, float]:
        """-1 to 1 to the right and forward; the second is 0 for buttons and axes."""
    def motion(self, action: str) -> tuple[float, float]:
        """What the mouse has moved in this frame."""

game: Game
input: Input
