# The part of the module oryn that is easier to write in Python. Runs inside the engine, in the namespace of that module.
import ast as _ast
import collections as _collections
import enum as _enum
import functools as _functools
import json as _json
import linecache as _linecache
import math as _math
import os as _os
import sys as _sys
import traceback as _traceback
import types as _types

_CALLBACKS = ("start", "update", "fixed_update", "on_collision", "on_collision_end", "on_trigger_enter", "on_trigger_exit",
              "on_animation", "on_sound_end", "on_joint_break", "on_arrive", "on_click", "on_change", "on_setting",
              "on_connected", "on_disconnected", "on_player_join", "on_player_leave", "on_message", "on_load", "on_destroy")
_folders = set()
_places = {}  # of .graph files: for each line of the Python that they became, the node that it comes from


class Script:
    """Base class of all scripts. See oryn.pyi."""
    entity = None


class _Output:
    """print() writes to the events of the game."""
    encoding = "utf-8"

    def __init__(self):
        self._line = ""

    def write(self, text):
        self._line += str(text)
        *lines, self._line = self._line.split("\n")
        for line in lines:
            _print(line)
        return len(text)

    def flush(self):
        if self._line:
            _print(self._line)
            self._line = ""

    def isatty(self):
        return False


_sys.stdout = _sys.stderr = _Output()


class _GraphError(Exception):
    pass


def _place(path, line, function=""):
    file, places = _os.path.basename(path), _places.get(path, ())
    if line and line <= len(places):
        return f"{file}, {places[line - 1]}: " if places[line - 1] else f"{file}: "
    return f"{file}, line {line}{function}: "


def _problem(error):
    if isinstance(error, _GraphError):
        return str(error), str(error)
    where = ""
    if isinstance(error, SyntaxError) and error.filename:
        where = _place(error.filename, error.lineno)
    else:
        for frame in reversed(_traceback.extract_tb(error.__traceback__)):
            if frame.filename.startswith("<") or _os.path.dirname(frame.filename) not in _folders:
                continue
            function = "" if frame.name == "<module>" else f", in {frame.name}"
            where = _place(frame.filename, frame.lineno, function)
            break
    message = error.msg if isinstance(error, SyntaxError) else str(error)
    summary = where + type(error).__name__ + (": " + message if message else "")
    details = [line for line in _traceback.format_exception(error) if '"<oryn>"' not in line]
    return summary, "".join(details).rstrip()


def _forget_modules():
    """So that changed files are read again."""
    _linecache.checkcache()
    for name, module in list(_sys.modules.items()):
        file = getattr(module, "__file__", None)
        if file and _os.path.dirname(file) in _folders:
            del _sys.modules[name]


def _read(path):
    if not path.endswith(".graph"):
        with open(path, encoding="utf-8-sig") as f:
            return f.read()
    try:
        source, _places[path], problem = _graph(path)
    except Exception as error:
        problem = str(error)
    if problem:
        raise _GraphError(f"{_os.path.basename(path)}, {problem}")
    _linecache.cache[path] = (len(source), None, source.splitlines(True), path)  # for the details of errors
    return source


def _never_begun(source, path):
    """Calls such as self.open() that stand alone, although open() has yield in it. That is easily forgotten, and Python says nothing."""
    try:
        tree = _ast.parse(source, path)
    except (SyntaxError, ValueError, RecursionError, MemoryError):
        return []
    found = []
    for c in tree.body:
        if not isinstance(c, _ast.ClassDef):
            continue
        slow = set()
        for f in c.body:
            if isinstance(f, _ast.FunctionDef) and not f.decorator_list:
                todo = list(f.body)
                while todo:
                    n = todo.pop()
                    if isinstance(n, (_ast.Yield, _ast.YieldFrom)):
                        slow.add(f.name)
                        break
                    if not isinstance(n, (_ast.FunctionDef, _ast.AsyncFunctionDef, _ast.Lambda, _ast.ClassDef)):
                        todo.extend(_ast.iter_child_nodes(n))
        for n in _ast.walk(c) if slow else ():
            if isinstance(n, _ast.Expr) and isinstance(n.value, _ast.Call) and isinstance(n.value.func, _ast.Attribute):
                f = n.value.func
                if f.attr in slow and isinstance(f.value, _ast.Name) and f.value.id == "self":
                    found.append((n.lineno, f.attr))
    return found


