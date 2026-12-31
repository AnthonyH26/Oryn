#include "script/Graph.h"

#include "assets/JsonText.h"
#include "scene/SceneJson.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <format>
#include <functional>
#include <set>
#include <stdexcept>
#include <utility>

namespace graph {
namespace {

constexpr const char* kTypes[] = {"flow", "number", "bool", "text", "vector", "entity", "any", "word", "code"};

// ---- What there is ----
//
// Pins: "name:type=default{choice|choice}", with ! behind the type if it cannot be linked, separated by commas. Outputs: "name:type=code".
// Code of actions: lines of Python, in which {input} is replaced; if it has outputs, one of them sets $. Of values: an expression.
// Code of events: "method", or "method: condition". Methods get `event`, except for update, which gets `dt`.

struct Row {
    char        sort;  // e, a, v
    const char *id, *title, *in, *out, *code, *help;
};

const std::pair<const char*, std::vector<Row>> kTable[] = {
    {"Events", {
        {'e', "start", "When the game starts", "", "", "start", "Also when the object is created during the game"},
        {'e', "update", "In each frame", "", "seconds:number=dt", "update", "Many times per second. Multiply speeds by the seconds since the last time"},
        {'e', "fixed_update", "In each physics step", "", "seconds:number=dt", "fixed_update", "Always 60 times per second. For what pushes bodies again and again, with Force"},
        {'e', "every", "Every few seconds", "seconds:number!=1", "", "", "Again and again, first after this time"},
        {'e', "pressed", "When a key goes down", "action:text!=Jump", "", "update: self.entity.input.pressed({action})", "An action of View > Input Mapping, such as Jump"},
        {'e', "held", "While a key is held", "action:text!=Jump", "seconds:number=dt", "update: self.entity.input.held({action})", "In each frame, as long as an action of View > Input Mapping is held"},
        {'e', "released", "When a key goes up", "action:text!=Jump", "", "update: self.entity.input.released({action})", "An action of View > Input Mapping"},
        {'e', "enter", "When something enters", "only:text!", "other:entity=event.other", "on_trigger_enter: event.other_name == {only}", "The area of the object, whose body has to be a trigger. Only: the name of what counts; empty = everything"},
        {'e', "exit", "When something leaves", "only:text!", "other:entity=event.other", "on_trigger_exit: event.other_name == {only}", "The area of the object"},
        {'e', "collision", "When something hits it", "only:text!", "other:entity=event.other, speed:number=event.speed, point:vector=event.point", "on_collision: event.other_name == {only}", "Its body touches another one"},
        {'e', "click", "When a button is clicked", "button:text!", "button:entity=event.entity, name:text=event.name", "on_click: event.name == {button}", "The button on this object, or one beneath it. Button: only the one with this name"},
        {'e', "change", "When a slider changes", "element:text!", "value:any=event.entity.ui.value, text:text=event.entity.ui.text, name:text=event.name", "on_change: event.name == {element}", "A slider, toggle or text field on this object or beneath it"},
        {'e', "animation", "When the animation says", "event:text!=step", "name:text=event.text", "on_animation: event.text == {event}", "An event of a clip, see View > Animation"},
        {'e', "arrive", "When it has arrived", "", "reached:bool=event.text != \"unreachable\"", "on_arrive", "After Walk to, or as near as it can get"},
        {'e', "sound_end", "When its sound ends", "", "", "on_sound_end", ""},
        {'e', "joint_break", "When its joint breaks", "", "", "on_joint_break", ""},
        {'e', "destroyed", "When it is destroyed", "", "", "on_destroy", "Not when the game stops"},
        {'e', "loaded", "When a saved game is loaded", "", "", "on_load", "Instead of the start"},
        {'e', "function", "Function", "name:word!=open, runs:text!=here{here|on the server|on the server, anybody|for everybody|for its owner}", "value:any=value", "", "Runs when Call function says so, from here or from another script. In multiplayer games, it can run elsewhere"},
    }},
    {"Flow", {
        {'a', "if", "If", "condition:bool=true", "yes:flow, no:flow", "", "Goes on with yes or no"},
        {'a', "sequence", "One after another", "", "first:flow, second:flow, third:flow", "", "Does all of the first, then all of the second"},
        {'a', "wait", "Wait", "seconds:number=1", "", "", "Goes on later. The game doesn't stand still meanwhile"},
        {'a', "once", "Only once", "", "", "", "Goes on the first time, and never again"},
        {'a', "cooldown", "At most every", "seconds:number=0.5", "", "", "Goes on if the last time is long enough ago"},
        {'a', "alternate", "In turns", "", "one:flow, other:flow", "", "The one, the next time the other, and so on: for a switch"},
        {'a', "repeat", "Repeat", "times:number=3", "each:flow, number:number=$, done:flow", "", "All at once, not over time. Number: 0 the first time"},
        {'a', "for_each", "For each", "list:any", "each:flow, item:any=$, done:flow", "", "For all in a list, such as Children"},
        {'a', "while", "While", "condition:bool=false", "each:flow, done:flow", "", "Again and again while this is so. If it never ends, the script is stopped"},
        {'a', "call", "Call function", "entity:entity, function:word!=open, script:text!, value:any", "", "{entity}.get_script({script}).{function}({value})", "A function of a script of the object. Script: its class, such as Door; empty = the first one"},
    }},
    {"Variables", {
        {'v', "get", "Get", "variable:word!", "value:any=$", "self.{variable}", ""},
        {'a', "set", "Set", "variable:word!, value:any", "", "self.{variable} = {value}", ""},
        {'a', "add_to", "Add to", "variable:word!, by:number=1", "", "self.{variable} += {by}", "A negative number takes away"},
        {'v', "game_value", "Get game value", "name:text!=score, otherwise:any=0", "value:any=$", "game.data.get({name}, {otherwise})", "Belongs to the whole game: it stays when another scene is loaded, and is saved"},
        {'a', "set_game_value", "Set game value", "name:text!=score, value:any=0", "", "game.data[{name}] = {value}", "Belongs to the whole game"},
        {'a', "add_game_value", "Add to game value", "name:text!=score, by:number=1", "total:number=$", "$ = game.data[{name}] = game.data.get({name}, 0) + {by}", "Such as a score"},
        {'v', "script_value", "Get from a script", "entity:entity, script:text!, variable:word!=health", "value:any=$", "{entity}.get_script({script}).{variable}", "A variable of a script of another object"},
        {'a', "set_script_value", "Set in a script", "entity:entity, script:text!, variable:word!=health, value:any=0", "", "{entity}.get_script({script}).{variable} = {value}", "A variable of a script of another object"},
    }},
    {"Objects", {
        {'v', "self", "This object", "", "entity:entity=$", "self.entity", "The one that the script belongs to"},
        {'v', "find", "Find", "name:text", "entity:entity=$", "game.find({name})", "The object with this name; nothing if there is none"},
        {'v', "exists", "Exists", "entity:entity", "yes:bool=$", "bool({entity})", "False if it is gone, or if there never was one"},
        {'v', "same", "Is the same", "a:entity, b:entity", "yes:bool=$", "{a} == {b}", ""},
        {'v', "name", "Name", "entity:entity", "name:text=$", "{entity}.name", ""},
        {'v', "parent", "Parent", "entity:entity", "entity:entity=$", "{entity}.parent", ""},
        {'v', "children", "Children", "entity:entity", "list:any=$", "{entity}.children", "For For each"},
        {'v', "entities", "All objects", "", "list:any=$", "game.entities", "For For each"},
        {'v', "named", "All that are called", "begins:text", "list:any=$", "[e for e in game.entities if e.name.startswith({begins})]", "Those whose names begin like this, such as Gem for Gem 1 and Gem 2"},
        {'v', "tagged", "All with tag", "tag:text=enemy", "list:any=$", "game.tagged({tag})", "For For each. Tags are given in the Inspector"},
        {'v', "tagged_near", "All with tag near", "tag:text=enemy, around:vector, radius:number=10", "list:any=$, nearest:entity=$[0] if $ else None", "game.tagged({tag}, {around}, {radius})", "The nearest first"},
        {'v', "has_tag", "Has tag", "entity:entity, tag:text=enemy", "yes:bool=$", "{entity}.has_tag({tag})", ""},
        {'a', "set_tag", "Give tag", "entity:entity, tag:text=enemy", "", "{entity}.add_tag({tag})", ""},
        {'a', "remove_tag", "Take tag away", "entity:entity, tag:text=enemy", "", "{entity}.remove_tag({tag})", ""},
        {'a', "spawn", "Create object", "shape:text!=Sphere{Cube|Sphere|Cylinder|Cone|Plane|Torus}, position:vector=[0 1 0], size:vector=[1 1 1], color:vector=[1 0.5 0.1], name:text", "entity:entity=$", "$ = game.spawn({shape}, {position}, scale={size}, name={name}, material={\"color\": {color}})", "A new body that falls. For anything else, use Place prefab"},
        {'a', "place", "Place prefab", "file:text!=../prefabs/Crate.prefab, position:vector, rotation:vector", "entity:entity=$", "$ = game.place({file}, {position}, {rotation})", "A copy of a prefab. The file is relative to this one"},
        {'a', "clone", "Clone", "entity:entity", "entity:entity=$", "$ = game.clone({entity})", "With everything beneath it, at the same place"},
        {'a', "destroy", "Destroy", "entity:entity", "", "{entity}.destroy()", "With everything beneath it"},
        {'a', "set_parent", "Attach to", "entity:entity, parent:entity", "", "{entity}.parent = {parent}", "Then moves along with it"},
        {'v', "property", "Get property", "entity:entity, property:word!=light.intensity", "value:any=$", "{entity}.{property}", "Anything that scripts can read, such as light.intensity, material.color or ui.text. See the reference"},
        {'a', "set_property", "Set property", "entity:entity, property:word!=light.intensity, value:any=0", "", "{entity}.{property} = {value}", "Anything that scripts can change, such as light.intensity, material.color or ui.text"},
    }},
    {"Movement", {
        {'v', "position", "Position", "entity:entity", "position:vector=$", "{entity}.position", "In the world"},
        {'a', "set_position", "Set position", "entity:entity, position:vector", "", "{entity}.position = {position}", "At once, through everything in the way"},
        {'a', "move", "Move by", "entity:entity, by:vector=[0 0 0]", "", "{entity}.position += {by}", "In each frame, multiply it by the seconds"},
        {'a', "move_towards", "Move towards", "entity:entity, goal:vector, distance:number=0.1", "", "{entity}.position = {entity}.position.towards({goal}, {distance})", "This much closer, but not beyond. In each frame: speed times seconds"},
        {'a', "move_over_time", "Move over time", "entity:entity, goal:vector, seconds:number=1, ease:text!=smooth{linear|smooth|in|out}", "", "{entity}.move_to({goal}, {seconds}, {ease})", "Goes on at once; add Wait to go on when it is there"},
        {'a', "turn_over_time", "Turn over time", "entity:entity, degrees:vector, seconds:number=1, ease:text!=smooth{linear|smooth|in|out}", "", "{entity}.turn_to({degrees}, {seconds}, {ease})", "To this rotation, the shortest way. Goes on at once"},
        {'v', "rotation", "Rotation", "entity:entity", "degrees:vector=$", "{entity}.rotation", ""},
        {'a', "set_rotation", "Set rotation", "entity:entity, degrees:vector", "", "{entity}.rotation = {degrees}", ""},
        {'a', "rotate", "Turn by", "entity:entity, axis:vector=[0 1 0], degrees:number=90", "", "{entity}.rotate({axis}, {degrees})", "Around an axis of the world. In each frame, multiply the degrees by the seconds"},
        {'a', "look_at", "Look at", "entity:entity, point:vector, model:bool!=true", "", "{entity}.look_at({point}, {model})", "Model: turns its front, +Z. Otherwise -Z, as for lights and cameras"},
        {'a', "set_scale", "Set scale", "entity:entity, scale:vector=[1 1 1]", "", "{entity}.scale = {scale}", ""},
        {'v', "directions", "Directions", "entity:entity", "forward:vector=$.forward, right:vector=$.right, up:vector=$.up", "{entity}", "Forward is -Z, where lights and cameras look; models look the other way"},
        {'v', "velocity", "Velocity", "entity:entity", "velocity:vector=$, speed:number=$.length", "{entity}.velocity", "In metres per second"},
        {'a', "set_velocity", "Set velocity", "entity:entity, velocity:vector", "", "{entity}.velocity = {velocity}", "For dynamic bodies, and players"},
        {'a', "push", "Push", "entity:entity, impulse:vector=[0 5 0]", "", "{entity}.apply_impulse({impulse})", "Once, like a kick. Heavy things need more"},
        {'a', "force", "Force", "entity:entity, newtons:vector=[0 10 0]", "", "{entity}.apply_force({newtons})", "For this frame: use it in each one"},
        {'v', "grounded", "Stands on something", "entity:entity", "yes:bool=$", "{entity}.grounded", ""},
        {'a', "go_to", "Walk to", "entity:entity, goal:vector", "", "{entity}.go_to({goal})", "Finds its way by itself. Needs a Navigator"},
        {'a', "follow", "Follow", "entity:entity, target:entity", "", "{entity}.navigator.target = {target}", "Needs a Navigator"},
        {'a', "stop", "Stand still", "entity:entity", "", "{entity}.stop()", "For a Navigator"},
        {'v', "wander", "Random place", "around:vector, radius:number=10", "place:vector=$", "game.random_walkable({around}, {radius})", "That can be walked to from there"},
    }},
    {"Effects", {
        {'a', "play_sound", "Play its sound", "entity:entity", "", "{entity}.play_sound()", "Of its Sound component"},
        {'a', "stop_sound", "Stop its sound", "entity:entity, fade:number=0.1", "", "{entity}.stop_sound({fade})", ""},
        {'a', "sound_file", "Play sound file", "file:text!=../sounds/pickup.wav, volume:number=1, pitch:number=1", "", "game.play_sound({file}, {volume}, {pitch})", "Heard everywhere. The file is relative to this one"},
        {'a', "sound_at", "Play sound file at", "file:text!=../sounds/pickup.wav, position:vector, volume:number=1", "", "game.play_sound({file}, {volume}, position={position})", "Heard from there"},
        {'a', "play", "Play animation", "entity:entity, state:text!, fade:number=0.2", "", "{entity}.play({state}, {fade})", "A state or a clip"},
        {'a', "set_parameter", "Set animation parameter", "entity:entity, name:text!, value:number=1", "", "{entity}.set_parameter({name}, {value})", "See View > Animation"},
        {'a', "change_over_time", "Change over time", "entity:entity, property:text!=light.intensity, to:any=0, seconds:number=1, ease:text!=smooth{linear|smooth|in|out}", "", "{entity}.change({property}, {to}, {seconds}, {ease})", "Any number, vector or colour, such as ui.opacity to let it fade. Goes on at once"},
        {'a', "vibrate", "Vibrate", "strong:number=0.5, weak:number=0.5, seconds:number=0.2", "", "self.entity.input.vibrate({strong}, {weak}, {seconds})", "The gamepad, unless the player has turned that off"},
        {'a', "burst", "Burst of particles", "entity:entity, count:number=30", "", "{entity}.burst(int({count}))", "Of its Particles component"},
        {'a', "set_color", "Set colour", "entity:entity, color:vector=[1 0.5 0.1]", "", "{entity}.material.color = {color}", "Red, green and blue, from 0 to 1"},
        {'a', "set_light", "Set light", "entity:entity, intensity:number=10", "", "{entity}.light.intensity = {intensity}", ""},
        {'a', "set_text", "Set text", "entity:entity, text:text", "", "{entity}.ui.text = {text}", "Of a part of the user interface"},
        {'a', "set_visible", "Show or hide", "entity:entity, visible:bool=true", "", "{entity}.ui.visible = {visible}", "A part of the user interface, with everything in it"},
        {'a', "set_bar", "Set bar or slider", "entity:entity, value:number=1", "", "{entity}.ui.value = {value}", ""},
        {'a', "view_camera", "Look through camera", "camera:entity, blend:number=1", "", "game.view_camera({camera}, {blend})", ""},
        {'a', "turn_view", "Turn the player's view", "direction:vector=[0 0 -1]", "", "game.turn_view({direction})", "Where the player looks from now on, as if the mouse had turned it"},
    }},
    {"Game", {
        {'v', "time", "Time", "", "seconds:number=$", "game.time", "Since the start of the game"},
        {'a', "time_scale", "Set speed of time", "factor:number=0.5", "", "game.time_scale = {factor}", "1 = normal, 0 = everything stands still"},
        {'a', "load_scene", "Load scene", "scene:text=Level2", "", "game.load_scene({scene})", "Nothing of this scene stays, except for game values"},
        {'v', "scene", "Name of the scene", "", "name:text=$", "game.scene", ""},
        {'a', "save_game", "Save game", "name:text=Slot 1", "", "game.save_game({name})", ""},
        {'a', "load_game", "Load game", "name:text=Slot 1", "", "game.load_game({name})", ""},
        {'a', "quit", "End the game", "", "", "game.quit()", ""},
        {'a', "log", "Print", "text:text=Hello", "", "print({text})", "Writes to View > Game Events, to find mistakes"},
        {'v', "raycast", "Look for a body", "from:vector, direction:vector=[0 -1 0], distance:number=10, ignored:entity", "hit:bool=$ is not None, entity:entity=$.entity if $ else None, point:vector=$.point if $ else Vec3(), distance:number=$.distance if $ else 0",
            "game.raycast({from}, {direction}, {distance}, {ignored})", "The first one on the way from a place in a direction"},
        {'v', "sweep", "Look with a ball", "from:vector, direction:vector=[0 -1 0], distance:number=10, radius:number=0.5, ignored:entity", "hit:bool=$ is not None, entity:entity=$.entity if $ else None, point:vector=$.point if $ else Vec3(), distance:number=$.distance if $ else 0.0",
            "game.sweep({from}, {direction}, {distance}, {radius}, ignored={ignored})", "The first body that a ball meets on this way"},
        {'v', "overlap", "All bodies near", "around:vector, radius:number=3, ignored:entity", "list:any=$", "game.overlap({around}, {radius}, ignored={ignored})", "All whose bodies reach into this ball, such as what an explosion reaches"},
        {'a', "draw_line", "Draw line", "start:vector, end:vector, color:vector=[1 0.9 0.1], seconds:number=0", "", "game.draw_line({start}, {end}, {color}, {seconds})", "To find mistakes: only seen in the editor. 0 seconds: in this frame"},
        {'a', "draw_ball", "Draw ball", "center:vector, radius:number=0.5, color:vector=[1 0.9 0.1], seconds:number=0", "", "game.draw_sphere({center}, {radius}, {color}, {seconds})", "To find mistakes: only seen in the editor"},
        {'a', "draw_text", "Draw text", "at:vector, text:any, color:vector=[1 1 1], seconds:number=0", "", "game.draw_text({at}, {text}, {color}, {seconds})", "To find mistakes: only seen in the editor"},
        {'v', "key_value", "Stick or keys", "action:text!=Move", "right:number=$[0], forward:number=$[1]", "self.entity.input.value({action})", "-1 to 1"},
        {'v', "key_held", "Key is held", "action:text!=Sprint", "yes:bool=$", "self.entity.input.held({action})", ""},
        {'v', "aim", "Where the player looks", "", "direction:vector=$", "self.entity.input.aim", ""},
        {'v', "setting", "Get setting", "name:text!=difficulty", "value:any=$", "game.settings[{name}]", "See View > Game Settings"},
    }},
    {"Numbers", {
        {'v', "calculate", "Calculate", "a:number, operation:text!=+{+|-|*|/|remainder|power}, b:number", "result:number=$", "", ""},
        {'v', "compare", "Compare", "a:any, test:text!=>{>|<|>=|<=|=|not =}, b:any=0", "yes:bool=$", "", ""},
        {'v', "and", "And", "a:bool, b:bool", "yes:bool=$", "{a} and {b}", "Both are so"},
        {'v', "or", "Or", "a:bool, b:bool", "yes:bool=$", "{a} or {b}", "At least one is so"},
        {'v', "not", "Not", "a:bool", "yes:bool=$", "not {a}", ""},
        {'v', "choose", "Choose", "condition:bool, yes:any, no:any", "value:any=$", "{yes} if {condition} else {no}", "One of two values"},
        {'v', "random", "Random number", "from:number=0, to:number=1", "number:number=$", "random.uniform({from}, {to})", ""},
        {'v', "dice", "Random whole number", "from:number=1, to:number=6", "number:number=$", "random.randint(int({from}), int({to}))", ""},
        {'v', "chance", "By chance", "percent:number=50", "yes:bool=$", "random.random() * 100 < {percent}", ""},
        {'v', "pick", "Random from a list", "list:any", "item:any=$", "random.choice({list})", ""},
        {'v', "count", "Length of a list", "list:any", "number:number=$", "len({list})", "Also of a text"},
        {'v', "round", "Round", "number:number, how:text!=nearest{nearest|down|up}", "number:number=$", "", ""},
        {'v', "limit", "Limit", "number:number, from:number=0, to:number=1", "number:number=$", "min(max({number}, {from}), {to})", ""},
        {'v', "mix", "Mix", "a:number=0, b:number=1, part:number=0.5", "number:number=$", "{a} + ({b} - {a}) * {part}", "0 is a, 1 is b"},
        {'v', "wave", "Wave", "seconds:number=2, from:number=-1, to:number=1", "number:number=$", "{from} + ({to} - {from}) * (0.5 - 0.5 * math.cos(game.time * math.tau / {seconds}))", "Goes back and forth, once in so many seconds"},
        {'v', "noise", "Smooth random", "place:number, seed:number!=0", "number:number=$", "game.noise({place}, seed=int({seed}))", "About -1 to 1. Give it the time, for a light that flickers"},
        {'v', "function_of", "Function of a number", "number:number, function:text!=abs{abs|sin|cos|sqrt}", "number:number=$", "", "sin and cos take degrees"},
    }},
    {"Vectors", {
        {'v', "vector", "Vector", "x:number=0, y:number=0, z:number=0", "vector:vector=$", "Vec3({x}, {y}, {z})", "A place, a direction or a colour"},
        {'v', "split", "Split vector", "vector:vector", "x:number=$.x, y:number=$.y, z:number=$.z", "{vector}", ""},
        {'v', "add_vectors", "Add vectors", "a:vector, b:vector", "sum:vector=$", "{a} + {b}", ""},
        {'v', "difference", "Difference", "from:vector, to:vector", "way:vector=$, distance:number=$.length, direction:vector=$.normalized", "{to} - {from}", "The way from one place to another"},
        {'v', "scale_vector", "Vector times number", "vector:vector, factor:number=1", "vector:vector=$", "{vector} * {factor}", ""},
        {'v', "distance", "Distance", "a:vector, b:vector", "metres:number=$", "{a}.distance({b})", ""},
        {'v', "mix_vectors", "Mix vectors", "a:vector, b:vector, part:number=0.5", "vector:vector=$", "{a}.lerp({b}, {part})", "0 is a, 1 is b. Also for colours"},
    }},
    {"Texts", {
        {'v', "translate", "Translate", "text:text!", "text:text=$", "game.translate({text})", "Into the language of the player, from the table of the project (View > Languages). Menus do this by themselves with whole texts"},
        {'v', "join", "Join texts", "a:text, b:text, c:text", "text:text=$", "", ""},
        {'v', "number_text", "Number as text", "number:number, decimals:number!=0", "text:text=$", "f\"{{number}:.{int({decimals})}f}\"", ""},
        {'v', "contains", "Contains", "text:text, part:text", "yes:bool=$", "{part} in {text}", ""},
    }},
    {"Playing together", {
        {'e', "connected", "When connected", "", "player:number=event.player", "on_connected", "This game hosts now, or has joined another one"},
        {'e', "disconnected", "When disconnected", "", "why:text=event.text", "on_disconnected", ""},
        {'e', "player_join", "When a player joins", "", "player:number=event.player, name:text=event.name", "on_player_join", ""},
        {'e', "player_leave", "When a player leaves", "", "player:number=event.player, name:text=event.name", "on_player_leave", ""},
        {'e', "message", "When a message comes", "name:text!", "data:any=event.data, player:number=event.player", "on_message: event.name == {name}", ""},
        {'a', "send", "Send message", "name:text!=hello, data:any, to:number=0", "", "game.network.send({name}, {data}, int({to}))", "To the server or, from there, to everybody or one player"},
        {'a', "host", "Host a game", "name:text=Ada", "", "game.network.host({name})", ""},
        {'a', "join_game", "Join a game", "address:text=127.0.0.1, name:text=Ben", "", "game.network.join({address}, {name})", ""},
        {'a', "leave_game", "Leave the game", "", "", "game.network.leave()", ""},
        {'v', "is_server", "Is the server", "", "yes:bool=$", "game.network.is_server", "This computer decides; also without a connection"},
        {'v', "mine", "Belongs to this player", "entity:entity", "yes:bool=$", "{entity}.mine", ""},
        {'v', "owner", "Owner", "entity:entity", "player:number=$", "{entity}.owner", ""},
        {'a', "set_owner", "Give to a player", "entity:entity, player:number=0", "", "{entity}.network.owner = int({player})", "0 = the server"},
    }},
    {"Python", {
        {'v', "expression", "Expression", "code:code!=a + b, a:any, b:any, c:any", "value:any=$", "", "Anything that Python can work out, from a, b and c. self.entity, game, input, Vec3, math and random can be used, too"},
        {'a', "python", "Python", "code:code!=print(a), a:any, b:any, c:any", "value:any=value", "", "Lines of Python with a, b and c. What they put into value is the output"},
    }},
};

bool wordy(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }

// A name, or several with dots between them.
bool isWord(const std::string& s, bool dots) {
    bool start = true;
    for (const char c : s) {
        if (c == '.' && dots && !start) {
            start = true;
            continue;
        }
        if (!wordy(c) || static_cast<unsigned char>(c) > 127 || (start && std::isdigit(static_cast<unsigned char>(c)))) return false;
        start = false;
    }
    static const std::set<std::string> kKeywords{"False", "None", "True", "and", "as", "assert", "async", "await", "break", "class", "continue", "def", "del", "elif", "else", "except", "finally", "for", "from",
                                                 "global", "if", "import", "in", "is", "lambda", "nonlocal", "not", "or", "pass", "raise", "return", "try", "while", "with", "yield"};
    if (start) return false;
    for (size_t at = 0; at <= s.size();) {
        const size_t dot = std::min(s.find('.', at), s.size());
        if (kKeywords.contains(s.substr(at, dot - at))) return false;
        at = dot + 1;
    }
    return true;
}

std::vector<std::string> splitTop(const std::string& s, char by) {
    std::vector<std::string> parts;
    int                      depth = 0;
    std::string              part;
    for (const char c : s) {
        if (c == '(' || c == '[' || c == '{') ++depth;
        if (c == ')' || c == ']' || c == '}') --depth;
        if (c == by && depth == 0) parts.push_back(std::exchange(part, {}));
        else part += c;
    }
    if (!part.empty()) parts.push_back(part);
    for (std::string& p : parts) p.erase(0, std::min(p.find_first_not_of(' '), p.size()));
    return parts;
}

std::vector<Pin> pinsOf(const std::string& text, bool output) {
    std::vector<Pin> pins;
    for (std::string part : splitTop(text, ',')) {
        Pin          p;
        const size_t colon = part.find(':');
        p.name             = part.substr(0, colon);
        part.erase(0, colon + 1);
        size_t end = 0;
        while (end < part.size() && std::isalpha(static_cast<unsigned char>(part[end]))) ++end;
        p.type = typeOf(part.substr(0, end)).value();
        part.erase(0, end);
        if (part.starts_with('!')) p.fixed = true, part.erase(0, 1);
        if (!output && part.ends_with('}')) {
            const size_t open = part.rfind('{');
            for (const std::string& c : splitTop(part.substr(open + 1, part.size() - open - 2), '|')) p.choices.push_back(c);
            part.erase(open);
        }
        if (part.starts_with('=')) part.erase(0, 1);
        if (output) p.code = part;
        else if (p.type == Type::Number) p.value = part.empty() ? 0.0 : std::stod(part);
        else if (p.type == Type::Bool) p.value = part == "true";
        else if (p.type == Type::Vector) {
            p.value = json::array({0.0, 0.0, 0.0});
            if (!part.empty()) {
                size_t at = 1;
                for (size_t i = 0; i < 3; ++i) {
                    size_t used  = 0;
                    p.value[i]   = std::stod(part.substr(at), &used);
                    at += used + 1;
                }
            }
        } else if (p.type == Type::Any) {
            if (!part.empty()) p.value = jsontext::parse<json>(part);
        } else if (p.type != Type::Entity && p.type != Type::Flow) p.value = part;
        pins.push_back(std::move(p));
    }
    return pins;
}

Kind kindOf(const Row& row, const char* category) {
    Kind k{row.id, category, row.title, row.help, row.sort == 'e' ? Kind::Sort::Event : row.sort == 'a' ? Kind::Sort::Action : Kind::Sort::Value, pinsOf(row.in, false), pinsOf(row.out, true), row.code};
    if (k.sort == Kind::Sort::Action) k.in.insert(k.in.begin(), Pin{"do", Type::Flow});
    const bool flows = std::any_of(k.out.begin(), k.out.end(), [](const Pin& p) { return p.type == Type::Flow; });
    if (k.sort != Kind::Sort::Value && !flows) k.out.insert(k.out.begin(), Pin{"then", Type::Flow});
    return k;
}

const Variable* variableOf(const Graph& g, const Node& n) {
    const auto it = n.values.find("variable");
    if (it == n.values.end() || !it->second.is_string()) return nullptr;
    const auto v = std::find_if(g.variables.begin(), g.variables.end(), [&](const Variable& x) { return x.name == it->second.get<std::string>(); });
    return v == g.variables.end() ? nullptr : &*v;
}

bool ofVariable(const std::string& kind) { return kind == "get" || kind == "set" || kind == "add_to"; }

std::string quoted(const std::string& s) {
    std::string out = "\"";
    for (const char c : s) {
        const auto u = static_cast<unsigned char>(c);
        if (c == '"' || c == '\\') out += '\\', out += c;
        else if (c == '\n') out += "\\n";
        else if (u < 32 || u == 127) out += std::format("\\x{:02x}", u);
        else out += c;
    }
    return out + "\"";
}

std::string number(double v) {
    if (!std::isfinite(v)) return "0";
    if (v == std::floor(v) && std::abs(v) < 1e15) return std::format("{}", static_cast<int64_t>(v));
    return std::format("{}", v);
}

// Whether it can stand before a dot, or beside an operator, without parentheses.
bool atomic(const std::string& s) {
    if (s.empty() || std::isdigit(static_cast<unsigned char>(s[0])) || s[0] == '-') return !s.empty() && s[0] != '-' && std::all_of(s.begin(), s.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)) || c == '.'; });
    int  depth = 0;
    char quote = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (quote) {
            if (c == '\\') ++i;
            else if (c == quote) quote = 0;
            continue;
        }
        if (c == '"' || c == '\'') quote = c;
        else if (c == '(' || c == '[' || c == '{') ++depth;
        else if (c == ')' || c == ']' || c == '}') --depth;
        else if (depth == 0 && !wordy(c) && c != '.') return false;
    }
    return true;
}

