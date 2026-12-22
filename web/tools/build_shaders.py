#!/usr/bin/env python3
"""GLSL -> WGSL for the web build (web/README.md).

    python web/tools/build_shaders.py --out <dir> [name ...]

Every shader and every variant of CMakeLists.txt is converted with slangc (Vulkan SDK) and written as
<dir>/<name>.spv holding WGSL text, because the app loads shaders by that name; web/vkwgpu reads the text. The first
lines are `//!` records the runtime parses: one per binding, plus `//!points` for a point-sprite vertex shader.

What is rewritten, and why:
  push constants      WebGPU has none: a uniform block at group 3 binding 0 (no shader uses set 3)
  gl_PointSize/Coord  WebGPU points are 1 px: six vertices per point, the point index from the instance index
  gl_Position.y       WebGPU's clip space points up, Vulkan's down
  gl_NumWorkGroups    read from group 3 binding 1, written by the runtime
  runtime arrays      Slang only takes `[]` as a block's sole member: a sentinel length, undone in the WGSL
  atomics             the members they touch become atomic<u32>, and their plain reads and writes atomicLoad/Store
A shader that fails to convert is reported and skipped; the app then logs it when it asks for that file.
"""
import argparse
import concurrent.futures as cf
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
SRC = os.path.join(ROOT, "shaders")
SHIM = os.path.join(ROOT, "web", "shaders", "web_shim.glsl")
STAGES = {".comp": "compute", ".vert": "vertex", ".frag": "fragment"}
S = "7654321"  # stands for a runtime-sized array
SAMPLER_SHIFT = 200  # a combined sampler's sampler half: binding + this (web/vkwgpu knows it too)


# ---------------------------------------------------------------------------------------------- GLSL edits
def fix_runtime(m):
    body = m.group(2)
    if len(re.findall(r";", re.sub(r"//[^\n]*", "", body))) > 1:
        body = re.sub(r"\[\s*\]\s*;", "[" + S + "];", body)
    return m.group(1) + body + m.group(3)


def fix_offset(m):
    """layout(offset = N) members: Slang drops the offsets for WGSL, so pad with vec4s."""
    parts = re.findall(r"layout\(offset\s*=\s*(\d+)\)\s*([^;]+;)", m.group(2))
    if not parts:
        return m.group(0)
    cur, out = 0, ""
    for i, (off, decl) in enumerate(parts):
        pad = (int(off) - cur) // 16
        if pad > 0:
            out += f" vec4 webPad{i}[{pad}];"
        out += " " + decl
        arr = re.search(r"\[(\d+)\]", decl)
        cur = int(off) + 16 * (int(arr.group(1)) if arr else 1)
    return m.group(1) + out + m.group(3)


DRAW_BLOCK = "layout(std140, set = 3, binding = 1) uniform WebDraw { vec4 webViewport; uvec4 webDraw; };\n"
POINT_VERT_HEAD = DRAW_BLOCK + """layout(location = 15) out vec2 webPointCoord;
int webPointIndex; float webPointSize;
int webRealInstance() { return gl_InstanceIndex; }
int webRealVertex() { return gl_VertexIndex; }
#define gl_PointSize webPointSize
#define gl_VertexIndex webPointIndex
#define gl_InstanceIndex int(webDraw.x)
"""
POINT_VERT_TAIL = """
#undef main
void main() {
    webPointIndex = webRealInstance();
    webPointSize = 1.0;
    webVertMain();
    int v = webRealVertex();
    vec2 corner = vec2((v == 1 || v == 4 || v == 5) ? 1.0 : -1.0, (v == 2 || v == 3 || v == 5) ? 1.0 : -1.0);
    webPointCoord = corner * 0.5 + 0.5;
    gl_Position.xy += corner * webPointSize / webViewport.zw * gl_Position.w;
    gl_Position.y = -gl_Position.y;
}
"""
VERT_TAIL = "\n#undef main\nvoid main() { webVertMain(); gl_Position.y = -gl_Position.y; }\n"