def _load(path):
    """Runs a file and returns its class."""
    folder, file = _os.path.split(path)
    name = file.removesuffix(".py")
    if folder not in _folders:
        _folders.add(folder)
        _sys.path.append(folder)  # so that scripts can import each other
    module = _sys.modules.get(name)
    if module is None or _os.path.normcase(getattr(module, "__file__", None) or "") != _os.path.normcase(path):
        source = _read(path)
        module = _types.ModuleType(name)
        module.__file__ = path
        own = name not in _sys.stdlib_module_names and name not in _sys.builtin_module_names and name != "oryn"
        if own:
            _sys.modules[name] = module
        if "yield" in source:
            for line, function in _never_begun(source, path):
                _print(f"{_place(path, line)}{function}() has yield in it, so nothing happens until it is run: game.run(self.{function}())")
        try:
            exec(compile(source, path, "exec"), module.__dict__)
        except BaseException:
            if own:
                del _sys.modules[name]
            raise
    classes = [c for c in vars(module).values()
               if isinstance(c, type) and issubclass(c, Script) and c is not Script and c.__module__ == name]
    if not classes:
        raise TypeError(f"{file} has no class that derives from oryn.Script")
    if _watched and _watched.path == path:
        _watched.begin(module)
    return classes[-1]


# ---- Graphs that are watched while they run ----

class _Watched:
    """Its functions get other code, which does the same and says so. Scripts that run already go on with their values, and nothing is slower afterwards."""
    def __init__(self, path):
        self.path, self.module, self.codes = path, None, []
        self.scripts, self.shown = {}, 0  # by the id of the object: [nodes, values, when it ran last]

    def begin(self, module):
        if self.module is module:
            return
        self.end()
        self.module, self.scripts = module, {}
        try:
            source, lines = _graph_watched(self.path)
            tree = _ast.parse(source, self.path)
            for n in _ast.walk(tree):
                if hasattr(n, "lineno"):  # errors are in the lines that people know
                    n.lineno, n.end_lineno, n.col_offset, n.end_col_offset = lines[n.lineno - 1], lines[n.end_lineno - 1], -1, -1
            made = compile(tree, self.path, "exec")
        except Exception:
            return  # it has a mistake, which is reported where it is loaded
        for c in list(vars(module).values()):
            if not isinstance(c, type) or c.__module__ != module.__name__:
                continue
            for body in made.co_consts:
                if isinstance(body, _types.CodeType) and body.co_name == c.__name__:
                    codes = {f.co_name: f for f in body.co_consts if isinstance(f, _types.CodeType)}
                    for name, f in vars(c).items():
                        f = getattr(f, "_elsewhere", (None, None, f))[2]
                        if isinstance(f, _types.FunctionType) and name in codes and f.__code__.co_freevars == codes[name].co_freevars:
                            self.codes.append((f, f.__code__))
                            f.__code__ = codes[name]
        module._did, module._saw = self.did, self.saw

    def end(self):
        for f, code in self.codes:
            f.__code__ = code
        self.module, self.codes = None, []

    def _of(self, script):
        i = script.entity.id
        seen = self.scripts.get(i)
        if seen is None:
            if len(self.scripts) >= 500:  # such as shots, of which there are always new ones
                del self.scripts[next(iter(self.scripts))]
            seen = self.scripts[i] = [{}, {}, 0.0]
        return seen

    def did(self, script, node):
        seen = self._of(script)
        now = seen[2] = game.time
        times = seen[0].get(node)
        if times:
            times[0] += 1
            times[1] = now
        else:
            seen[0][node] = [1, now]

    def saw(self, script, node, output, value):
        self._of(script)[1][node, output] = value if type(value) in (int, float, bool, str) else _in_short(value)
        return value


