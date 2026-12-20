#!/usr/bin/env python3
"""gdindex — compact index of a Godot + GDExtension project, so nobody reads raw .tscn/.tres.

Usage (from anywhere):
  python vividflux/tools/gdindex.py                 # full index -> stdout
  python vividflux/tools/gdindex.py --out FILE      # full index -> FILE
  python vividflux/tools/gdindex.py PATH [PATH...]  # detail for given files (.tscn/.tres/.gd/.gdshader/.h/.cpp)
  python vividflux/tools/gdindex.py --class VividPlayer   # one C++ class: base, props, methods, signals, callbacks

What it extracts:
  project.godot : features, main scene, autoloads, physics/render settings, input action names
  .tscn         : node tree (name: Type [script|instance] {groups}), signal connections, ext/sub resources
  .tres         : resource type, script, scalar properties
  .gd           : class_name, extends, signals, @export vars, funcs, per-frame callbacks, get_node/$ paths
  .gdshader     : shader_type, render_mode, uniforms
  C++ (src/)    : GDCLASS(Name, Base), bound methods, ADD_PROPERTY, ADD_SIGNAL, engine callbacks
                  (_process/_physics_process/_input/_notification), register_types order
Read-only. Stdlib only.
"""
import argparse
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))  # vividflux/
GAME = os.path.join(ROOT, "game")
CPP_SRC = os.path.join(ROOT, "cpp", "src")
SKIP_DIRS = {".godot", ".import", "logs", "bin", "godot-cpp", "gen", "__pycache__"}

# ---------------------------------------------------------------- generic helpers

HDR_RE = re.compile(r'^\[(\w+)((?:\s+\w+=(?:"[^"]*"|[^\s\]]+))*)\s*\]\s*$')
ATTR_RE = re.compile(r'(\w+)=("[^"]*"|[^\s\]]+)')


def attrs(s):
    return {k: v.strip('"') for k, v in ATTR_RE.findall(s)}


def rel(p):
    return os.path.relpath(p, ROOT).replace("\\", "/")


def walk(base, exts):
    for d, dirs, files in os.walk(base):
        dirs[:] = sorted(x for x in dirs if x not in SKIP_DIRS)
        for f in sorted(files):
            if os.path.splitext(f)[1] in exts:
                yield os.path.join(d, f)


def read(p):
    with open(p, encoding="utf-8", errors="replace") as fh:
        return fh.read()


def sections(text):
    """Godot text resource -> [(tag, attrs, [prop lines])]."""
    out = []
    cur = None
    for line in text.splitlines():
        m = HDR_RE.match(line)
        if m:
            cur = (m.group(1), attrs(m.group(2) or ""), [])
            out.append(cur)
        elif cur is not None and line and not line.startswith(";"):
            cur[2].append(line)
    return out


def short(v, n=60):
    v = v.strip()
    return v if len(v) <= n else v[: n - 3] + "..."


def props(lines):
    """Top-level `key = value` pairs (multi-line values collapsed)."""
    res = []
    for line in lines:
        m = re.match(r"^([\w/:.]+)\s*=\s*(.*)$", line)
        if m:
            res.append((m.group(1), m.group(2)))
    return res


# ---------------------------------------------------------------- project.godot

def index_project():
    p = os.path.join(GAME, "project.godot")
    if not os.path.exists(p):
        return ["(no project.godot)"]
    text = read(p)
    out = ["## project.godot"]
    sec = None
    autoload, inputs, misc = [], [], []
    for line in text.splitlines():
        m = re.match(r"^\[(.+)\]$", line)
        if m:
            sec = m.group(1)
            continue
        m = re.match(r'^([\w/.]+)\s*=\s*(.*)$', line)
        if not m:
            continue
        k, v = m.groups()
        if sec == "autoload":
            autoload.append(f"{k} = {v}")
        elif sec == "input":
            inputs.append(k)
        elif sec in ("application", "physics", "rendering", "display", "editor_plugins", "dotnet", "layer_names"):
            misc.append(f"[{sec}] {k} = {short(v, 80)}")
    out += misc
    out.append("autoloads: " + (", ".join(autoload) if autoload else "none"))
    out.append("input actions: " + (", ".join(inputs) if inputs else "none"))
    return out


# ---------------------------------------------------------------- .tscn