# WGSL proves statically that a barrier is reached by every thread together, and an early `return` inside a mode's block
# spoils that for the code after it: those blocks become functions. Text that no longer matches stops the build.
HOIST = {
    "cloud_v2_lightning.comp": [(f"if (gl_WorkGroupID.x {c}) {{", "uint li, uvec3 webWg", "li, webWg")
                                for c in (">= kCv2RzWg0", ">= 5u + 13u * kCv2StvG", "> 4u", "> 0u")],
    "cloud_v2_beamvol.comp": [(f"if (kMode == {m}u) {{", "mat3 enuToEcef, float eyeH, uvec3 webWg", "enuToEcef, eyeH, webWg") for m in (4, 3, 0, 1)],
}
WG_LOAD = """shared uint webWgX, webWgY, webWgZ;
uvec3 webWgLoad() {
    if (gl_LocalInvocationIndex == 0u) { webWgX = gl_WorkGroupID.x; webWgY = gl_WorkGroupID.y; webWgZ = gl_WorkGroupID.z; }
    barrier();
    return uvec3(webUniformLoad(webWgX), webUniformLoad(webWgY), webUniformLoad(webWgZ));
}
"""
PATCH = {
    # the site is the same for the whole 4 x 4 x 4 group: said through the group's id
    "cloud_v2_beamvol.comp": [("uint  s = uint(c.z) / per;", "uint  s = gl_WorkGroupID.z * 4u / per;")],
    "sat_occlusion_heavy.comp": [
        ("for (uint baseL = 0u; baseL < sLobeCount; baseL += 64u) {",
         "uint webLobes = webUniformLoad(sLobeCount);\n    for (uint baseL = 0u; baseL < webLobes; baseL += 64u) {"),
        ("uint nAct = sActiveCount;", "uint nAct = webUniformLoad(sActiveCount);")],
    "mesh_deferred_light.comp": [
        ("layout(set = 1, binding = 5) uniform samplerCube probeCubes[8];",
         " ".join(f"layout(set = 1, binding = {140 + i}) uniform samplerCube probeCubes_{i};" for i in range(8))),
        ("probeCubes[i]", "probeCubes_##i")],
}


def patch(text, name):
    for a, b in PATCH.get(name, []):
        if a not in text:
            raise SystemExit(f"{name}: web patch no longer matches: {a!r}")
        text = text.replace(a, b)
    if name in HOIST:
        # Slang keeps the workgroup's id in a private variable, which WGSL never takes for uniform: read it back from
        # workgroup memory, whose uniform load it does.
        main = text.index("void main()")
        body = text[main:].replace("gl_WorkGroupID", "webWg").replace("{", "{\n    uvec3 webWg = webWgLoad();", 1)
        text = text[:main] + WG_LOAD + body
    for k, (cond, params, args) in enumerate(HOIST.get(name, [])):
        main = text.index("void main()")
        cond = cond.replace("gl_WorkGroupID", "webWg")
        i = text.find(cond, main)
        if i < 0:
            raise SystemExit(f"{name}: web hoist no longer matches: {cond!r}")
        open_ = i + len(cond) - 1
        close = match_close(text, open_, "{", "}")
        body = text[open_:close + 1]
        text = text[:open_] + f"{{ webHoist{k}({args}); return; }}" + text[close + 1:]
        text = text[:main] + f"void webHoist{k}({params})\n" + body + "\n" + text[main:]
    return text


def expand(name, seen=None):
    """The text of a shader file and of everything it includes (to see which built-ins it uses)."""
    seen = set() if seen is None else seen
    path = name if os.path.isabs(name) else os.path.join(SRC, name)
    if not os.path.exists(path):
        path = os.path.join(SRC, "include", os.path.basename(name))
    if path in seen or not os.path.exists(path):
        return ""
    seen.add(path)
    with open(path, encoding="utf-8", errors="replace") as f:
        t = f.read()
    return t + "".join(expand(i, seen) for i in re.findall(r'^\s*#include\s+"([^"]+)"', t, re.M))