def _in_short(value):
    if value is None:
        return "nothing"
    if isinstance(value, bool):
        return "yes" if value else "no"
    if isinstance(value, float):
        return f"{value:.4g}"
    try:
        if isinstance(value, Vec3):
            return f"{value.x:.3g}, {value.y:.3g}, {value.z:.3g}"
        if isinstance(value, Entity):
            return value.name
        if isinstance(value, (list, tuple)):
            return f"{len(value)}: " + ", ".join(_in_short(v) for v in value[:5]) + (", ..." if len(value) > 5 else "") if value else "empty"
        return str(value)[:200]
    except Exception:  # an object that is gone, or something that somebody made
        return f"<{type(value).__name__}>"


_watched = None


def _follow(path):
    global _watched
    if _watched:
        _watched.end()
    _watched = _Watched(path) if path else None
    for module in list(_sys.modules.values()) if path else ():
        if getattr(module, "__file__", None) == path:
            _watched.begin(module)
            break


def _followed(entity):
    if not _watched or not _watched.scripts:
        return 0, 0, [], []
    scripts = _watched.scripts
    if entity not in scripts:
        # Stays with one of them, unless it has stopped and others go on.
        entity, latest = _watched.shown, max(s[2] for s in scripts.values())
        if entity not in scripts or scripts[entity][2] < latest - 1.0:
            entity = next(i for i, s in scripts.items() if s[2] == latest)
        _watched.shown = entity
    nodes, values, _ = scripts[entity]
    return entity, len(scripts), [(n, t, float(last)) for n, (t, last) in nodes.items()], [(n, o, _in_short(v)[:200]) for (n, o), v in values.items()]


def _everywhere(script):
    return getattr(type(script), "everywhere", False) is True


def _shares(script):
    names = getattr(type(script), "shared", ())
    if not isinstance(names, (tuple, list)):
        return []
    return [n for n in names if isinstance(n, str) and n.isidentifier() and not n.startswith("__") and n not in ("entity", "shared", "everywhere")]


# ---- Functions that run on another computer ----

def _elsewhere(where, anybody=False):
    def mark(f):
        if not callable(f):
            raise TypeError(f"@on_{where} is for functions of a script")

        @_functools.wraps(f)
        def call(self, *args, **named):
            if _route(self, f.__name__, where, anybody, (args, named)):
                return _go(f(self, *args, **named))
            return None
        call._elsewhere = (where, anybody, f)
        return call
    return mark


def on_server(f=None, *, anybody=False):
    return _elsewhere("server", anybody)(f) if f is not None else _elsewhere("server", anybody)


def on_everybody(f):
    return _elsewhere("everybody")(f)


def on_owner(f):
    return _elsewhere("owner")(f)


def _callable(script, name, server, owner):
    """The function that somebody elsewhere wants to call, if they may."""
    where, anybody, f = getattr(getattr(type(script), name, None), "_elsewhere", (None, False, None))
    if where is None or (where == "server") != server or (server and not (anybody or owner)):
        return None
    return f


def _call(f, script, arguments):
    args, named = arguments if isinstance(arguments, tuple) and len(arguments) == 2 else ((), {})
    if isinstance(args, tuple) and isinstance(named, dict) and all(isinstance(k, str) for k in named):
        _go(f(script, *args, **named))


# ---- Functions that take a while ----

class Task:
    """See oryn.pyi."""
    def __init__(self, steps):
        self.done, self._steps, self._wait, self._time = False, steps, None, game.time

    def __repr__(self):
        return f"<Task {'that is done' if self.done else 'that is running'}>"

    def stop(self):
        if not self.done:
            self.done = True
            if not getattr(self._steps, "gi_running", False):  # it may stop itself; then it ends at the next yield
                self._steps.close()

    def _step(self):
        global _now
        while not self.done:
            wait = self._wait
            if type(wait) is float:
                if game.time + 1e-5 < wait:
                    return
                self._time = max(wait, game.time - game.delta_time)  # so that small delays don't add up
            elif isinstance(wait, Task):
                if not wait.done:
                    return
                self._time = max(wait._time, game.time - game.delta_time)
            else:
                if wait is not None and not wait():
                    return
                self._time = game.time
            before, _now = _now, self._time
            try:
                wait = next(self._steps)
                while not (wait is None or callable(wait) or isinstance(wait, (Task, _types.GeneratorType)) or (isinstance(wait, (int, float)) and _math.isfinite(wait))):
                    wait = self._steps.throw(TypeError(f"yield needs a number of seconds, nothing for the next frame, a function that says when to go on, or something that takes a while, not {type(wait).__name__}"))
            except StopIteration:
                self.done = True
                return
            except BaseException:
                self.done = True
                raise
            finally:
                _now = before
            if self.done:
                self._steps.close()
                return
            if isinstance(wait, (int, float)):
                wait = self._time + float(wait) if wait >= 0.001 else None
            elif isinstance(wait, _types.GeneratorType):
                wait = _run(wait)
            self._wait = wait
            if wait is None or not isinstance(wait, (float, Task)):
                return