def index_tscn(p, detail=False):
    secs = sections(read(p))
    ext = {}
    subs = {}
    nodes = []
    conns = []
    for tag, a, lines in secs:
        if tag == "ext_resource":
            ext[a.get("id")] = (a.get("type", "?"), a.get("path", "?"))
        elif tag == "sub_resource":
            subs[a.get("id")] = a.get("type", "?")
        elif tag == "node":
            nodes.append((a, props(lines)))
        elif tag == "connection":
            conns.append(a)

    def ref(v):
        m = re.search(r'ExtResource\("([^"]+)"\)', v)
        if m and m.group(1) in ext:
            return ext[m.group(1)][1].replace("res://", "")
        m = re.search(r'SubResource\("([^"]+)"\)', v)
        if m:
            return "sub:" + subs.get(m.group(1), "?")
        return short(v, 40)

    out = [f"### {rel(p)}  ({len(nodes)} nodes, {len(ext)} ext, {len(subs)} sub)"]
    depth = {".": 1}
    for a, pr in nodes:
        name = a.get("name", "?")
        parent = a.get("parent")
        if parent is None:
            d, path = 0, "."
        else:
            d = depth.get(parent, parent.count("/") + 1)
            path = name if parent == "." else parent + "/" + name
        depth[path] = d + 1
        typ = a.get("type", "")
        inst = a.get("instance")
        if inst:
            typ = "inst " + ref(inst)
        extra = []
        for k, v in pr:
            if k == "script":
                extra.append("script=" + ref(v))
        if a.get("groups"):
            extra.append("groups=" + a["groups"])
        line = "  " * d + f"- {name}: {typ}"
        if extra:
            line += "  [" + "; ".join(extra) + "]"
        if detail:
            pl = [f"{k}={ref(v)}" for k, v in pr if k != "script"]
            if pl:
                line += "\n" + "  " * (d + 2) + ", ".join(pl)
        out.append(line)
    for c in conns:
        out.append(f"  signal {c.get('from')}.{c.get('signal')} -> {c.get('to')}.{c.get('method')}")
    if detail:
        for i, (t, path) in ext.items():
            out.append(f"  ext {i}: {t} {path}")
    return out


# ---------------------------------------------------------------- .tres

def index_tres(p, detail=False):
    secs = sections(read(p))
    if not secs:
        return [f"### {rel(p)} (empty)"]
    head = secs[0][1]
    typ = head.get("script_class") or head.get("type", "?")
    out = [f"### {rel(p)}  type={typ}"]
    for tag, a, lines in secs:
        if tag == "resource":
            pr = props(lines)
            shown = pr if detail else pr[:12]
            out.append("  " + ", ".join(f"{k}={short(v, 30)}" for k, v in shown)
                       + ("" if detail or len(pr) <= 12 else f", ... (+{len(pr) - 12})"))
        elif tag == "ext_resource":
            out.append(f"  ext: {a.get('type')} {a.get('path')}")
        elif tag == "sub_resource" and detail:
            out.append(f"  sub: {a.get('type')} {a.get('id')}")
    return out


# ---------------------------------------------------------------- .gd

def index_gd(p, detail=False):
    t = read(p)
    out = [f"### {rel(p)}"]
    cn = re.search(r"^class_name\s+(\w+)", t, re.M)
    ex = re.search(r"^extends\s+([\w.\"/]+)", t, re.M)
    out.append(f"  extends {ex.group(1) if ex else '?'}" + (f", class_name {cn.group(1)}" if cn else ""))
    sig = re.findall(r"^signal\s+(\w+(?:\([^)]*\))?)", t, re.M)
    if sig:
        out.append("  signals: " + ", ".join(sig))
    exp = re.findall(r"^@export\w*(?:\([^)]*\))?\s+var\s+(\w+)\s*(?::\s*([\w\[\]]+))?", t, re.M)
    if exp:
        out.append("  exports: " + ", ".join(f"{n}:{ty}" if ty else n for n, ty in exp))
    funcs = re.findall(r"^(?:static\s+)?func\s+(\w+)", t, re.M)
    cb = [f for f in funcs if f in ("_process", "_physics_process", "_input", "_unhandled_input")]
    if cb:
        out.append("  per-frame/input: " + ", ".join(cb))
    out.append("  funcs: " + ", ".join(funcs))
    paths = sorted(set(re.findall(r'(?:get_node(?:_or_null)?\(\s*"([^"]+)"|\$([\w/%"]+))', t)))
    flat = sorted({a or b for a, b in paths})
    if flat:
        out.append("  node paths: " + ", ".join(flat))
    if detail:
        conn = re.findall(r"(\w+)\.connect\(", t)
        if conn:
            out.append("  connects: " + ", ".join(sorted(set(conn))))
    return out


# ---------------------------------------------------------------- .gdshader

def index_shader(p, detail=False):
    t = read(p)
    st = re.search(r"shader_type\s+(\w+)", t)
    rm = re.search(r"render_mode\s+([^;]+);", t)
    uni = re.findall(r"^\s*(?:global\s+|instance\s+)?uniform\s+(\w+)\s+(\w+)", t, re.M)
    out = [f"### {rel(p)}  {st.group(1) if st else '?'}" + (f"  render_mode {rm.group(1).strip()}" if rm else "")]
    if uni:
        out.append("  uniforms: " + ", ".join(f"{n}:{ty}" for ty, n in uni))
    return out


# ---------------------------------------------------------------- C++ (GDExtension)