def prep(text, name):
    ext = os.path.splitext(name)[1]
    text = patch(text, os.path.basename(name))
    text = re.sub(r"(\bbuffer\s+\w+\s*\{)([^{}]*)(\})", fix_runtime, text)
    text = re.sub(r"(\b(?:uniform|buffer)\s+\w+\s*\{)([^{}]*)(\})", fix_offset, text)
    text = re.sub(r"layout\(push_constant\)", "layout(std140, set = 3, binding = 0)", text)
    text = re.sub(r"^\s*invariant\s+gl_Position\s*;", "", text, flags=re.M)
    if ext == ".glsl":
        return text
    whole = re.sub(r"//[^\n]*", "", expand(name))
    head, tail = '#include "web_shim.glsl"\n', ""
    if ext == ".vert":
        points = "gl_PointSize" in whole
        head += (POINT_VERT_HEAD if points else "") + "#define main webVertMain\n"
        tail = POINT_VERT_TAIL if points else VERT_TAIL
    elif ext == ".frag" and "gl_PointCoord" in whole:
        head += "layout(location = 15) in vec2 webPointCoord;\n#define gl_PointCoord webPointCoord\n"
    elif ext == ".comp" and "gl_NumWorkGroups" in whole:
        head += DRAW_BLOCK + "#define gl_NumWorkGroups (webDraw.xyz)\n"
    lines = text.split("\n")
    last = max([i for i, l in enumerate(lines[:80]) if re.match(r"\s*#(version|extension)", l)] or [-1])
    lines.insert(last + 1, head)
    return "\n".join(lines) + tail


# ---------------------------------------------------------------------------------------------- WGSL edits
def match_close(t, i, open_ch="(", close_ch=")"):
    depth = 0
    for j in range(i, len(t)):
        if t[j] == open_ch:
            depth += 1
        elif t[j] == close_ch:
            depth -= 1
            if depth == 0:
                return j
    raise ValueError("unbalanced")


def member_chain(t, i):
    """End of `.member` / `[index]` accesses starting at i."""
    while i < len(t):
        if t[i] == "[":
            i = match_close(t, i, "[", "]") + 1
        elif t[i] == ".":
            m = re.compile(r"\.\w+").match(t, i)
            if not m:
                break
            i = m.end()
        else:
            break
    return i


def structs(t):
    return {m.group(1): m for m in re.finditer(r"struct (\w+)\s*\{([^}]*)\}", t)}


def inner_type(t):
    """array<array<X, 4>, 2> -> X"""
    t = t.strip()
    while t.startswith("array<"):
        t = re.sub(r", i32\(\d+\)$", "", t[6:t.rindex(">")]).strip()
    return t