_now = None  # when what runs now should have run, if it is a task
_changing = {}  # by entity and property: two changes of the same thing would fight
_EASE = {"linear": lambda t: t, "smooth": lambda t: t * t * (3 - 2 * t), "in": lambda t: t * t, "out": lambda t: t * (2 - t)}


def _run(steps):
    if not isinstance(steps, _types.GeneratorType):
        raise TypeError("game.run() needs what a function with yield in it returns: game.run(self.open())")
    task = Task(steps)
    task._step()
    if not task.done:
        _keep(task)
    return task


def _go(result):
    return _run(result) if isinstance(result, _types.GeneratorType) else result


def _begin(result, every_frame):
    if not isinstance(result, _types.GeneratorType):
        result.close()
        raise TypeError("async functions cannot be used here; write def, and yield instead of await")
    if every_frame:
        raise TypeError(f"{result.gi_code.co_name}() is called again and again, so it cannot have yield in it; use start() with a loop in it")
    _run(result)


class _Change(Task):
    def __init__(self, entity, property, to, seconds, ease):
        self.done, self._entity, self._property, self._seconds, self._ease = False, entity, property, max(float(seconds), 0.0), ease
        if ease not in _EASE:
            raise ValueError(f'there is no ease "{ease}", but: {", ".join(_EASE)}')
        self._time = self._start = game.time if _now is None else _now
        self._from = self._get()
        self._turn = property in ("rotation", "local_rotation")
        kind = type(self._from)
        if kind is Vec3:
            self._to = Vec3(*to)
        elif kind in (int, float):
            self._to = float(to)
        elif kind in (tuple, list) and all(isinstance(x, (int, float)) for x in self._from) and len(to) == len(self._from):
            self._to = [float(x) for x in to]
        else:
            raise TypeError(f"{property} is not something that can change bit by bit")

    def __reduce__(self):
        raise TypeError("a Task cannot be copied")

    def _owner(self):
        *way, name = self._property.split(".")
        thing = self._entity
        for part in way:
            thing = getattr(thing, part)
            if thing is None:
                raise AttributeError(f"{self._entity.name} has no {part}")
        return thing, name

    def _get(self):
        return getattr(*self._owner())

    def stop(self):
        self.done = True
        if _changing.get((self._entity, self._property)) is self:
            del _changing[self._entity, self._property]

    def _step(self):
        if self.done:
            return
        if not self._entity:
            return self.stop()
        t = min(max((game.time - self._start) / self._seconds, 0.0), 1.0) if self._seconds > 0 else 1.0
        if game.time + 1e-5 >= self._start + self._seconds:
            t = 1.0
        k, a, b = _EASE[self._ease](t), self._from, self._to
        try:
            thing, name = self._owner()
            setattr(thing, name, b if t == 1.0 else _between(a, b, k) if self._turn else a.lerp(b, k) if type(b) is Vec3 else a + (b - a) * k if type(b) is float else [x + (y - x) * k for x, y in zip(a, b)])
        except BaseException:
            self.stop()
            raise
        if t == 1.0:
            self._time = self._start + self._seconds
            self.stop()


def _change(self, property, to, seconds=1.0, ease="smooth"):
    if not self:
        task = Task(None)
        task.done = True
        return task
    before = _changing.get((self, property))
    task = _Change(self, property, to, seconds, ease)
    if before:
        before.stop()
    _changing[self, property] = task
    task._step()
    if not task.done:
        _keep(task)
    return task


def _move_to(self, position, seconds=1.0, ease="smooth"):
    return self.change("position", position, seconds, ease)


def _turn_to(self, degrees, seconds=1.0, ease="smooth"):
    return self.change("rotation", degrees, seconds, ease)