def cpp_classes():
    """{class: dict} from headers + _bind_methods in .cpp."""
    classes = {}
    for h in walk(CPP_SRC, {".h"}):
        t = read(h)
        for m in re.finditer(r"GDCLASS\(\s*(\w+)\s*,\s*(\w+)\s*\)", t):
            name, base = m.groups()
            cbs = [c for c in ("_process", "_physics_process", "_input", "_unhandled_input", "_notification", "_ready")
                   if re.search(r"\bvoid\s+" + c + r"\s*\(", t)]
            classes[name] = dict(base=base, header=rel(h), callbacks=cbs, methods=[], props=[], signals=[], cpp=None)
    for c in walk(CPP_SRC, {".cpp"}):
        t = read(c)
        for m in re.finditer(r"void\s+(\w+)::_bind_methods\s*\(\s*\)\s*\{", t):
            name = m.group(1)
            if name not in classes:
                continue
            # body = until the matching brace
            i, depth = m.end(), 1
            while i < len(t) and depth:
                depth += {"{": 1, "}": -1}.get(t[i], 0)
                i += 1
            body = t[m.end():i]
            k = classes[name]
            k["cpp"] = rel(c)
            k["methods"] = re.findall(r'D_METHOD\(\s*"(\w+)"', body)
            k["props"] = [f"{n}:{ty.lower()}" for ty, n in
                          re.findall(r'ADD_PROPERTY\(\s*PropertyInfo\(\s*Variant::(\w+)\s*,\s*"([\w/]+)"', body)]
            k["signals"] = re.findall(r'ADD_SIGNAL\(\s*MethodInfo\(\s*"(\w+)"', body)
    return classes


def registered_order():
    p = os.path.join(CPP_SRC, "core", "register_types.cpp")
    return re.findall(r"register_class<(\w+)>", read(p)) if os.path.exists(p) else []


def fmt_class(name, k, detail=False):
    setters = {f"set_{p.split(':')[0]}" for p in k["props"]} | {f"get_{p.split(':')[0]}" for p in k["props"]}
    meths = k["methods"] if detail else [m for m in k["methods"] if m not in setters]
    out = [f"- **{name}** : {k['base']}  ({k['header']})"]
    if k["callbacks"]:
        out.append("  callbacks: " + ", ".join(k["callbacks"]))
    if k["props"]:
        out.append("  props: " + ", ".join(k["props"]))
    if k["signals"]:
        out.append("  signals: " + ", ".join(k["signals"]))
    if meths:
        out.append("  methods: " + ", ".join(meths))
    return out


# ---------------------------------------------------------------- main

def full_index():
    out = ["# Vivid Flux — project index (generated by tools/gdindex.py; do not edit)", ""]
    out += index_project()
    out += ["", "## GDExtension classes (register order)"]
    cls = cpp_classes()
    order = registered_order()
    for n in order + sorted(set(cls) - set(order)):
        if n in cls:
            out += fmt_class(n, cls[n])
    out += ["", "## Scenes"]
    for p in walk(GAME, {".tscn"}):
        out += index_tscn(p)
    out += ["", "## Resources"]
    for p in walk(GAME, {".tres"}):
        out += index_tres(p)
    out += ["", "## Scripts"]
    for p in walk(GAME, {".gd", ".cs"}):
        out += index_gd(p)
    out += ["", "## Shaders"]
    for p in walk(GAME, {".gdshader"}):
        out += index_shader(p)
    return out


def detail(path):
    p = os.path.abspath(path)
    e = os.path.splitext(p)[1]
    if e == ".tscn":
        return index_tscn(p, True)
    if e == ".tres":
        return index_tres(p, True)
    if e in (".gd", ".cs"):
        return index_gd(p, True)
    if e == ".gdshader":
        return index_shader(p, True)
    if e in (".h", ".cpp"):
        cls = cpp_classes()
        r = rel(p)
        hits = [n for n, k in cls.items() if r in (k["header"], k["cpp"])]
        return sum((fmt_class(n, cls[n], True) for n in hits), []) or [f"(no GDCLASS in {r})"]
    return [f"(unsupported: {path})"]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("paths", nargs="*")
    ap.add_argument("--out")
    ap.add_argument("--class", dest="cls")
    a = ap.parse_args()
    if a.cls:
        cls = cpp_classes()
        lines = fmt_class(a.cls, cls[a.cls], True) if a.cls in cls else [f"(unknown class {a.cls})"]
    elif a.paths:
        lines = sum((detail(p) for p in a.paths), [])
    else:
        lines = full_index()
    text = "\n".join(lines) + "\n"
    if a.out:
        os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
        with open(a.out, "w", encoding="utf-8") as fh:
            fh.write(text)
        print(f"wrote {a.out} ({len(lines)} lines)")
    else:
        sys.stdout.reconfigure(encoding="utf-8")
        sys.stdout.write(text)


if __name__ == "__main__":
    main()