// ---- Translation ----

// While a graph is translated to be watched: what only does that. Lines begin with the first of them, values are within the other two.
constexpr char kExtra = '\x04', kSees = '\x01', kSeen = '\x02';

std::string withoutWatching(const std::string& code) {
    std::string out;
    for (size_t i = 0; i < code.size(); ++i) {
        if (code[i] == kSees) i = code.find(' ', i);
        else if (code[i] != kSeen) out += code[i];
    }
    return out;
}
std::string withWatching(const std::string& code) {
    std::string out;
    for (const char c : code) {
        if (c == kSees) out += "_saw(self, ";
        else if (c == kSeen) out += ')';
        else if (c != kExtra) out += c;
    }
    return out;
}

class Translator {
public:
    Translator(const Graph& graph, const std::string& file, bool watched) : g_(graph), name_(className(file)), watched_(watched) {}

    Python run() {
        check();
        // Again until it is known which values are needed somewhere else than where they are made: functions get them from those
        // who call them; if nobody there has them, they are kept in the script.
        for (size_t pass = 0; pass < 2 * g_.nodes.size() + 4; ++pass) {
            const auto needs = needs_, given = given_;
            const auto kept  = std::exchange(keptNow_, {});
            kept_            = kept;
            out_             = {};
            real_            = 0;
            todo_.clear();
            planned_.clear();
            module();
            if (pass > 0 && needs == needs_ && given == given_ && kept == keptNow_) break;
        }
        return std::move(out_);
    }

private:
    struct Source {
        const Node* node = nullptr;
        std::string output;
    };
    struct Lines {
        std::vector<std::pair<std::string, int>> list;