Entity.change, Entity.move_to, Entity.turn_to = _change, _move_to, _turn_to
Game.run = lambda self, steps: _run(steps)


def _attach(cls, entity):
    script = cls.__new__(cls)
    script.entity = entity
    script.__init__()
    return script


def _rebase(script, cls):
    script.__class__ = cls


def _renewed(f):
    """What a timer or listener calls from now on, after its script was read again. Functions that the script no longer has stay as they were."""
    if isinstance(f, _functools.partial):
        return _functools.partial(_renewed(f.func), *f.args, **f.keywords)
    if isinstance(f, _types.MethodType) and isinstance(f.__self__, Script):
        return getattr(f.__self__, f.__name__, f)
    return f


# ---- Saved games ----
#
# What scripts have, as JSON: simple values as they are, others as {"$kind": ...}. Lists, dictionaries and objects are in a table,
# so that two scripts which share one still do afterwards. Reading never runs anything that is not in the game's own scripts.

_SKIP = object()


def _own(thing):
    """Whether a class or function comes from a script."""
    module = _sys.modules.get(getattr(thing, "__module__", None) or "")
    return _os.path.dirname(getattr(module, "__file__", None) or "") in _folders


def _find(module, name):
    found = _sys.modules.get(module)
    if found is None or _os.path.dirname(getattr(found, "__file__", None) or "") not in _folders:
        raise LookupError(f"there is no script {module if module.endswith(".graph") else module + ".py"} any more")
    for part in name.split("."):
        found = getattr(found, part)
    if not _own(found):
        raise LookupError(f"{name} is not from a script")
    return found


class _Saver:
    def __init__(self, scripts, carry):
        self.scripts = {id(s): i for i, s in enumerate(scripts) if s is not None}
        self.carry = carry  # into another scene, where the entities do not exist
        self.objects, self.known, self.todo, self.problems = [], {}, [], []
        self.where, self.quiet = "", False

    def fail(self, what):
        text = f"{self.where} {what}"
        if not self.quiet and text not in self.problems:
            self.problems.append(text)
        return _SKIP

    def value(self, v):
        t = type(v)
        if v is None or t is bool:
            return v
        if t is int:
            return v if -2**63 <= v < 2**63 else {"$int": hex(v)}
        if t is float:
            return v if _math.isfinite(v) else {"$float": repr(v)}
        if t is str:
            return v if v.isascii() or v == v.encode(errors="ignore").decode() else self.fail("contains text that is not valid")
        if t is tuple:
            return {"$tuple": [self.item(x) for x in v]}
        if t is bytes:
            return {"$bytes": v.hex()}
        if t is Vec3:
            return {"$vec": [v.x, v.y, v.z]}
        if t is Entity:
            return None if self.carry else {"$entity": v.id}
        if t is Component:
            return None if self.carry else {"$component": list(_component_of(v))}
        if isinstance(v, Task):
            return None
        if isinstance(v, Script):
            return {"$script": self.scripts[id(v)]} if id(v) in self.scripts else None
        if t in (list, dict, set, _collections.deque):
            return {"$ref": self.reference(v)}
        if t is _types.FunctionType or isinstance(v, type):
            try:
                if _find(v.__module__, v.__qualname__) is v:
                    return {"$global": [v.__module__, v.__qualname__]}
            except (LookupError, AttributeError):
                pass
            return self.fail("contains a function or class that has no name of its own, such as a lambda, which cannot be saved")
        if t is _types.MethodType:
            owner = self.value(v.__self__)
            return owner if owner is _SKIP or owner is None else {"$method": [owner, v.__name__]}
        if t is _functools.partial:
            function = self.value(v.func)
            return function if function is _SKIP or function is None else {"$partial": [function, [self.item(x) for x in v.args], [[k, self.item(x)] for k, x in v.keywords.items()]]}
        if isinstance(v, _enum.Enum) and _own(t) and v.name in t.__members__:
            return {"$enum": [t.__module__, t.__qualname__, v.name]}
        if _own(t) and not isinstance(v, _enum.Enum) and "<locals>" not in t.__qualname__ and hasattr(v, "__dict__") and t.__basicsize__ <= _Plain.__basicsize__:
            return {"$ref": self.reference(v)}
        return self.fail(f"contains a {t.__name__}, which cannot be saved")

    def item(self, v):
        v = self.value(v)
        return None if v is _SKIP else v

    def reference(self, v):
        n = self.known.get(id(v))
        if n is None:
            n = self.known[id(v)] = len(self.objects)
            self.objects.append(None)
            self.todo.append((n, v, self.where, self.quiet))
        return n

    def attributes(self, v):
        found = {}
        for name, x in list(vars(v).items()):
            x = _SKIP if name == "entity" and isinstance(v, Script) else self.value(x)
            if x is not _SKIP:
                found[name] = x
        return found

    def finish(self):
        while self.todo:
            n, v, self.where, self.quiet = self.todo.pop()
            t = type(v)
            if t is dict:
                pairs = [(self.value(k), self.item(x)) for k, x in list(v.items())]
                self.objects[n] = ["dict", [[k, x] for k, x in pairs if k is not _SKIP]]
            elif t in (list, set):
                self.objects[n] = [t.__name__, [x for x in map(self.value if t is set else self.item, list(v)) if x is not _SKIP]]
            elif t is _collections.deque:
                self.objects[n] = ["deque", [self.item(x) for x in v], v.maxlen]
            else:
                self.objects[n] = ["object", self.attributes(v), t.__module__, t.__qualname__]


