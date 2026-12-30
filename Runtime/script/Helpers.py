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

_CALLBACKS = ("start", "update", "on_collision", "on_collision_end", "on_trigger_enter", "on_trigger_exit",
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
    return classes[-1]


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
                return f(self, *args, **named)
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
        f(script, *args, **named)


def _attach(cls, entity):
    script = cls.__new__(cls)
    script.entity = entity
    script.__init__()
    return script


def _rebase(script, cls):
    script.__class__ = cls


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


def _save(scripts, functions, data, carry):
    s = _Saver(scripts, carry)
    state = {"scripts": [], "functions": []}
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
            if annotation is not None and "Entity" in _ast.unparse(annotation):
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
    result["properties"] = list(properties.values())
    return _json.dumps(result)