        size_t real() const { return static_cast<size_t>(std::count_if(list.begin(), list.end(), [](const auto& l) { return !extra(l.first); })); }
    };
    static bool extra(const std::string& line) { return line.find(kExtra) != std::string::npos; }
    using Key = std::pair<int, std::string>;

    void problem(int node, const std::string& text) {
        if (std::none_of(out_.problems.begin(), out_.problems.end(), [&](const Problem& p) { return p.node == node && p.text == text; })) out_.problems.push_back({node, text});
    }
    void problemLater(int node, const std::string& text) { fixed_.push_back({node, text}); }

    void check() {
        std::set<int> ids;
        for (const Node& n : g_.nodes) {
            if (n.id <= 0 || !ids.insert(n.id).second) problemLater(n.id, "its id is used twice, or is not above 0");
            const Kind* k = findKind(n.kind);
            if (!k) problemLater(n.id, "there is no kind of node called \"" + n.kind + "\"");
            else for (const auto& [name, value] : n.values) if (!k->input(name)) problemLater(n.id, "it has no input \"" + name + "\"");
            if (ofVariable(n.kind) && !variableOf(g_, n)) if (const json v = valueOf(n, "variable"); v.is_string() && !v.get<std::string>().empty()) problemLater(n.id, "there is no variable \"" + v.get<std::string>() + "\"");
        }
        for (const Link& l : g_.links) {
            const Node *a = g_.find(l.from), *b = g_.find(l.to);
            if (!a || !b) {
                problemLater(b ? l.to : a ? l.from : 0, "a link leads from or to a node that does not exist");
                continue;
            }
            if (!findKind(a->kind) || !findKind(b->kind)) continue;
            const auto outs = outputs(g_, *a), ins = inputs(g_, *b);
            const auto o = std::find_if(outs.begin(), outs.end(), [&](const Pin& p) { return p.name == l.output; }), i = std::find_if(ins.begin(), ins.end(), [&](const Pin& p) { return p.name == l.input; });
            if (o == outs.end()) problemLater(l.from, "it has no output \"" + l.output + "\"");
            else if (i == ins.end() || i->fixed) problemLater(l.to, "nothing can be linked to \"" + l.input + "\"");
            else if (!fits(o->type, i->type)) problemLater(l.to, std::format("\"{}\" needs a {}, not a {}", i->label(), typeName(i->type), typeName(o->type)));
            if (const auto [it, added] = data_.try_emplace({l.to, l.input}, Source{a, l.output}); !added && i != ins.end() && i->type != Type::Flow) problemLater(l.to, "two links lead to \"" + l.input + "\"");
            if (o != outs.end() && o->type == Type::Flow) {
                if (!flow_.try_emplace({l.from, l.output}, b).second) problemLater(l.from, "two links lead away from \"" + l.output + "\"; use One after another");
                ++comes_[l.to];
            }
        }
        std::set<std::string> names;
        for (const Variable& v : g_.variables) {
            if (!isWord(v.name, false)) problemLater(0, "the variable \"" + v.name + "\" needs another name: only letters, digits and _, and not a word of Python");
            else if (v.name == "entity" || v.name == "everywhere" || v.name == "shared" || v.name.starts_with("_") || v.name.starts_with("on_") || v.name == "start" || v.name == "update" || v.name == "fixed_update") problemLater(0, "a variable cannot be called \"" + v.name + "\"");
            if (!names.insert(v.name).second) problemLater(0, "two variables are called \"" + v.name + "\"");
        }
    }