class _Plain:
    pass


def _save(scripts, functions, data, carry, tasks):
    s = _Saver(scripts, carry)
    state = {"scripts": [], "functions": [], "tasks": []}
    for script, t in tasks:
        if isinstance(t, _Change):
            state["tasks"].append([script, t._entity.id, t._property, t._start, t._seconds, t._ease, list(t._from) if t._turn or type(t._from) is not float and type(t._from) is not int else t._from, list(t._to) if type(t._to) is not float else t._to])
        elif not t.done and t._steps.gi_frame:
            s.problems.append(f"Saved game: {_place(t._steps.gi_code.co_filename, t._steps.gi_frame.f_lineno)}{t._steps.gi_code.co_name}() is still waiting here, which cannot be saved, so it ends")
    for script in scripts:
        found = {}
        for name, v in list(vars(script).items()):
            if name == "entity":
                continue
            s.where, s.quiet = f"Saved game: {_os.path.basename(getattr(_sys.modules.get(type(script).__module__), "__file__", None) or "?")}: self.{name}", name.startswith("_")  # those know what they do
            v = s.value(v)
            if v is not _SKIP:
                found[name] = v
        state["scripts"].append(found)
    for f in functions:
        code = getattr(f, "__code__", None)
        s.where, s.quiet = "", True
        v = s.value(f)
        if v is _SKIP:
            place = _place(code.co_filename, code.co_firstlineno) if code else ""
            s.problems.append(f"Saved game: {place}this timer or listener will be gone, as only methods of scripts and other functions with a name can be saved")
        state["functions"].append(None if v is _SKIP else v)
    s.where, s.quiet = "Saved game: game.data" if not carry else "game.data", False
    state["data"] = s.item(data)
    s.finish()
    state["objects"] = s.objects
    return _json.dumps(state), s.problems