def fix_atomics(t):
    """Storage/workgroup members an atomic touches must be declared atomic; plain accesses become atomicLoad/Store."""
    touched = set()
    for m in re.finditer(r"\batomic(?:Add|Max|Min|Or|And|Xor|Exchange|CompareExchangeWeak|Load|Store|Sub)\(\s*&\(?", t):
        i = m.end()
        while t[i] == "(":
            i += 1
        r = re.compile(r"\w+").match(t, i)
        end = member_chain(t, r.end())
        path = re.findall(r"\.(\w+)", re.sub(r"\[[^\[\]]*(?:\[[^\[\]]*\][^\[\]]*)*\]", "", t[r.end():end]))
        touched.add((r.group(0), tuple(path)))
    decl = {m.group(1): m for m in re.finditer(r"var<(?:storage|workgroup)[^>]*> (\w+) : ([^;]+);", t)}
    for var, path in sorted(touched, key=str):
        if var not in decl:
            continue
        vtype = decl[var].group(2)
        mem = path[-1] if path else None
        if mem is None:
            if "atomic<" in vtype:
                continue
            new = re.sub(r"\bu32\b", "atomic<u32>", vtype, count=1)
            t = re.sub(r"(var<(?:storage|workgroup)[^>]*> " + var + r" : )[^;]+;", lambda m: m.group(1) + new + ";", t, count=1)
        else:
            sm, typ = None, vtype
            for step in path:  # the struct that declares the last member
                sm = structs(t).get(inner_type(typ))
                f = sm and re.search(r"\b" + step + r" : ([^\n]*?),?\s*(?:\n|$)", sm.group(2))
                if not f:
                    sm = None
                    break
                typ = f.group(1)
            if not sm:
                continue
            line = re.search(r"\b" + mem + r" : ([^\n]*?),?\s*(?:\n|$)", sm.group(2))
            if not line or "atomic<" in line.group(1):
                continue
            body = sm.group(0).replace(line.group(0), line.group(0).replace("u32", "atomic<u32>", 1), 1)
            t = t.replace(sm.group(0), body, 1)
        # plain accesses
        out, i = [], 0
        for m in re.finditer(r"\b" + var + r"\b", t):
            if m.start() < i:
                continue
            end = member_chain(t, m.end())
            acc = t[m.start():end]
            last = re.sub(r"\[[^\[\]]*(?:\[[^\[\]]*\][^\[\]]*)*\]", "", acc).split(".")[-1]
            if (mem is not None and last != mem) or (mem is None and "[" not in acc and "array<" in vtype):
                continue
            before = t[max(0, m.start() - 60):m.start()]
            if re.search(r"&\(*$", before) or re.search(r"var<[^>]*> $", before) or acc == var and mem:
                continue
            am = re.compile(r"\)*\s*=\s*(?!=)").match(t, end)
            if am:
                k = m.start()
                while t[k - 1] == "(":
                    k -= 1
                semi = t.index(";", am.end())
                out.append(t[i:k] + "atomicStore(&(" + acc + "), " + t[am.end():semi] + ");")
                i = semi + 1
            else:
                out.append(t[i:m.start()] + "atomicLoad(&(" + acc + "))")
                i = end
        t = "".join(out) + t[i:]
    return t


def fix_locations(t, stage, source):
    """Slang numbers a stage's inputs in the order they are first used: give each its GLSL location back."""
    want = {"in": {}, "out": {}}
    for loc, way, var in re.findall(
            r"layout\(location\s*=\s*(\d+)\)\s*(?:\w+\s+)*?\b(in|out)\s+(?:\w+\s+)+(\w+)\s*(?:\[[^\]]*\])?\s*;", source):
        want[way].setdefault(var, loc)
    m = re.search(r"@(?:vertex|fragment)\s*fn main\((.*?)\)\s*(?:->\s*(.*?))?\s*\{", t, re.S)
    if not m:
        return t
    sig = m.group(0)
    new = re.sub(r"@location\(\d+\)([^:,()]*?)\b(\w+?)_\d+ :",
                 lambda k: f"@location({want['in'][k.group(2)]}){k.group(1)}{k.group(0).split()[-2]} :"
                 if k.group(2) in want["in"] else k.group(0), sig)
    t = t.replace(sig, new, 1)
    st = structs(t)
    for way, names in (("in", re.findall(r":\s*(\w+)", m.group(1))), ("out", re.findall(r"^(\w+)$", (m.group(2) or "").strip()))):
        for n in names:
            if n not in st:
                continue
            def member(k):
                base = re.sub(r"_\d+$", "", k.group(3))
                if base not in want[way]:
                    return k.group(0)
                return f"@location({want[way][base]}){k.group(2)}{k.group(3)} :"
            body = re.sub(r"@location\((\d+)\)([^:\n]*?)(\w+) :", member, st[n].group(0))
            t = t.replace(st[n].group(0), body, 1)
    return t