    // ---- Lines ----

    void line(const std::string& text, int node = 0) { body_->list.emplace_back(std::string(depth_ * 4, ' ') + text, node); }

    void did(const Node& n) {
        if (watched_) line(kExtra + ("_did(self, " + std::to_string(n.id) + ")"), n.id);
    }

    void put(const std::string& text, int node = 0) {
        out_.text += (watched_ ? withWatching(text) : text) + "\n";
        out_.nodes.push_back(node);
        out_.lines.push_back(extra(text) ? real_ + 1 : ++real_);
    }

    // ---- Values ----

    std::string literal(const Pin& p, const json& given, int node) {
        const json& v    = given.is_null() ? p.value : given;
        const auto  fail = [&](const char* what) {
            problem(node, "\"" + p.label() + "\" has to be " + what);
            return std::string("None");
        };
        switch (p.type) {
            case Type::Number: return v.is_number() ? number(v.get<double>()) : v.is_boolean() ? (v.get<bool>() ? "1" : "0") : fail("a number");
            case Type::Bool:   return v.is_boolean() ? (v.get<bool>() ? "True" : "False") : fail("true or false");
            case Type::Text: {
                if (v.is_number()) return quoted(number(v.get<double>()));
                if (!v.is_string()) return fail("a text");
                if (!p.choices.empty() && std::find(p.choices.begin(), p.choices.end(), v.get<std::string>()) == p.choices.end()) return fail("one of its choices");
                return quoted(v.get<std::string>());
            }
            case Type::Vector:
                if (v.is_array() && v.size() == 3 && std::all_of(v.begin(), v.end(), [](const json& x) { return x.is_number(); })) return std::format("Vec3({}, {}, {})", number(v[0].get<double>()), number(v[1].get<double>()), number(v[2].get<double>()));
                return fail("three numbers");
            case Type::Entity: return v.is_null() ? "self.entity" : fail("linked. An object can be a variable, or found by its name");
            case Type::Word:
                if (v.is_string() && isWord(v.get<std::string>(), true)) return v.get<std::string>();
                return fail(v.is_string() && v.get<std::string>().empty() ? "chosen" : "a name: letters, digits and _");
            case Type::Any:
                if (v.is_null()) return "None";
                if (v.is_number()) return number(v.get<double>());
                if (v.is_boolean()) return v.get<bool>() ? "True" : "False";
                if (v.is_string()) return quoted(v.get<std::string>());
                if (v.is_array() && v.size() == 3) return literal({p.name, Type::Vector}, v, node);
                return fail("a number, a text, true, false or three numbers");
            default: return "None";
        }
    }

    static std::string converted(const std::string& code, Type from, Type to) {
        const std::string safe = atomic(code) ? code : "(" + code + ")";
        if (from == Type::Entity && to == Type::Vector) return safe + ".position";
        if (from == Type::Entity && to == Type::Text) return "_name(" + code + ")";
        if (to == Type::Text && from != Type::Text) return (from == Type::Number || from == Type::Any ? "_text(" : "str(") + code + ")";
        if (from == Type::Number && to == Type::Vector) return "Vec3(1, 1, 1) * " + safe;
        if (to == Type::Bool && from != Type::Bool) return "bool(" + code + ")";
        return code;
    }