class _Loader:
    def __init__(self, objects, scripts):
        self.scripts, self.made, self.problems = scripts, [], []
        for spec in objects:
            kind = spec[0]
            if kind == "object":
                cls = self.attempt(lambda: _find(spec[2], spec[3]))
                self.made.append(object.__new__(cls) if isinstance(cls, type) else None)
            else:
                self.made.append(_collections.deque(maxlen=spec[2]) if kind == "deque" else {"list": list, "dict": dict, "set": set}[kind]())
        # Those with a hash of their own first.
        for wanted in ("object", "list", "deque", "dict", "set"):
            for made, spec in zip(self.made, objects):
                if spec[0] != wanted or made is None:
                    continue
                if wanted == "object":
                    vars(made).update({k: self.value(v) for k, v in spec[1].items()})
                elif wanted == "dict":
                    made.update((self.value(k), self.value(v)) for k, v in spec[1])
                elif wanted == "set":
                    made.update(map(self.value, spec[1]))
                else:
                    made.extend(map(self.value, spec[1]))

    def attempt(self, f):
        try:
            return f()
        except (LookupError, AttributeError, TypeError, ValueError) as error:
            text = f"Saved game: {error}"
            if text not in self.problems:
                self.problems.append(text)
            return None

    def value(self, j):
        if not isinstance(j, dict):
            return j
        (kind, x), = j.items()
        if kind == "$ref":
            return self.made[x]
        if kind == "$tuple":
            return tuple(map(self.value, x))
        if kind == "$vec":
            return Vec3(*x)
        if kind == "$entity":
            return _entity(x)
        if kind == "$component":
            return _component(*x)
        if kind == "$script":
            return self.scripts[x]
        if kind == "$int":
            return int(x, 16)
        if kind == "$float":
            return float(x)
        if kind == "$bytes":
            return bytes.fromhex(x)
        if kind == "$global":
            return self.attempt(lambda: _find(*x))
        if kind == "$enum":
            return self.attempt(lambda: _find(x[0], x[1])[x[2]])
        if kind == "$method":
            owner = self.value(x[0])
            return None if owner is None or x[1].startswith("__") else self.attempt(lambda: _types.MethodType(getattr(type(owner), x[1]), owner))
        if kind == "$partial":
            function = self.value(x[0])
            return None if function is None else _functools.partial(function, *map(self.value, x[1]), **{k: self.value(v) for k, v in x[2]})
        raise ValueError(f"unknown kind of value {kind}")


def _restore(text, scripts):
    state = _json.loads(text)
    loader = _Loader(state["objects"], scripts)
    for script, found in zip(scripts, state["scripts"]):
        if script is not None:
            vars(script).update({k: loader.value(v) for k, v in found.items()})
    data = loader.value(state["data"])
    return [loader.value(f) for f in state["functions"]], data if isinstance(data, dict) else {}, loader.problems


def _restore_tasks(text):
    found = []
    for script, entity, property, start, seconds, ease, a, b in _json.loads(text).get("tasks", ()):
        entity = _entity(entity)
        if not entity or ease not in _EASE:
            continue
        t = object.__new__(_Change)
        t.done, t._entity, t._property, t._start, t._time, t._seconds, t._ease = False, entity, property, start, start, seconds, ease
        t._turn = property in ("rotation", "local_rotation")
        t._from, t._to = (Vec3(*a), Vec3(*b)) if isinstance(b, list) and len(b) == 3 else (a, b)
        _changing[entity, property] = t
        found.append((script, t))
    return found


def _callbacks(script):
    found = [getattr(script, name, None) for name in _CALLBACKS]
    return [f if callable(f) else None for f in found]


def _value(node):
    """The value of a property: (kind, value), or None if it is something else."""
    if isinstance(node, _ast.Call) and getattr(node.func, "id", getattr(node.func, "attr", "")) == "Vec3" and not node.keywords:
        parts = [_value(a) for a in node.args]
        if all(p and p[0] in ("int", "float") for p in parts) and len(parts) in (0, 3):
            return "vector", [float(p[1]) for p in parts] or [0.0, 0.0, 0.0]
        return None
    try:
        value = _ast.literal_eval(node)
    except (ValueError, TypeError, SyntaxError, MemoryError, RecursionError):
        return None
    if isinstance(value, bool):
        return "bool", value
    if isinstance(value, (int, float)):
        if not abs(value) < 1e300:
            return None
        return type(value).__name__, value
    if isinstance(value, str):
        return "text", value
    if isinstance(value, tuple) and len(value) == 3 and all(isinstance(v, (int, float)) and not isinstance(v, bool) for v in value):
        return "vector", [float(v) for v in value]
    return None


_KINDS = {"int": "int", "float": "float", "bool": "bool", "str": "text", "Vec3": "vector", "Entity": "entity"}


def _name(node):
    return getattr(node, "id", getattr(node, "attr", ""))


def _choices(annotation):
    """Of Literal["easy", "hard"]."""
    if not isinstance(annotation, _ast.Subscript) or _name(annotation.value) != "Literal":
        return []
    items = annotation.slice.elts if isinstance(annotation.slice, _ast.Tuple) else [annotation.slice]
    found = [i.value for i in items if isinstance(i, _ast.Constant) and isinstance(i.value, str)]
    return found if len(found) == len(items) else []