def post(t, stage, points, name="", source=""):
    # wrapper struct { data : array<T, i32(S)>, } -> a runtime-sized array member
    for m in list(re.finditer(r"struct (\w+)\s*\{\s*(?:@align\(\d+\)\s*)?(\w+) : array<([\w<>, ]+?), i32\(" + S + r"\)>,\s*\};?", t)):
        wrap, field, elem = m.groups()
        t = t.replace(m.group(0), "")
        for mem in set(re.findall(r"(\w+) : " + wrap + r"\b", t)):
            t = re.sub(r"\b" + mem + r"\." + field + r"\b", mem, t)
        t = re.sub(r": " + wrap + r"\b", ": array<" + elem + ">", t)
    t = re.sub(r"array<([\w<>, ]+?), i32\(" + S + r"\)>", r"array<\1>", t)
    # a block Slang declared as an array of blocks: only element 0 exists
    st = structs(t)
    runtime = {n for n, m in st.items()
               if re.search(r": array<[\w<>, ]*?>,?\s*$", re.sub(r"array<[^;{}]*i32\(\d+\)>", "", m.group(2)).strip())}
    for var, block in re.findall(r"var<storage[^>]*> (\w+) : array<(\w+)>;", t):
        if block in runtime:
            t = t.replace(f"{var} : array<{block}>;", f"{var} : {block};")
            out, i = [], 0
            for m in re.finditer(r"\b" + var + r"\[", t):  # its first index is always 0, a literal or a parameter
                out.append(t[i:m.end() - 1])
                i = match_close(t, m.end() - 1, "[", "]") + 1
            t = "".join(out) + t[i:]
    t = re.sub(r"\bprecise var\b", "var", t)
    if stage != "compute":
        t = fix_locations(t, stage, source)
    t = fix_atomics(t)
    # Slang puts a combined sampler's texture at N and its sampler at N + 1: move the sampler out of the way
    tex = {(g, v): int(b) for b, g, v in re.findall(r"@binding\((\d+)\) @group\((\d+)\) var (\w+)_texture_\d+ :", t)}
    t = re.sub(r"@binding\((\d+)\) @group\((\d+)\) var ((\w+)_sampler_\d+ : sampler)",
               lambda m: f"@binding({tex.get((m.group(2), m.group(4)), int(m.group(1)) - 1) + SAMPLER_SHIFT}) "
                         f"@group({m.group(2)}) var {m.group(3)}", t)
    # drop what the shader never touches, and give storage images the access they need
    for line, var in re.findall(r"(@binding\(\d+\) @group\(\d+\) var(?:<[^>]*>)? (\w+) : [^;]+;\n)", t):
        if len(re.findall(r"\b" + var + r"\b", t)) == 1:
            t = t.replace(line, "")
    for var in re.findall(r"var (\w+) : texture_storage_\w+<\w+, read_write>;", t):
        uses = len(re.findall(r"\b" + var + r"\b", t)) - 1
        n_store = len(re.findall(r"\btextureStore\(\(*" + var + r"\b", t))
        n_load = len(re.findall(r"\btextureLoad\(\(*" + var + r"\b", t))
        n_dim = len(re.findall(r"\btextureDimensions\(\(*" + var + r"\b", t))
        if uses == n_store + n_load + n_dim and not (n_store and n_load):
            t = re.sub(r"(var " + var + r" : texture_storage_\w+<\w+, )read_write>", r"\1" + ("write>" if n_store else "read>"), t)
    # a buffer nothing writes is read-only (Slang declares them all read_write)
    for var in re.findall(r"var<storage, read_write> (\w+) :", t):
        written = "atomic<" in re.search(r"var<storage, read_write> " + var + r" : ([^;]+);", t).group(1)
        for m in re.finditer(r"\b" + var + r"\b", t):
            if written:
                break
            end = member_chain(t, m.end())
            if re.match(r"\)*\s*(?:[-+*/|&^]|<<|>>)?=(?!=)", t[end:end + 12]) or re.search(r"&\(*$", t[max(0, m.start() - 12):m.start()]):
                written = True
        block = re.search(r"var<storage, read_write> " + var + r" : (?:array<)?(\w+)", t).group(1)
        if not written and block in structs(t) and "atomic<" in structs(t)[block].group(2):
            written = True
        if not written:
            t = re.sub(r"var<storage, read_write> " + var + r"\b", "var<storage, read> " + var, t)
    if stage == "vertex":
        t = t.replace("@builtin(position)", "@invariant @builtin(position)")
    # the runtime's binding records
    recs = []
    for b, g, var, typ in re.findall(r"@binding\((\d+)\) @group\((\d+)\) var(?:<[^>]*>)? (\w+) : ([^;]+);", t):
        space = re.search(r"var(<[^>]*>)? " + var + r" :", t).group(1) or ""
        if "uniform" in space:
            kind = "uniform"
        elif "storage" in space:
            kind = "storage " + ("rw" if "read_write" in space else "ro")
        elif typ.startswith("sampler"):
            kind = "sampler " + ("cmp" if "comparison" in typ else "std")
        elif typ.startswith("texture_storage"):
            m = re.match(r"texture_storage_(\w+)<(\w+), (\w+)>", typ)
            kind = f"image {m.group(1)} {m.group(2)} {m.group(3)}"
        else:
            m = re.match(r"texture_(\w+?)(?:<(\w+)>)?$", typ)
            if not m:
                raise ValueError(f"unhandled binding {var} : {typ}")
            uses = len(re.findall(r"\b" + var + r"\b", t)) - 1
            plain = len(re.findall(r"\btexture(?:Load|Dimensions|NumLayers|NumLevels)\(\(*" + var + r"\b", t))
            kind = f"texture {m.group(1)} {m.group(2) or 'depth'} {'load' if uses == plain else 'filter'}"
        recs.append(f"//!b {g} {b} {kind} {var}")
    head = f"//!name {name}\n" + "".join(r + "\n" for r in sorted(recs))
    if stage == "fragment":  # colour targets the shader writes: the others need an empty write mask
        ret = re.search(r"@fragment\s*fn main\((?:[^()]|\([^()]*\))*\)\s*->\s*(?:@location\((\d+)\)|(\w+))", t)
        locs = []
        if ret and ret.group(1):
            locs = [ret.group(1)]
        elif ret and ret.group(2) in structs(t):
            locs = re.findall(r"@location\((\d+)\)", structs(t)[ret.group(2)].group(2))
        head += "//!out " + " ".join(locs) + "\n"
    if points:
        head += "//!points\n"
    return head + "diagnostic(off, derivative_uniformity);\n" + t