    json valueOf(const Node& n, const std::string& name) const {
        const auto it = n.values.find(name);
        return it == n.values.end() ? json() : it->second;
    }

    std::string input(const Node& n, const Pin& p) {
        const auto link = p.fixed ? data_.end() : data_.find({n.id, p.name});
        if (link == data_.end()) return literal(p, valueOf(n, p.name), n.id);
        const Node& from = *link->second.node;
        const auto  outs = outputs(g_, from);
        const auto  o    = std::find_if(outs.begin(), outs.end(), [&](const Pin& x) { return x.name == link->second.output; });
        return o == outs.end() ? "None" : converted(output(from, *o), o->type, p.type);
    }

    static std::string filled(std::string code, const std::string& result) {
        for (size_t at = 0; (at = code.find('$', at)) != std::string::npos; at += result.size()) code.replace(at, 1, result);
        return code;
    }

    std::string local(const Node& n, const std::string& output) const { return output + "_" + std::to_string(n.id); }

    // What an output is worth, for the node that is being written.
    std::string output(const Node& n, const Pin& o) {
        const std::string code = outputOf(n, o);
        if (!watched_) return code;
        const auto   pins = outputs(g_, n);
        const size_t pin  = static_cast<size_t>(std::find_if(pins.begin(), pins.end(), [&](const Pin& p) { return p.name == o.name; }) - pins.begin());
        return kSees + std::to_string(n.id) + "," + std::to_string(pin) + ", " + code + kSeen;
    }
    std::string outputOf(const Node& n, const Pin& o) {
        const Kind* k = findKind(n.kind);
        if (!k) return "None";
        if (k->sort != Kind::Sort::Value) {
            const Key key{n.id, o.name};
            if (!known_.contains(n.id)) {
                if (!method_.empty()) {
                    needs_[method_].insert(key);
                    if (given_[method_].contains(key)) return local(n, o.name);
                }
                keptNow_.insert(key);
                return "self._" + local(n, o.name);
            }
            if (k->sort == Kind::Sort::Event) return o.code;
            return n.kind == "python" ? local(n, "value") : filled(o.code, local(n, o.code == "$" ? o.name : "result"));
        }
        if (const auto it = held_.find(n.id); it != held_.end()) return paren(o.code, it->second);
        if (open_.size() > 100 || !open_.insert(n.id).second) {
            problem(n.id, open_.contains(n.id) ? "it needs its own result" : "too many values depend on each other here");
            return "None";
        }
        std::string code = expression(n, *k);
        open_.erase(n.id);
        const bool random  = code.find("random.") != std::string::npos || n.kind == "expression";
        const auto plain   = watched_ ? withoutWatching(code) : code;  // it has to do the same either way
        const bool simple  = atomic(plain) && plain.find('(') == std::string::npos;
        const bool several = uses_[n.id] > 1 || std::count(o.code.begin(), o.code.end(), '$') > 1;
        if (several && (!simple || random)) {
            const std::string name = local(n, "value");
            line(name + " = " + code, n.id);
            held_[n.id] = name;
            code        = name;
        }
        return paren(o.code, code);
    }
    static std::string paren(const std::string& pattern, const std::string& code) { return pattern == "$" ? code : filled(pattern, atomic(code) ? code : "(" + code + ")"); }

    std::string expression(const Node& n, const Kind& k) {
        const auto in = [&](const char* name) {
            for (const Pin& p : inputs(g_, n)) if (p.name == name) {
                const std::string code = input(n, p);
                return p.fixed || atomic(code) ? code : "(" + code + ")";
            }
            return std::string("None");
        };
        const auto chosen = [&](const char* name) {
            const json v = valueOf(n, name);
            const Pin* p = k.input(name);
            literal(*p, v, n.id);  // reports what is wrong
            return v.is_string() ? v.get<std::string>() : p->value.get<std::string>();
        };
        if (k.id == "calculate") {
            const std::string op = chosen("operation");
            return in("a") + " " + (op == "remainder" ? "%" : op == "power" ? "**" : op) + " " + in("b");
        }
        if (k.id == "compare") {
            const std::string op = chosen("test");
            return in("a") + " " + (op == "=" ? "==" : op == "not =" ? "!=" : op) + " " + in("b");
        }
        if (k.id == "round") {
            const std::string how = chosen("how");
            return (how == "down" ? "math.floor(" : how == "up" ? "math.ceil(" : "round(") + in("number") + ")";
        }
        if (k.id == "function_of") {
            const std::string f = chosen("function");
            return f == "abs" ? "abs(" + in("number") + ")" : f == "sqrt" ? "math.sqrt(max(" + in("number") + ", 0))" : "math." + f + "(math.radians(" + in("number") + "))";
        }
        if (k.id == "join") {  // without those that are empty
            std::string all;
            for (const char* part : {"a", "b", "c"}) if (const std::string code = in(part); code != "\"\"") all += (all.empty() ? "" : " + ") + code;
            return all.empty() ? "\"\"" : all;
        }
        if (k.id == "expression") {
            const std::string code = chosen("code");
            if (code.find('\n') != std::string::npos) problem(n.id, "an expression is a single line; use the node Python for more");
            return "(lambda a, b, c: (" + code + "))(" + in("a") + ", " + in("b") + ", " + in("c") + ")";
        }
        return fill(n, k.code);
    }

    // Puts the inputs into the code of the node, in parentheses where that could matter.
    std::string fill(const Node& n, const std::string& code) {
        std::string out;
        const auto  pins = inputs(g_, n);
        std::map<std::string, std::string> done;
        for (size_t i = 0; i < code.size(); ++i) {
            if (code[i] != '{') {
                out += code[i];
                continue;
            }
            const size_t end  = code.find('}', i);
            const auto   name = end == std::string::npos ? std::string() : code.substr(i + 1, end - i - 1);
            const auto   p    = std::find_if(pins.begin(), pins.end(), [&](const Pin& x) { return x.name == name; });
            if (p == pins.end()) {
                out += code[i];
                continue;
            }
            const auto [it, added] = done.try_emplace(name);
            if (added) it->second = input(n, *p);
            const char before = out.empty() ? ' ' : out.back(), after = end + 1 < code.size() ? code[end + 1] : ')';
            const bool alone  = (before == '(' || before == '=' || before == '[' || (before == ' ' && (out.ends_with(", ") || (out.ends_with("= ") && !out.ends_with("== ")) || out.ends_with(": ")))) && (after == ')' || after == ',' || after == ']' || after == '}');
            out += alone || p->type == Type::Word || atomic(it->second) ? it->second : "(" + it->second + ")";
            i = end;
        }
        return out;
    }

    void count(const Node& n, std::set<int>& way) {
        for (const Pin& p : inputs(g_, n)) {
            const auto link = p.fixed ? data_.end() : data_.find({n.id, p.name});
            if (p.type == Type::Flow || link == data_.end()) continue;
            const Node& from = *link->second.node;
            const Kind* k    = findKind(from.kind);
            if (!k || k->sort != Kind::Sort::Value) continue;
            // Those that the code mentions twice, too. A second look at its inputs is not needed: with two uses, it is worked out only once.
            const Kind*       own  = findKind(n.kind);
            const std::string name = "{" + p.name + "}";
            const size_t      at   = own->code.find(name);
            const bool        seen = uses_[from.id] > 0;
            uses_[from.id] += at != std::string::npos && own->code.find(name, at + 1) != std::string::npos ? 2 : 1;
            if (!seen && way.size() < 100 && way.insert(from.id).second) count(from, way), way.erase(from.id);
        }
    }
    void begin(const Node& n) {
        held_.clear();
        uses_.clear();
        std::set<int> way;
        count(n, way);
    }

    // ---- Flow ----

    void keep(const Node& n, const std::vector<Pin>& outs) {
        for (const Pin& o : outs) if (kept_.contains({n.id, o.name})) line("self._" + local(n, o.name) + " = " + output(n, o), n.id);
    }

    // Everything that follows an output, or `pass`.
    void follow(const Node& n, const std::string& output, bool needed = true) {
        const auto   next  = flow_.find({n.id, output});
        const size_t lines = body_->real();
        if (next != flow_.end()) act(*next->second);
        if (needed && body_->real() == lines) line("pass", n.id);
    }
    void branch(const Node& n, const std::string& output) {
        const auto known = known_;
        ++depth_;
        follow(n, output);
        --depth_;
        known_ = known;  // what happens in there may not have happened afterwards
    }
    // Makes a function of its own, which can be called later or from several places. Returns what it has to get.
    std::string method(const std::string& name, const Node& n, const std::string& output) {
        if (planned_.insert(name).second) todo_.push_back({name, &n, output});
        std::string arguments;
        const auto  needs = needs_[name];
        for (const Key& key : needs) {
            if (known_.contains(key.first) || (!method_.empty() && given_[method_].contains(key))) given_[name].insert(key);
            if (!given_[name].contains(key)) continue;
            const Node& from = *g_.find(key.first);
            for (const Pin& o : outputs(g_, from)) if (o.name == key.second) arguments += (arguments.empty() ? "" : ", ") + this->output(from, o);
        }
        return arguments;
    }

    void act(const Node& first) {
        if (++nested_ > 100) problem(first.id, "too much is nested here");
        else for (const Node* n = &first; n;) n = step(*n);
        --nested_;
    }
    const Node* after(const Node& n, const std::string& output) const {
        const auto next = flow_.find({n.id, output});
        return next == flow_.end() ? nullptr : next->second;
    }