def _listed(node, annotation):
    """A property that is a list: the kind of its items, and those that are there. None if it is something else."""
    if annotation is not None and not isinstance(annotation, _ast.Subscript):
        return None
    kind = None
    if annotation is not None:
        if _name(annotation.value) != "list":
            return None
        kind = _KINDS.get(_name(annotation.slice.left if isinstance(annotation.slice, _ast.BinOp) else annotation.slice))
        if not kind:
            return None
    if not isinstance(node, _ast.List):
        return (kind, []) if kind and node is None else None
    items = [_value(i) for i in node.elts]
    if kind == "entity" or not all(items):
        return (kind, []) if kind == "entity" and not items else None
    kinds = {i[0] for i in items}
    if kinds == {"int", "float"} or (kinds == {"int"} and kind == "float"):
        kinds = {"float"}
    if len(kinds) > 1 or (kinds and kind and kinds != {kind}) or not (kinds or kind):
        return None
    return kind or kinds.pop(), [i[1] for i in items]


def _describe(source, path):
    """What the class in a file offers, without running anything."""
    result = {"class": "", "description": "", "properties": [], "callbacks": [], "error": ""}
    try:
        tree = _ast.parse(source, path)
    except (SyntaxError, ValueError, RecursionError, MemoryError) as error:
        line = getattr(error, "lineno", None)
        result["error"] = (f"line {line}: " if line else "") + (getattr(error, "msg", None) or str(error))
        return _json.dumps(result)
    names = lambda c: [getattr(b, "id", getattr(b, "attr", "")) for b in c.bases]
    classes = [n for n in tree.body if isinstance(n, _ast.ClassDef) and n.bases]
    chosen = [c for c in classes if "Script" in names(c)] or classes
    known = {c.name for c in chosen}
    chosen += [c for c in classes if c not in chosen and known.intersection(names(c))]
    if not chosen:
        result["error"] = "there is no class that derives from oryn.Script"
        return _json.dumps(result)
    cls = max(chosen, key=lambda c: c.lineno)
    result["class"] = cls.name
    result["description"] = _ast.get_docstring(cls) or _ast.get_docstring(tree) or ""
    lines = source.splitlines()
    # With what it takes over from other classes in the same file.
    order, by_name = [cls], {c.name: c for c in classes}
    for c in order:
        order += [by_name[b] for b in names(c) if b in by_name and by_name[b] not in order]
    properties = {}
    for c in reversed(order):
        for n in c.body:
            if isinstance(n, (_ast.FunctionDef, _ast.AsyncFunctionDef)):
                if n.name in _CALLBACKS and n.name not in result["callbacks"]:
                    result["callbacks"].append(n.name)
                continue
            if isinstance(n, _ast.Assign) and len(n.targets) == 1:
                target, annotation = n.targets[0], None
            elif isinstance(n, _ast.AnnAssign):
                target, annotation = n.target, n.annotation
            else:
                continue
            if not isinstance(target, _ast.Name) or target.id.startswith("_") or target.id.isupper() or target.id in ("entity", "everywhere"):
                continue
            listed, options = _listed(n.value, annotation), _choices(annotation)
            if listed:
                value = ("list", listed[1])
            elif annotation is not None and _name(getattr(annotation, "value", None)) == "list":
                value = None
            elif annotation is not None and "Entity" in _ast.unparse(annotation):
                value = ("entity", None)
            else:
                value = _value(n.value) if n.value is not None else None
                if value and value[0] == "int" and annotation is not None and _ast.unparse(annotation) == "float":
                    value = ("float", value[1])
            if value is None:
                properties.pop(target.id, None)
                continue
            rest = lines[n.end_lineno - 1].encode()[n.end_col_offset:].decode(errors="replace").strip()
            properties[target.id] = {"name": target.id, "kind": value[0], "value": value[1], "hint": rest[1:].strip() if rest.startswith("#") else ""}
            if listed:
                properties[target.id]["item"] = listed[0]
            if options and value[0] == "text" and value[1] in options:
                properties[target.id]["options"] = options
    result["properties"] = list(properties.values())
    return _json.dumps(result)
