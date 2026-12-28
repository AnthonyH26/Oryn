# The part of the module oryn that is easier to write in Python. Runs inside the engine, in the namespace of that module.
import ast as _ast
import json as _json
import linecache as _linecache
import os as _os
import sys as _sys
import traceback as _traceback
import types as _types

_CALLBACKS = ("start", "update", "on_collision", "on_collision_end", "on_trigger_enter", "on_trigger_exit",
              "on_animation", "on_sound_end", "on_destroy")
_folders = set()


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


def _problem(error):
    where = ""
    if isinstance(error, SyntaxError) and error.filename:
        where = f"{_os.path.basename(error.filename)}, line {error.lineno}: "
    else:
        for frame in reversed(_traceback.extract_tb(error.__traceback__)):
            if frame.filename.startswith("<") or _os.path.dirname(frame.filename) not in _folders:
                continue
            function = "" if frame.name == "<module>" else f", in {frame.name}"
            where = f"{_os.path.basename(frame.filename)}, line {frame.lineno}{function}: "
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


def _load(path):
    """Runs a file and returns its class."""
    folder, file = _os.path.split(path)
    name = file.removesuffix(".py")
    if folder not in _folders:
        _folders.add(folder)
        _sys.path.append(folder)  # so that scripts can import each other
    module = _sys.modules.get(name)
    if module is None or _os.path.normcase(getattr(module, "__file__", None) or "") != _os.path.normcase(path):
        with open(path, encoding="utf-8-sig") as f:
            source = f.read()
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


def _attach(cls, entity):
    script = cls.__new__(cls)
    script.entity = entity
    script.__init__()
    return script


def _rebase(script, cls):
    script.__class__ = cls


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
            if not isinstance(target, _ast.Name) or target.id.startswith("_") or target.id.isupper() or target.id == "entity":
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