    // Writes one node, with everything that happens within it. Returns the one after it.
    const Node* step(const Node& n) {
        const Kind* k = findKind(n.kind);
        if (!k || k->sort != Kind::Sort::Action) return nullptr;
        if (comes_[n.id] > 1 && writing_ != n.id) {  // several ways lead here
            const std::string name = "_then_" + std::to_string(n.id);
            line("self." + name + "(" + method(name, n, "") + ")", n.id);
            return nullptr;
        }
        writing_ = 0;
        did(n);
        begin(n);
        const auto pins = inputs(g_, n);
        const auto in   = [&](const char* name) { for (const Pin& p : pins) if (p.name == name) return input(n, p); return std::string("None"); };
        const std::string id = std::to_string(n.id);
        if (k->id == "if") {
            const std::string condition = in("condition");
            const bool        yes = flow_.contains({n.id, "yes"}), no = flow_.contains({n.id, "no"});
            if (!yes && no) {
                line("if not " + (atomic(condition) ? condition : "(" + condition + ")") + ":", n.id);
                branch(n, "no");
                return nullptr;
            }
            line("if " + condition + ":", n.id);
            branch(n, "yes");
            if (!no) return nullptr;
            line("else:", n.id);
            branch(n, "no");
            return nullptr;
        }
        if (k->id == "sequence") {
            follow(n, "first", false);
            follow(n, "second", false);
            return after(n, "third");
        }
        if (k->id == "wait") {
            const std::string seconds = in("seconds");
            if (!after(n, "then")) return nullptr;
            const std::string arguments = method("_after_" + id, n, "then"), function = "self._after_" + id;
            line("game.after(" + seconds + ", " + (arguments.empty() ? function : "functools.partial(" + function + ", " + arguments + ")") + ")", n.id);
            return nullptr;
        }
        if (k->id == "once") {
            state_["_done_" + id] = "False";
            line("if not self._done_" + id + ":", n.id);
            ++depth_, line("self._done_" + id + " = True", n.id), --depth_;
            branch(n, "then");
            return nullptr;
        }
        if (k->id == "cooldown") {
            state_["_last_" + id] = "-1e9";
            line("if game.time - self._last_" + id + " >= " + in("seconds") + ":", n.id);
            ++depth_, line("self._last_" + id + " = game.time", n.id), --depth_;
            branch(n, "then");
            return nullptr;
        }
        if (k->id == "alternate") {
            state_["_turn_" + id] = "False";
            line("self._turn_" + id + " = not self._turn_" + id, n.id);
            line("if self._turn_" + id + ":", n.id);
            branch(n, "one");
            line("else:", n.id);
            branch(n, "other");
            return nullptr;
        }
        if (k->id == "repeat" || k->id == "for_each") {
            const bool        times = k->id == "repeat";
            const std::string item  = local(n, times ? "number" : "item"), list = in(times ? "times" : "list");
            line("for " + item + " in " + (times ? "range(int(" + list + "))" : "list(" + list + ")") + ":", n.id);
            const auto known = known_;
            known_.insert(n.id);
            ++depth_, keep(n, outputs(g_, n)), --depth_;
            branch(n, "each");
            known_ = known;
            return after(n, "done");
        }
        if (k->id == "while") {
            // What it depends on has to be worked out again each time.
            line("while True:", n.id);
            ++depth_;
            const std::string condition = in("condition");
            line("if not " + (atomic(condition) ? condition : "(" + condition + ")") + ":", n.id);
            ++depth_, line("break", n.id), depth_ -= 2;
            branch(n, "each");
            return after(n, "done");
        }
        if (k->id == "python") {
            const std::string a = in("a"), b = in("b"), c = in("c");
            line("a, b, c, value = " + a + ", " + b + ", " + c + ", None", n.id);
            const json  v    = valueOf(n, "code");
            std::string code = v.is_string() ? v.get<std::string>() : k->input("code")->value.get<std::string>(), one;
            std::erase(code, '\r');
            for (const char ch : code + "\n") {
                if (ch != '\n') one += ch;
                else line(std::exchange(one, {}), n.id);
            }
            if (std::any_of(g_.links.begin(), g_.links.end(), [&](const Link& l) { return l.from == n.id && l.output == "value"; })) line(local(n, "value") + " = value", n.id);
        } else {
            std::string code = fill(n, k->code);
            if (code.find('$') != std::string::npos) {
                const auto result = std::find_if(k->out.begin(), k->out.end(), [](const Pin& p) { return p.code == "$"; });
                const bool wanted = std::any_of(g_.links.begin(), g_.links.end(), [&](const Link& l) { return l.from == n.id && l.output != "then"; });
                if (wanted || !code.starts_with("$ = ")) code.replace(code.find('$'), 1, local(n, result == k->out.end() ? "result" : result->name));
                else code.erase(0, 4);
            }
            line(code, n.id);
        }
        known_.insert(n.id);
        keep(n, outputs(g_, n));
        return after(n, "then");
    }

    // ---- The whole ----

    struct Method {
        std::string name;
        const Node* node;
        std::string output;  // what follows this; "" = the node itself
    };

    void write(const std::string& head, const Lines& lines, int node = 0, const std::string& above = {}) {
        put("");
        if (!above.empty()) put("    " + above, node);
        put("    def " + head + ":", node);
        for (const auto& [text, from] : lines.list) put(text.empty() ? text : "        " + text, from);
        if (lines.real() == 0) put("        pass", node);
    }

    void module() {
        for (const Problem& p : fixed_) problem(p.node, p.text);
        state_.clear();
        method_.clear();
        std::map<std::string, Lines> hosts;
        std::vector<std::string>     order;
        const auto host = [&](const std::string& name) -> Lines& {
            if (!hosts.contains(name)) order.push_back(name);
            return hosts[name];
        };
        struct Own { std::string head, above; Lines lines; int node; };
        std::vector<Own>      own;
        std::set<std::string> functions;
        if (std::any_of(g_.variables.begin(), g_.variables.end(), [](const Variable& v) { return v.type == Type::Any; })) {
            body_ = &host("__init__");
            for (const Variable& v : g_.variables) if (v.type == Type::Any) line("self." + v.name + " = []");
        }
        for (const Node& n : g_.nodes) {
            const Kind* k = findKind(n.kind);
            if (!k || k->sort != Kind::Sort::Event) continue;
            depth_ = 0;
            known_ = {n.id};
            begin(n);
            if (k->id == "every") {
                const std::string name = "_every_" + std::to_string(n.id);
                body_ = &host("start");
                line("game.every(" + literal(*k->input("seconds"), valueOf(n, "seconds"), n.id) + ", self." + name + ")", n.id);
                own.push_back({name + "(self)", "", {}, n.id});
                body_ = &own.back().lines;
                did(n);
                follow(n, "then", false);
                continue;
            }
            if (k->id == "function") {
                const std::string name = literal(*k->input("name"), valueOf(n, "name"), n.id), runs = literal(*k->input("runs"), valueOf(n, "runs"), n.id);
                if (!functions.insert(name).second || name.starts_with("_") || name.starts_with("on_") || name == "start" || name == "update" || name == "fixed_update" || name.find('.') != std::string::npos ||
                    std::any_of(g_.variables.begin(), g_.variables.end(), [&](const Variable& v) { return v.name == name; })) problem(n.id, "the function needs another name");
                own.push_back({name + "(self, value=None)", runs == "\"on the server\"" ? "@on_server" : runs == "\"on the server, anybody\"" ? "@on_server(anybody=True)" : runs == "\"for everybody\"" ? "@on_everybody" : runs == "\"for its owner\"" ? "@on_owner" : "", {}, n.id});
                body_ = &own.back().lines;
                did(n);
                keep(n, outputs(g_, n));
                follow(n, "then", false);
                continue;
            }
            const size_t      colon = k->code.find(": ");
            const std::string name  = k->code.substr(0, colon);
            body_ = &host(name);
            bool guarded = false;
            if (colon != std::string::npos) {
                // Without a name, everything counts.
                const Pin& p = k->in.front();
                const json v = valueOf(n, p.name), text = v.is_null() ? p.value : v;
                if (name == "update" || !(text.is_string() && text.get<std::string>().empty())) {
                    line("if " + fill(n, k->code.substr(colon + 2)) + ":", n.id);
                    ++depth_;
                    guarded = true;
                }
            }
            did(n);
            keep(n, outputs(g_, n));
            follow(n, "then", guarded);
        }
        // What waits, and where several ways meet. More can come up meanwhile.
        for (size_t i = 0; i < todo_.size(); ++i) {
            const Method m = todo_[i];
            own.push_back({m.name, "", {}, m.node->id});
            body_   = &own.back().lines;
            method_ = m.name;
            depth_ = 0;
            known_.clear();
            if (m.output.empty()) writing_ = m.node->id, act(*m.node);
            else follow(*m.node, m.output, false);
            std::string parameters = "(self";
            for (const Key& key : needs_[m.name]) if (given_[m.name].contains(key)) parameters += ", " + local(*g_.find(key.first), key.second);
            own.back().head += parameters + ")";
        }

        const auto uses = [&](const char* what) {
            const auto in = [&](const Lines& l) { return std::any_of(l.list.begin(), l.list.end(), [&](const auto& x) { return x.first.find(what) != std::string::npos; }); };
            return std::any_of(hosts.begin(), hosts.end(), [&](const auto& h) { return in(h.second); }) || std::any_of(own.begin(), own.end(), [&](const Own& o) { return in(o.lines) || o.above.find(what) != std::string::npos; });
        };
        for (const char* m : {"functools", "math", "random"}) if (uses((std::string(m) + ".").c_str())) put(std::string("import ") + m);
        std::string imports = "from oryn import Entity, Script, Vec3, game, input";
        for (const char* f : {"on_everybody", "on_owner", "on_server"}) if (uses((std::string("@") + f).c_str())) imports += std::string(", ") + f;
        put(imports);
        put("");
        put("");
        if (uses("_text(")) {  // 3 instead of 3.0
            put("def _text(value):");
            put("    return f\"{round(value, 3):.15g}\" if isinstance(value, float) else str(value)");
            put("");
            put("");
        }
        if (uses("_name(")) {
            put("def _name(entity):");
            put("    return entity.name if entity is not None else \"nothing\"");
            put("");
            put("");
        }
        put("class " + name_ + "(Script):");
        std::string about = g_.description;
        std::erase(about, '\r');
        for (size_t at = 0; (at = about.find("\"\"\"", at)) != std::string::npos;) about.replace(at, 3, "'''");
        if (!about.empty() && (about.back() == '"' || about.back() == '\\')) about += ' ';
        for (size_t at = 0; (at = about.find('\\', at)) != std::string::npos; at += 2) about.insert(at, 1, '\\');
        std::replace(about.begin(), about.end(), '\n', ' ');
        put("    \"\"\"" + (about.empty() ? std::string("Made as a graph.") : about) + "\"\"\"");
        if (g_.everywhere) put("    everywhere = True");
        std::string shared;
        for (const Variable& v : g_.variables) if (v.shared) shared += quoted(v.name) + ", ";
        if (!shared.empty()) put("    shared = (" + shared + ")");
        for (const Variable& v : g_.variables) {
            if (v.type == Type::Any) continue;  // a list, for each its own
            std::string code = v.type == Type::Entity ? "None" : literal({v.name, v.type, zero(v.type)}, v.value, 0);
            // Numbers are not only whole ones because their first value is.
            if (v.type == Type::Number && code.find_first_of(".e") == std::string::npos) code += ".0";
            // Whatever has to be worked out is not shown.
            if (!v.shown) code = v.type == Type::Number ? "float(" + code + ")" : v.type == Type::Bool ? "bool(" + code + ")" : v.type == Type::Text ? "str(" + code + ")" : v.type == Type::Vector ? "Vec3(*" + code.substr(4) + ")" : code;
            std::string hint = v.hint;
            std::replace_if(hint.begin(), hint.end(), [](char c) { return c == '\n' || c == '\r'; }, ' ');
            put("    " + v.name + (v.type == Type::Entity && v.shown ? ": Entity | None" : "") + " = " + (v.type == Type::Entity && !v.shown ? "(None)" : code) + (hint.empty() ? "" : "  # " + hint));
        }
        for (const auto& [name, value] : state_) put("    " + name + " = " + value);
        for (const Key& k : kept_) put("    _" + k.second + "_" + std::to_string(k.first) + " = None");
        for (const std::string& name : order) {
            const Lines& l = hosts[name];
            write(name + (name == "update" || name == "fixed_update" ? "(self, dt)" : name == "start" || name == "on_destroy" || name == "on_load" || name == "__init__" ? "(self)" : "(self, event)"), l);
        }
        for (const Own& o : own) write(o.head, o.lines, o.node, o.above);
        if (order.empty() && own.empty() && g_.variables.empty() && state_.empty()) put("    pass");
    }