# ---------------------------------------------------------------------------------------------- jobs
def variants():
    """(output name, source, defines) of every sat_add_shader in CMakeLists.txt that names its source."""
    with open(os.path.join(ROOT, "CMakeLists.txt"), encoding="utf-8") as f:
        t = re.sub(r"^\s*#[^\n]*", "", f.read(), flags=re.M)
    outs = dict(re.findall(r'set\((\w+)\s+"\$\{SHADER_OUT_DIR\}/([\w.]+)\.spv"\)', t))
    jobs = []
    for var, src, rest in re.findall(r'sat_add_shader\(\$\{(\w+)\}\s+"\$\{SHADER_SRC_DIR\}/([\w.]+)"([^)]*(?:\([^)]*\)[^)]*)*)\)', t):
        if var in outs:
            jobs.append((outs[var], src, re.findall(r"-D\w+(?:=\w+)?", rest)))
    return jobs


def convert(job, tree, out, slangc):
    name, src, defs = job
    stage = STAGES[os.path.splitext(src)[1]]
    tmp = os.path.join(tree, "_out_" + name + ".wgsl")
    cmd = [slangc, "-lang", "glsl", "-allow-glsl", "-ignore-capabilities", "-stage", stage, "-entry", "main",
           "-target", "wgsl", "-I", "include", "-I", ".", *defs, src, "-o", tmp]
    try:
        p = subprocess.run(cmd, cwd=tree, capture_output=True, text=True, timeout=120)
    except subprocess.TimeoutExpired:
        return name, "slangc timed out"
    if p.returncode or not os.path.exists(tmp) or not os.path.getsize(tmp):
        err = [l for l in (p.stderr + p.stdout).splitlines() if "error" in l]
        return name, (err or ["no output"])[0][:200]
    with open(tmp, encoding="utf-8") as f:
        t = f.read()
    points = stage == "vertex" and "gl_PointSize" in re.sub(r"//[^\n]*", "", expand(src))
    try:
        t = post(t, stage, points, name, expand(src) + POINT_VERT_HEAD + "layout(location = 15) in vec2 webPointCoord;")
    except Exception as e:  # noqa: BLE001 - reported per shader
        return name, f"post-processing: {e!r}"
    with open(os.path.join(out, name + ".spv"), "w", encoding="utf-8", newline="\n") as f:
        f.write(t)
    return name, None


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out", required=True)
    ap.add_argument("--slangc", default=None)
    ap.add_argument("--jobs", type=int, default=max(2, (os.cpu_count() or 4) - 4))
    ap.add_argument("names", nargs="*", help="only these outputs (e.g. sat_sky.frag)")
    a = ap.parse_args()
    slangc = a.slangc or shutil.which("slangc") or os.path.join(os.environ.get("VULKAN_SDK", ""), "Bin", "slangc")
    os.makedirs(a.out, exist_ok=True)
    jobs = [(f, f, []) for f in sorted(os.listdir(SRC)) if os.path.splitext(f)[1] in STAGES] + variants()
    if a.names:
        jobs = [j for j in jobs if j[0] in a.names]
    with open(__file__, "rb") as f, open(SHIM, "rb") as g:
        tool = hashlib.sha1(f.read() + g.read()).hexdigest()
    todo, stamps = [], {}
    for j in jobs:
        h = hashlib.sha1((tool + expand(j[1]) + repr(j)).encode()).hexdigest()
        stamps[j[0]] = h
        try:
            with open(os.path.join(a.out, j[0] + ".hash")) as f:
                if f.read() == h and not a.names:
                    continue
        except OSError:
            pass
        todo.append(j)
    failed = {}
    with tempfile.TemporaryDirectory() as tree:
        for sub in ("", "include"):
            os.makedirs(os.path.join(tree, sub), exist_ok=True)
            d = os.path.join(SRC, sub)
            for f in os.listdir(d):
                p = os.path.join(d, f)
                if os.path.isfile(p) and f.endswith((".comp", ".vert", ".frag", ".glsl")):
                    with open(p, encoding="utf-8", errors="replace") as fh:
                        t = prep(fh.read(), f if not sub else p)
                    with open(os.path.join(tree, sub, f), "w", encoding="utf-8", newline="\n") as fh:
                        fh.write(t)
        shutil.copy(SHIM, os.path.join(tree, "include", "web_shim.glsl"))
        with cf.ThreadPoolExecutor(a.jobs) as ex:
            for name, err in ex.map(lambda j: convert(j, tree, a.out, slangc), todo):
                if err:
                    failed[name] = err
                else:
                    with open(os.path.join(a.out, name + ".hash"), "w") as f:
                        f.write(stamps[name])
    for n, e in failed.items():
        print(f"  FAILED {n}: {e}")
    print(f"shaders: {len(jobs)} wanted, {len(todo)} converted now, {len(failed)} failed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