    const Graph&                     g_;
    std::string                      name_;
    bool                             watched_ = false;
    int                              real_    = 0;  // lines that are there without being watched, too
    Python                           out_;
    std::vector<Problem>             fixed_;
    std::map<Key, Source>            data_;   // what leads to an input
    std::map<Key, const Node*>       flow_;   // what follows an output
    std::map<int, int>               comes_;  // how many ways lead to a node
    std::set<Key>                    kept_, keptNow_;  // outputs that are needed elsewhere
    std::map<std::string, std::set<Key>> needs_, given_;  // what functions need from elsewhere, and what they get when they are called
    std::map<std::string, std::string> state_;  // what nodes remember, and its value at first
    std::vector<Method>              todo_;
    std::set<std::string>            planned_;
    // While something is written:
    Lines*                           body_    = nullptr;
    size_t                           depth_   = 0;
    size_t                           nested_  = 0;
    std::string                      method_;  // the function, if it is one of ours
    int                              writing_ = 0;  // the node whose function has just begun
    std::set<int>                    known_;        // whose outputs are there
    std::map<int, std::string>       held_;         // values that this node uses more than once
    std::map<int, int>               uses_;
    std::set<int>                    open_;
};

}  // namespace

const char* typeName(Type type) { return kTypes[static_cast<size_t>(type)]; }
std::optional<Type> typeOf(const std::string& name) {
    for (int i = 0; i < static_cast<int>(Type::Count); ++i) if (name == kTypes[i]) return static_cast<Type>(i);
    return {};
}

json zero(Type type) {
    switch (type) {
        case Type::Number: return 0.0;
        case Type::Bool:   return false;
        case Type::Text:   return "";
        case Type::Vector: return json::array({0.0, 0.0, 0.0});
        default:           return nullptr;
    }
}

std::string Pin::label() const {
    std::string s = name;
    std::replace(s.begin(), s.end(), '_', ' ');
    return s;
}
const Pin* Kind::input(const std::string& name) const {
    for (const Pin& p : in) if (p.name == name) return &p;
    return nullptr;
}
const Pin* Kind::output(const std::string& name) const {
    for (const Pin& p : out) if (p.name == name) return &p;
    return nullptr;
}

const std::vector<Kind>& kinds() {
    static const std::vector<Kind> list = [] {
        std::vector<Kind> all;
        for (const auto& [category, rows] : kTable) for (const Row& r : rows) all.push_back(kindOf(r, category));
        return all;
    }();
    return list;
}
const Kind* findKind(const std::string& id) {
    static const std::map<std::string, const Kind*> map = [] {
        std::map<std::string, const Kind*> m;
        for (const Kind& k : kinds()) m[k.id] = &k;
        return m;
    }();
    const auto it = map.find(id);
    return it == map.end() ? nullptr : it->second;
}

Node* Graph::find(int id) {
    for (Node& n : nodes) if (n.id == id) return &n;
    return nullptr;
}
const Node* Graph::find(int id) const { return const_cast<Graph*>(this)->find(id); }
int         Graph::freeId() const {
    int id = 1;
    for (const Node& n : nodes) id = std::max(id, n.id + 1);
    return id;
}

// ---- Files ----

Graph read(const std::string& text) {
    if (!SceneJson::harmless(text)) throw std::runtime_error("this is not valid JSON");
    const json j = jsontext::parse<json>(text);
    if (!j.is_object()) throw std::runtime_error("this is not a graph");
    const auto known = [](const json& o, std::initializer_list<const char*> keys, const char* what) {
        if (!o.is_object()) throw std::runtime_error(std::string("a ") + what + " has to be an object");
        for (const auto& [key, unused] : o.items()) if (std::none_of(keys.begin(), keys.end(), [&](const char* k) { return key == k; })) throw std::runtime_error("unknown property \"" + key + "\" of a " + what);
    };
    known(j, {"version", "description", "everywhere", "variables", "nodes", "links"}, "graph");
    if (j.value("version", 1) > 1) throw std::runtime_error("the graph was made with a newer version of the engine");
    Graph g;
    g.description = j.value("description", "");
    g.everywhere  = j.value("everywhere", false);
    for (const json& v : j.value("variables", json::array())) {
        known(v, {"name", "type", "value", "hint", "shown", "shared"}, "variable");
        Variable x;
        x.name = v.at("name").get<std::string>();
        const std::string type = v.value("type", "number");
        const auto        t    = type == "list" ? Type::Any : typeOf(type).value_or(Type::Flow);
        if (t == Type::Flow || t == Type::Word || t == Type::Code || type == "any") throw std::runtime_error("the variable \"" + x.name + "\" has the unknown type \"" + type + "\"; there are number, bool, text, vector, entity and list");
        x.type   = t;
        x.value  = v.contains("value") && !v["value"].is_null() ? v["value"] : zero(t);
        x.hint   = v.value("hint", "");
        x.shown  = v.value("shown", true);
        x.shared = v.value("shared", false);
        g.variables.push_back(std::move(x));
    }
    for (const json& n : j.value("nodes", json::array())) {
        known(n, {"id", "kind", "at", "values", "note"}, "node");
        Node x;
        x.id   = n.at("id").get<int>();
        x.kind = n.at("kind").get<std::string>();
        x.note = n.value("note", "");
        if (n.contains("at")) {
            const auto at = n["at"].get<std::vector<float>>();
            if (at.size() != 2) throw std::runtime_error("\"at\" of a node has 2 numbers");
            x.at = {at[0], at[1]};
        }
        if (n.contains("values")) {
            if (!n["values"].is_object()) throw std::runtime_error("\"values\" of a node is an object");
            for (const auto& [key, value] : n["values"].items()) x.values[key] = value;
        }
        g.nodes.push_back(std::move(x));
    }
    for (const json& l : j.value("links", json::array())) {
        // ["3.then", "4.do"]
        if (!l.is_array() || l.size() != 2 || !l[0].is_string() || !l[1].is_string()) throw std::runtime_error("a link looks like [\"3.then\", \"4.do\"]");
        const auto end = [](const std::string& s) {
            const size_t dot = s.find('.');
            if (dot == std::string::npos || dot == 0 || dot > 9 || !std::all_of(s.begin(), s.begin() + static_cast<std::ptrdiff_t>(dot), [](char c) { return c >= '0' && c <= '9'; })) throw std::runtime_error("\"" + s + "\" should be the id of a node, a dot and the name of its input or output");
            return std::pair(std::stoi(s.substr(0, dot)), s.substr(dot + 1));
        };
        const auto [from, output] = end(l[0].get<std::string>());
        const auto [to, input]    = end(l[1].get<std::string>());
        g.links.push_back({from, output, to, input});
    }
    if (g.nodes.size() > 1000 || g.links.size() > 10000 || g.variables.size() > 500) throw std::runtime_error("the graph is too large; share the work between several");
    return g;
}

std::string write(const Graph& g) {
    // One line for each, so that changes can be compared.
    std::string out  = "{\n  \"version\": 1";
    const auto  list = [&](const char* name, const std::vector<json>& items) {
        if (items.empty()) return;
        out += std::string(",\n  \"") + name + "\": [";
        for (size_t i = 0; i < items.size(); ++i) out += (i ? ",\n    " : "\n    ") + items[i].dump();
        out += "\n  ]";
    };
    if (!g.description.empty()) out += ",\n  \"description\": " + json(g.description).dump();
    if (g.everywhere) out += ",\n  \"everywhere\": true";
    std::vector<json> items;
    for (const Variable& v : g.variables) {
        json x = {{"name", v.name}, {"type", v.type == Type::Any ? "list" : typeName(v.type)}};
        if (v.type != Type::Any && v.type != Type::Entity) x["value"] = v.value;
        if (!v.hint.empty()) x["hint"] = v.hint;
        if (!v.shown) x["shown"] = false;
        if (v.shared) x["shared"] = true;
        items.push_back(std::move(x));
    }
    list("variables", items);
    items.clear();
    for (const Node& n : g.nodes) {
        json x = {{"id", n.id}, {"kind", n.kind}};
        if (n.at) x["at"] = {std::round(n.at->x), std::round(n.at->y)};
        for (const auto& [key, value] : n.values) x["values"][key] = value;
        if (!n.note.empty()) x["note"] = n.note;
        items.push_back(std::move(x));
    }
    list("nodes", items);
    items.clear();
    for (const Link& l : g.links) items.push_back(json::array({std::to_string(l.from) + "." + l.output, std::to_string(l.to) + "." + l.input}));
    list("links", items);
    return out + "\n}\n";
}

// ---- Editing ----

std::vector<Pin> inputs(const Graph& g, const Node& n) {
    const Kind* k = findKind(n.kind);
    if (!k) return {};
    std::vector<Pin> pins = k->in;
    if (ofVariable(n.kind)) {
        const Variable* v = variableOf(g, n);
        for (Pin& p : pins) {
            if (p.name == "variable") for (const Variable& x : g.variables) p.choices.push_back(x.name);
            if (p.name == "value" && v) p.type = v->type, p.value = zero(v->type);
        }
    }
    return pins;
}
std::vector<Pin> outputs(const Graph& g, const Node& n) {
    const Kind* k = findKind(n.kind);
    if (!k) return {};
    std::vector<Pin> pins = k->out;
    if (n.kind == "get") if (const Variable* v = variableOf(g, n)) pins[0].type = v->type;
    return pins;
}

bool fits(Type from, Type to) {
    if ((from == Type::Flow) != (to == Type::Flow)) return false;
    if (from == to || from == Type::Any || to == Type::Any || to == Type::Text || to == Type::Bool) return true;
    return (from == Type::Entity && to == Type::Vector) || (from == Type::Bool && to == Type::Number) || (from == Type::Number && to == Type::Vector);
}

std::string connect(Graph& g, const Link& l) {
    const Node *a = g.find(l.from), *b = g.find(l.to);
    if (!a || !b) return "there is no such node";
    if (a == b) return "a node cannot lead to itself";
    const auto outs = outputs(g, *a), ins = inputs(g, *b);
    const auto o = std::find_if(outs.begin(), outs.end(), [&](const Pin& p) { return p.name == l.output; }), i = std::find_if(ins.begin(), ins.end(), [&](const Pin& p) { return p.name == l.input; });
    if (o == outs.end() || i == ins.end() || i->fixed) return "nothing can be linked there";
    if (!fits(o->type, i->type)) return std::format("\"{}\" needs a {}, not a {}", i->label(), typeName(i->type), typeName(o->type));
    const bool flow = o->type == Type::Flow;
    if (!flow) {  // values that need each other would never be ready
        std::set<int>    seen;
        std::vector<int> todo{l.from};
        while (!todo.empty()) {
            const int id = todo.back();
            todo.pop_back();
            if (id == l.to && findKind(b->kind)->sort == Kind::Sort::Value) return "it would need its own result";
            if (!seen.insert(id).second || findKind(g.find(id)->kind)->sort != Kind::Sort::Value) continue;
            for (const Link& x : g.links) if (x.to == id && g.find(x.from) && findKind(g.find(x.from)->kind)) todo.push_back(x.from);
        }
    }
    // An output of the flow leads to one place, and an input gets one value.
    std::erase_if(g.links, [&](const Link& x) { return flow ? x.from == l.from && x.output == l.output : x.to == l.to && x.input == l.input; });
    g.links.push_back(l);
    return "";
}

void remove(Graph& g, int node) {
    std::erase_if(g.links, [&](const Link& l) { return l.from == node || l.to == node; });
    std::erase_if(g.nodes, [&](const Node& n) { return n.id == node; });
}

void rename(Graph& g, std::string variable, std::string name) {
    for (Variable& v : g.variables) if (v.name == variable) v.name = name;
    for (Node& n : g.nodes) if (ofVariable(n.kind)) if (const auto it = n.values.find("variable"); it != n.values.end() && it->second == variable) it->second = name;
}

glm::vec2 sizeOf(const Graph& g, const Node& n) {
    return {kWidth, kTitle + kRow * static_cast<float>(std::max<size_t>(std::max(inputs(g, n).size(), outputs(g, n).size()), 1)) + 8.0f};
}

void arrange(Graph& g) {
    if (std::all_of(g.nodes.begin(), g.nodes.end(), [](const Node& n) { return n.at.has_value(); })) return;
    // Each event with everything that follows it, in columns from left to right; values just before what needs them.
    std::set<int> seen;
    float         top = 0.0f;
    for (const Node& n : g.nodes) if (n.at) top = std::max(top, n.at->y + sizeOf(g, n).y + 60.0f);
    const auto isValue = [&](int id) {
        const Node* n = g.find(id);
        const Kind* k = n ? findKind(n->kind) : nullptr;
        return k && k->sort == Kind::Sort::Value;
    };
    const auto group = [&](int root) {
        std::map<int, int>       column;
        std::vector<int>         order{root};
        std::vector<const Link*> forward;
        seen.insert(root);
        for (size_t i = 0; i < order.size(); ++i) for (const Link& l : g.links) {  // the flow, in the order in which it comes
            if (l.from != order[i] || isValue(l.from) || !g.find(l.to) || isValue(l.to) || seen.contains(l.to)) continue;
            const auto outs = outputs(g, *g.find(l.from));
            if (std::none_of(outs.begin(), outs.end(), [&](const Pin& p) { return p.name == l.output && p.type == Type::Flow; })) continue;
            seen.insert(l.to);
            order.push_back(l.to);
            forward.push_back(&l);
        }
        for (size_t i = 0; i < order.size(); ++i) for (const Link& l : g.links) {
            if (l.to != order[i] || !isValue(l.from) || seen.contains(l.from)) continue;
            seen.insert(l.from);
            order.push_back(l.from);
        }
        // As far to the left as what leads there allows, and then values as far to the right as those who need them allow.
        for (const Link& l : g.links) if (isValue(l.from) || isValue(l.to)) forward.push_back(&l);
        for (const int id : order) column[id] = 0;
        const auto last = static_cast<int>(order.size());
        for (int round = 0; round < last; ++round) {
            bool changed = false;
            for (const Link* l : forward) {
                const auto a = column.find(l->from), b = column.find(l->to);
                if (a == column.end() || b == column.end() || b->second > a->second || a->second >= last) continue;
                b->second = a->second + 1;
                changed   = true;
            }
            if (!changed) break;
        }
        for (const int id : order) if (isValue(id)) {
            int first = last + 1;
            for (const Link* l : forward) if (l->from == id && column.contains(l->to)) first = std::min(first, column[l->to]);
            if (first <= last) column[id] = std::max(column[id], first - 1);
        }
        std::map<int, float> next;
        float                bottom = top, row = top;
        for (const int id : order) if (!isValue(id)) row = std::max(row, top + sizeOf(g, *g.find(id)).y + 30.0f);  // values are beneath the flow
        for (const int id : order) {
            Node& n = *g.find(id);
            if (n.at) continue;
            float& y = next.try_emplace(column[id], top).first->second;
            if (isValue(id)) y = std::max(y, row);
            n.at     = {static_cast<float>(column[id]) * (kWidth + 70.0f), y};
            y += sizeOf(g, n).y + 30.0f;
            bottom = std::max(bottom, y);
        }
        top = bottom + 30.0f;
    };
    std::vector<int> ids;
    for (const Node& n : g.nodes) ids.push_back(n.id);
    for (const int id : ids) if (const Kind* k = findKind(g.find(id)->kind); k && k->sort == Kind::Sort::Event && !seen.contains(id)) group(id);
    for (const int id : ids) if (!isValue(id) && !seen.contains(id)) group(id);
    for (const int id : ids) if (!seen.contains(id)) group(id);
}

Python translate(const Graph& g, const std::string& fileName, bool watched) { return Translator(g, fileName, watched).run(); }

std::string titleOf(const Graph& g, int node) {
    const Node* n = g.find(node);
    const Kind* k = n ? findKind(n->kind) : nullptr;
    return node == 0 ? "" : std::format("node {} ({})", node, k ? k->title : n ? n->kind : "?");
}

std::string className(const std::string& fileName) {
    std::string name;
    bool        upper = true;
    for (const char c : fileName.substr(0, fileName.rfind('.'))) {  // my_door.py -> MyDoor
        if (!std::isalnum(static_cast<unsigned char>(c)) || static_cast<unsigned char>(c) > 127) {
            upper = true;
            continue;
        }
        name += upper ? static_cast<char>(std::toupper(static_cast<unsigned char>(c))) : c;
        upper = false;
    }
    if (name.empty() || std::isdigit(static_cast<unsigned char>(name[0]))) name = "Script" + name;
    return name == "Script" ? "MyScript" : name;
}

std::string starter() {
    Graph g;
    g.variables = {{"speed", Type::Number, 90.0, "degrees per second"}};
    g.nodes     = {{1, "update", glm::vec2(0, 0)}, {2, "get", glm::vec2(0, 130), {{"variable", "speed"}}}, {3, "calculate", glm::vec2(270, 100), {{"operation", "*"}}}, {4, "rotate", glm::vec2(540, 0)}};
    g.links     = {{1, "then", 4, "do"}, {2, "value", 3, "a"}, {1, "seconds", 3, "b"}, {3, "result", 4, "degrees"}};
    return write(g);
}

}  // namespace graph
