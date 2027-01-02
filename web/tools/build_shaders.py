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

import far_fields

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
        gap = int(off) - cur
        if gap % 4 or gap < 0:
            sys.exit(f"fix_offset: {decl} at {off} after byte {cur}")
        # single uints up to a vec4 boundary, vec4s, uints again (an array of uints has a stride of 16 in a uniform block)
        while cur < int(off):
            n = (int(off) - cur) // 16 if cur % 16 == 0 else 0
            out += f" vec4 webPad{i}_{cur}v[{n}];" if n else f" uint webPad{i}_{cur}u;"
            cur += 16 * n if n else 4
        out += " " + decl
        size = {"4": 16, "2": 8, "": 4}[re.match(r"\s*(?:[iu]?vec([24])|float|int|uint)\b", decl).group(1) or ""]
        arr = re.search(r"\[([\d\s*+()]+)\]", decl)
        if "[" in decl and not arr and i + 1 < len(parts):
            sys.exit(f"fix_offset: the length of {decl} is not a number")
        cur = int(off) + size * (eval(arr.group(1)) if arr else 1)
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
    "cloud_v2_lightning.comp": [(f"if (wgI {c}) {{", "uint li, uint wgI", "li, wgI")
                                for c in (">= kCv2RzWg0 && wgI < kCv2StvHop0", ">= 5u + 13u * kCv2StvG && wgI < kCv2StvHop0", "> 4u", "> 0u")],
    "cloud_v2_beamvol.comp": [(f"if (kMode == {m}u) {{", "mat3 enuToEcef, float eyeH, uvec3 webWg", "enuToEcef, eyeH, webWg") for m in (4, 3, 0, 1)],
}
WG_LOAD = """shared uint webWgX, webWgY, webWgZ;
uvec3 webWgLoad() {
    if (gl_LocalInvocationIndex == 0u) { webWgX = gl_WorkGroupID.x; webWgY = gl_WorkGroupID.y; webWgZ = gl_WorkGroupID.z; }
    barrier();
    return uvec3(webUniformLoad(webWgX), webUniformLoad(webWgY), webUniformLoad(webWgZ));
}
"""
# WebGPU guarantees 8 storage buffers per stage (10 in practice) and sat_orbit has 12: the reflector table (6 KB, read
# only) is bound as a uniform buffer, and the 64-byte beam dome lives behind the beam list in one GPU buffer (`//!b ...
# join`: web/vkwgpu puts the two VkBuffers there; both are cleared at the start of every frame).
# `precise` (orbitPhase's exact two-product) has no WGSL counterpart: each step goes through webExact(), an XOR with a
# uniform that is always 0, which no compiler can see through to contract or reorder it.
EXACT_WAS = """    precise float p = n * dtHi;
    precise float cn = 4097.0 * n;
    precise float nh = cn - (cn - n);
    precise float nl = n - nh;
    precise float ct = 4097.0 * dtHi;
    precise float th = ct - (ct - dtHi);
    precise float tl = dtHi - th;
"""
EXACT_NOW = """    float p = webExact(n * dtHi);
    float cn = webExact(4097.0 * n);
    float nh = webExact(cn - webExact(cn - n));
    float nl = webExact(n - nh);
    float ct = webExact(4097.0 * dtHi);
    float th = webExact(ct - webExact(ct - dtHi));
    float tl = webExact(dtHi - th);
"""
# WebGPU allows 16 samplers a stage; the sky with the terrain clipmap, the haze volume and the streets has 22. Textures the
# app samples alike share one (the equirectangular Earth and Milky Way maps: linear, longitude wraps, latitude clamps; the
# imagery and the streets' light; the clipmap's and the streets' small maps). The runtime compares the samplers the app binds
# there and says so if they ever differ (`//!b ... sampler`).
SHARES_SAMPLER = {"earthElevTex_sampler_0": ["earthDayTex_sampler_0", "earthNightTex_sampler_0", "earthSpecTex_sampler_0", "milkyWayTex_sampler_0"],
                  "giTex_sampler_0": ["stLightTex_sampler_0"], "tdClipB_sampler_0": ["stNearTex_sampler_0", "stGainTex_sampler_0"]}
BEAMS = 8192        # reflect_beam.glsl BEAM_MAX_ACTIVE == SatelliteSim.h kMaxActiveBeams
DOME_AT = (16 + BEAMS * 80 + 255) // 256 * 256    # GpuReflectBeams rounded up to a binding offset of 256
PATCH = {
    # (named so that the conversion stops when the list's length changes: DOME_AT is laid out for it)
    "reflect_beam.glsl": [(f"const uint BEAM_MAX_ACTIVE = {BEAMS}u;", f"const uint BEAM_MAX_ACTIVE = {BEAMS}u; ")],
    "sat_orbit.comp": [
        (EXACT_WAS, EXACT_NOW),
        ("precise float e = ((nh * th - p) + nh * tl + nl * th) + nl * tl;",
         "float e = webExact(webExact(webExact(webExact(webExact(nh * th) - p) + webExact(nh * tl)) + webExact(nl * th)) + webExact(nl * tl));"),
        ("precise float r = (p - k * TWO_PI_A) - k * TWO_PI_B;",
         "float r = webExact(webExact(p - webExact(k * TWO_PI_A)) - webExact(k * TWO_PI_B));"),
        ("precise float u = r + (e + n * dtLo + u0);", "float u = webExact(r + webExact(webExact(e + webExact(n * dtLo)) + u0));"),
        ("layout(set = 0, binding = 2) readonly buffer TargetECEFBuf {\n    vec4 targetsECEF[];",
         "layout(std140, set = 0, binding = 2) uniform TargetECEFBuf {\n    vec4 targetsECEF[402];"),
        ("    ReflectBeam  beams[BEAM_MAX_ACTIVE];\n};",
         f"    ReflectBeam  beams[BEAM_MAX_ACTIVE];\n    uint webDomePad[{(DOME_AT - 16 - BEAMS * 80) // 4}];\n    uint beamGlowDome[16];\n}};"),
        ("layout(set = 0, binding = 4) buffer BeamGlowDomeBuf {\n    uint beamGlowDome[NUM_BEAM_GLOW_SECTORS];\n};", "")],
    # an atlas of half the height: the browser's recorded storms have no full frames (SatelliteSimStormVol.cpp kCellsZ, storm_library.py)
    "cv2_stormvol.glsl": [("const vec3  kCv2VolSlots = vec3(20.0, 20.0, 8.0);", "const vec3  kCv2VolSlots = vec3(20.0, 20.0, 4.0);")],
    # the site is the same for the whole 4 x 4 x 4 group: said through the group's id
    "cloud_v2_beamvol.comp": [("uint  s = uint(c.z) / per;", "uint  s = gl_WorkGroupID.z * 4u / per;")],
    "sat_occlusion_heavy.comp": [
        ("for (uint baseL = 0u; baseL < sLobeCount; baseL += 64u) {",
         "uint webLobes = webUniformLoad(sLobeCount);\n    for (uint baseL = 0u; baseL < webLobes; baseL += 64u) {"),
        ("uint nAct = sActiveCount;", "uint nAct = webUniformLoad(sActiveCount);")],
    "mesh_deferred_light.comp": [
        ("layout(set = 1, binding = 5) uniform samplerCube probeCubes[8];",
         # slots 0 and 1 are all that exist (SatEnvProbes::kLiveProbes), and a stage has 16 textures
         " ".join(f"layout(set = 1, binding = {140 + i}) uniform samplerCube probeCubes_{i};" for i in range(2))),
        ("PROBE_CASE(0) PROBE_CASE(1) PROBE_CASE(2) PROBE_CASE(3) PROBE_CASE(4) PROBE_CASE(5) PROBE_CASE(6) PROBE_CASE(7)",
         "PROBE_CASE(0) PROBE_CASE(1)"),
        ("probeCubes[i]", "probeCubes_##i")],
}


# Shaders the app starts at a workgroup other than 0 (vkCmdDispatchBase): WebGPU always counts from 0, so the runtime hands the
# base over in the draw block (`//!base`; it says so in its log if such a dispatch meets a shader that is not named here).
DISPATCH_BASE = {"cloud_v2_stormmap.comp"}

# Storage images a shader only reads, bound as plain textures: a stage has 4 storage images, 8 on most desktops.
AS_TEXTURE = {"mesh_deferred_light.comp": ["reflG"]}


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
    text = re.sub(r"\bmat([234])\(\s*([0-9.]+)\s*\)", lambda m: "mat%s(%s)" % (m.group(1), ", ".join(   # a diagonal, which
        m.group(2) if r == c else "0.0" for c in range(int(m.group(1))) for r in range(int(m.group(1))))), text)  # Slang fills
    text = re.sub(r"^\s*invariant\s+gl_Position\s*;", "", text, flags=re.M)
    text = re.sub(r"^\s*layout\(early_fragment_tests\) in;", "", text, flags=re.M)  # WGSL's rule already, without discard
    if "gl_SampleMask[0]" in text:  # post() turns this output into the built-in
        text = re.sub(r"gl_SampleMask\[0\]\s*=\s*([^;]+);", r"webSampleMask = uint(\1);", text)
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
    elif ext == ".comp":
        if "gl_NumWorkGroups" in whole:
            head += DRAW_BLOCK + "#define gl_NumWorkGroups (webDraw.xyz)\n"
        if os.path.basename(name) in DISPATCH_BASE:
            head += DRAW_BLOCK + ("uvec3 webGroup() { return gl_WorkGroupID + uvec3(webViewport.xyz); }\n"
                                  "uvec3 webThread() { return webGroup() * gl_WorkGroupSize + gl_LocalInvocationID; }\n"
                                  "#define gl_WorkGroupID webGroup()\n#define gl_GlobalInvocationID webThread()\n")
        m = re.search(r"layout\(local_size_x = (\d+), local_size_y = (\d+), local_size_z = (\d+)\) in;", text)
        x, y, z = (int(v) for v in m.groups()) if m else (1, 1, 1)
        if x * y * z > 256:     # past WebGPU's 256 threads: the same group in slices of z, one after another
            assert "shared " not in whole and "barrier" not in whole and "gl_Local" not in whole, name
            n = -(-x * y * z // 256)
            text = text.replace(m.group(0), f"layout(local_size_x = {x}, local_size_y = {y}, local_size_z = {z // n}) in;")
            head += ("uvec3 webGid;\nuvec3 webRealGroup() { return gl_WorkGroupID; }\nuvec3 webRealLocal() { return gl_LocalInvocationID; }\n"
                     "#define gl_GlobalInvocationID webGid\n#define main webCompMain\n")
            tail = (f"\n#undef main\nvoid main() {{\n    for (uint k = 0u; k < {n}u; ++k) {{\n"
                    f"        webGid = webRealGroup() * uvec3({x}, {y}, {z}) + webRealLocal() + uvec3(0u, 0u, k * {z // n}u);\n"
                    "        webCompMain();\n    }\n}\n")
    if "webExact(" in text:
        if "#define gl_NumWorkGroups" not in head:
            head += DRAW_BLOCK
        head += "float webExact(float v) { return uintBitsToFloat(floatBitsToUint(v) ^ webDraw.w); }\n"
    if "webSampleMask" in text:
        head += "layout(location = 14) out uint webSampleMask;\n"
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
            new = re.sub(r"\b([ui]32)\b", r"atomic<\1>", vtype, count=1)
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
            body = sm.group(0).replace(line.group(0), re.sub(r"\b([ui]32)\b", r"atomic<\1>", line.group(0), count=1), 1)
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
    # A vector of atomics is an array of them (the same bytes in a storage buffer; Slang writes their components as [i]).
    return re.sub(r"\bvec([24])<(atomic<[iu]32>)>", r"array<\2, i32(\1)>", t)


def private_arguments(t):
    """A global handed to an `out` parameter: WGSL's parameters point at a function's own variables, so a local stands in."""
    glob = dict(re.findall(r"^var<private> (\w+) : ([^;=]+);", t, re.M))
    out, n = [], 0
    for line in t.split("\n"):
        used = [v for v in re.findall(r"(?<!atomicLoad\()&\((\w+)\)", line) if v in glob]
        if used:
            pre, post_ = [], []
            for v in dict.fromkeys(used):
                pre.append(f"var webArg{n} : {glob[v]} = {v};")
                line = line.replace(f"&({v})", f"&(webArg{n})")
                post_.append(f"{v} = webArg{n};")
                n += 1
            if not line.rstrip().endswith(";") or line.lstrip().startswith("return"):
                raise ValueError(f"a global as an argument, in a line this cannot take apart: {line.strip()[:80]}")
            line = " ".join(pre + [line.strip()] + post_)
        out.append(line)
    return "\n".join(out)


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


def negations(t):
    """slangc (2026.1) writes -(a + b) of vectors as (vec3<f32>(0) - a + b): the operand gets its parentheses back."""
    start = re.compile(r"\((?:vec[234]<\w+>|mat[234]x[234]<\w+>)\(0\) - ")
    out, at = [], 0
    while m := start.search(t, at):
        i, depth = m.end(), 0
        while depth or t[i] != ")":
            depth += {"(": 1, "[": 1, ")": -1, "]": -1}.get(t[i], 0)
            i += 1
        out.append(t[at:m.end()] + "(" + negations(t[m.end():i]) + ")")
        at = i
    return "".join(out) + t[at:]


# Storage formats, GLSL to WGSL. Core WebGPU cannot store to rg16float: those images are kept as rgba16float
# (web/vkwgpu/resources.cpp, vmaCreateImage). rgba16 (unorm) is held as rgba16float too (formatInfo). r8unorm needs the device
# feature texture-formats-tier1; without it formatInfo says the format takes no storage, and the app does without the pass.
STORED = {"rgba8": "rgba8unorm", "rgba16f": "rgba16float", "rgba32f": "rgba32float", "r32f": "r32float", "rg32f": "rg32float",
          "r32ui": "r32uint", "rg32ui": "rg32uint", "rgba32ui": "rgba32uint", "rg16f": "rgba16float",
          "r8": "r8unorm", "rgba16": "rgba16float"}


def fix_formats(t, name, source):
    """slangc guesses a format it cannot express (rg16f became rgba32float): take the declared one."""
    for q, var in re.findall(r"layout\s*\(([^)]*)\)\s*uniform\s+(?:\w+\s+)*?[ui]?image\w+\s+(\w+)", source):
        fmt = [x.strip() for x in q.split(",") if "=" not in x]
        if fmt:
            if fmt[0] not in STORED:
                raise ValueError(f"{name}: no storage format for {fmt[0]} ({var})")
            t = re.sub(r"(var " + var + r"_\d+ : texture_storage_\w+<)\w+", r"\g<1>" + STORED[fmt[0]], t)
    return t


LOOP_CAP = 1048576      # more turns than any loop here takes


def finite_loops(t):
    """Give every loop a counter with a constant limit, in the form Tint can prove finite.

    Slang writes `for(;;)` with the counter outside. Chrome cannot tell that such a loop ends, so it adds a 64-bit
    countdown to every turn of it: the GPU pays for it in each march, and its shader compiler (DXC) spent 15 of the big
    sky's 19 s analysing those countdowns (2026-12-23, web/README.md). What passes as finite is a 32-bit counter declared
    in the loop's own header, stepped by one, with a constant limit. The loop's own counter becomes that where every path
    to the next turn steps it, it starts from a constant and nothing reads it after the loop; otherwise one is added."""
    out, i, n = [], 0, 0
    for m in re.finditer(r"for\(;;\)\s*(?=\{)", t):
        out.append([i, m.start(), m.end()])
        i = m.end()
    fns = [m.start() for m in re.finditer(r"\nfn ", t)] + [len(t)]
    text, last, dead = [], 0, []
    for _, a, b in out:
        end = match_close(t, b, "{", "}") + 1
        own = own_counter(t, a, t[b:end], max(f for f in fns if f < a) if fns[0] < a else 0, min(f for f in fns if f > a), end)
        if own:
            head, decl, steps = own
            dead += [decl] + [(b + x, b + y) for x, y in steps]
        else:
            head = f"for(var webTurn{n} : i32 = i32(0); webTurn{n} < i32({LOOP_CAP}); webTurn{n} = webTurn{n} + i32(1))\n"
            n += 1
        text.append((a, b, head))
    for a, b, new in sorted(text + [(x, y, "") for x, y in dead], reverse=True):
        t = t[:a] + new + t[b:]
    return t


def own_counter(t, a, body, fn0, fn1, end):
    """(the loop's new header, the counter's declaration, its steps in the body) when the counter can move there."""
    m = re.match(r"\{\s*if\((\w+) (<=?|>=?) ([^;{}]*)\)\s*\{\s*\}\s*else\s*\{\s*break;\s*\}", body)
    if not m:
        return None
    v, op, limit = m.groups()
    d = re.search(r"\n *var " + v + r" : ([iu]32) = \1\((-?\d+)\);(?=(?:\s*var \w+ : [^;{}]*;)*\s*$)", t[fn0:a])
    if not d or abs(int(d.group(2))) > 1000:
        return None
    kind, one = d.group(1), f"{v} = {v} {'+' if op[0] == '<' else '-'} {d.group(1)}(1);"
    decl = (fn0 + d.start(), fn0 + d.end())
    word = r"\b" + v + r"\b"
    if re.search(word, t[decl[1]:a]) or re.search(word, t[end:fn1]) or re.search(r"&\(?" + v + r"\b", body):
        return None
    steps = [(k.start(), k.end()) for k in re.finditer(r"\s*" + re.escape(one), body)]
    if not steps or len(steps) != len(re.findall(word + r" = ", body)):
        return None
    copies = r"(?:\s*(?!" + v + r"\b)\w+ = [^;{}]*;)*\s*"      # what else is set for the next turn
    inner = [(k.end(), match_close(body, k.end(), "{", "}")) for k in re.finditer(r"for\(;;\)\s*(?=\{)", body)]
    own = [k.start() for k in re.finditer(r"\bcontinue;", body) if not any(x < k.start() < y for x, y in inner)]
    ends = []
    for x, y in steps:
        k = re.match(copies + r"(continue;|\}$)", body[y:])
        if not k or re.search(word, body[y:y + k.end()]) or any(p < x < q for p, q in inner):
            return None
        ends.append(y + k.start(1))
    tail = len(body) - 1
    if any(c not in ends for c in own) or (tail not in ends and not re.search(r"\b(?:break|continue|return[^;{}]*);\s*\}$", body)):
        return None
    cap = "" if re.fullmatch(kind + r"\(-?\d+\)", limit) or op[0] == ">" else f"{v} < {kind}({LOOP_CAP})"
    if op[0] == ">" and not re.fullmatch(kind + r"\(-?\d+\)", limit):
        return None
    return f"for(var {v} : {kind} = {kind}({d.group(2)}); {cap}; {one[:-1]})\n", decl, steps


# Images with a single level. texture() of one in a fragment shader takes its level from the neighbouring pixels, which is
# undefined past a branch or a loop they left differently: the S22 read 0 there and shaded no ground (web/MOBILE.md, "The
# missing ground"). Level 0 is what it means everywhere, so say so. (A new image: here only if it is created without mips.)
ONE_LEVEL = {"cloudTargetA", "cloudTargetB", "sceneDepthTex", "sceneDepth", "skyApTex", "cloudNoiseTex", "auroraNoiseTex",
             "splatTex", "fieldTex", "gradTex", "frameTex", "glareTex"}


def level_zero(t):
    out, i = [], 0
    for m in re.finditer(r"\btextureSample(?=\(\(?(\w+?)_texture_\d+\b)", t):
        if m.group(1) in ONE_LEVEL and m.start() >= i:
            end = match_close(t, m.end())
            out += [t[i:m.start()], "textureSampleLevel", level_zero(t[m.end():end]), ", (0.0f))"]
            i = end + 1
    return "".join(out) + t[i:]


def post(t, stage, points, name="", source=""):
    t = fix_formats(negations(t), name, source)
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
    if stage == "fragment":
        t = level_zero(t)
    t = private_arguments(fix_atomics(t))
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
    def read_from(t, var, other):      # its loads, now of a texture (which has mip levels)
        out, i = [], 0
        for m in re.finditer(r"\btextureLoad\(\(*" + var + r"\b", t):
            end = match_close(t, t.index("(", m.start()))
            out += [t[i:m.start()], t[m.start():end].replace(var, other, 1), ", 0"]
            i = end
        return "".join(out) + t[i:]
    for want in AS_TEXTURE.get(name, []):
        m = re.search(r"var (" + want + r"_\d+) : texture_storage_(\w+)<(\w+), read>;", t)
        if m:
            t = read_from(t, m.group(1), m.group(1))
            t = t.replace(m.group(0), f"var {m.group(1)} : texture_{m.group(2)}<{'u32' if 'uint' in m.group(3) else 'f32'}>;")
    # A storage texture both read and written: core WebGPU has that for the r32 formats only. The shader reads a copy
    # instead (binding + 400), which the runtime refreshes before a dispatch if the image has changed since: the same
    # picture for a shader that reads what EARLIER dispatches wrote, as all of these do.
    for b, g, var, dim, fmt in re.findall(
            r"@binding\((\d+)\) @group\((\d+)\) var (\w+) : texture_storage_(\w+)<((?!r32)\w+), read_write>;", t):
        t = read_from(t, var, var + "_was")
        t = re.sub(r"(@binding\(" + b + r"\) @group\(" + g + r"\) var " + var + r" : [^;]*), read_write>;",
                   rf"\1, write>;\n@binding({int(b) + 400}) @group({g}) var {var}_was : texture_{dim}<f32>;", t)
        recs.append(f"//!b {g} {int(b) + 400} copy {dim} {b}")
    shared = {}
    if len(re.findall(r" var \w+ : sampler;", t)) > 16:
        decl = lambda v: re.search(r"@binding\((\d+)\) @group\((\d+)\) var " + v + r" : sampler;", t)
        for one, others in SHARES_SAMPLER.items():
            for v in others:
                m, o = decl(v), decl(one)
                if not m or not o:
                    continue
                assert m.group(2) == o.group(2), name
                shared.setdefault(one, []).append(m.group(1))
                t = re.sub(r"\b" + v + r"\b", one, t.replace(m.group(0), ""))
        assert len(re.findall(r" var \w+ : sampler;", t)) <= 16, name
    for b, g, var, typ in re.findall(r"@binding\((\d+)\) @group\((\d+)\) var(?:<[^>]*>)? (\w+) : ([^;]+);", t):
        if var.endswith("_was"):
            continue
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
        recs.append(f"//!b {g} {b} {kind} {var}" + " ".join([""] + shared.get(var, [])))
    if name in DISPATCH_BASE:
        recs.append("//!base")
    if "webDomePad" in t:
        recs.append(f"//!b 0 4 join 3 {DOME_AT}")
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
    return head + "diagnostic(off, derivative_uniformity);\n" + finite_loops(t)


# ---------------------------------------------------------------------------------------------- jobs
def unroll(m):
    """A CMake foreach over a plain list, written out: one copy of the body per item (and its upper-case twin)."""
    var, items, body = m.groups()
    if "sat_add_shader" not in body or "$" in items:
        return m.group(0)
    out = []
    for i, item in enumerate(items.split()):
        b = body.replace("${%s_UC}" % var, item.upper()).replace("${%s}" % var, item)
        out.append(re.sub(r"\b%s_SPV\b" % var, f"{var}_{i}_SPV", b))
    return "".join(out)


def variants():
    """(output name, source, defines) of every sat_add_shader in CMakeLists.txt that names its source."""
    with open(os.path.join(ROOT, "CMakeLists.txt"), encoding="utf-8") as f:
        t = re.sub(r"^\s*#[^\n]*", "", f.read(), flags=re.M)
    t = re.sub(r"foreach\((\w+)\s+([^)]*)\)(.*?)endforeach\(\)", unroll, t, flags=re.S)
    # In order: a loop sets the same variable to another name each time round.
    outs, jobs = {}, []
    for name, to, var, src, rest in re.findall(r'set\((\w+)\s+"\$\{SHADER_OUT_DIR\}/([\w.]+)\.spv"\)|sat_add_shader\(\$\{(\w+)\}\s+"\$\{SHADER_SRC_DIR\}/([\w.]+)"\s+"[^"]*"([^)]*)\)', t):
        if name:
            outs[name] = to
        elif var in outs:
            defs = re.findall(r"-D\w+(?:=\w+)?", rest)
            if not defs:
                sys.exit(f"{outs[var]}: a variant without defines: CMakeLists.txt changed shape, fix variants()")
            jobs.append((outs[var], src, defs))
    return jobs


def convert(job, tree, out, slangc):
    name, src, defs = job
    stage = STAGES[os.path.splitext(src)[1]]
    tmp = os.path.join(tree, "_out_" + name + ".wgsl")
    cmd = [slangc, "-lang", "glsl", "-allow-glsl", "-ignore-capabilities", "-stage", stage, "-entry", "main",
           "-target", "wgsl", "-matrix-layout-row-major", "-I", "include", "-I", ".", *defs, src, "-o", tmp]
    try:
        p = subprocess.run(cmd, cwd=tree, capture_output=True, text=True, timeout=120)
    except subprocess.TimeoutExpired:
        return name, "slangc timed out"
    if p.returncode or not os.path.exists(tmp) or not os.path.getsize(tmp):
        err = [l for l in (p.stderr + p.stdout).splitlines() if "error" in l]
        return name, (err or ["no output"])[0][:200]
    with open(tmp, encoding="utf-8") as f:
        t = re.sub(r"@location\(\d+\)(\s+webSampleMask\w* :)", r"@builtin(sample_mask)\1", f.read())
    points = stage == "vertex" and "gl_PointSize" in re.sub(r"//[^\n]*", "", expand(src))
    try:
        t = post(t, stage, points, name, expand(src) + POINT_VERT_HEAD + "layout(location = 15) in vec2 webPointCoord;")
        t = far_fields.with_far_edits(t)
    except Exception as e:  # noqa: BLE001 - reported per shader
        return name, f"post-processing: {e!r}"
    with open(os.path.join(out, name + ".spv"), "w", encoding="utf-8", newline="\n") as f:
        f.write(t)
    return name, None


# Shaders that may fail to convert: both belong to the old demos that src/main.cpp has switched off (Particles, Scene3DDemo).
# Any other failure ends the build. Neither is in the pack, so a page that asks for one stops with "Cannot open shader"
# (VulkanContext::loadShader).
MAY_FAIL = {
    "particles_update.comp": "Slang: unhandled use of array-like SSBO",
    "scene_mesh.vert": "Slang: a function that does not return in every case",
}


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out", required=True)
    ap.add_argument("--slangc", default=None)
    ap.add_argument("--jobs", type=int, default=max(2, (os.cpu_count() or 4) - 4))
    ap.add_argument("--variant", help="one more output: name=source,-DA,-DB (tests); nothing else is converted")
    ap.add_argument("names", nargs="*", help="only these outputs (e.g. sat_sky.frag)")
    a = ap.parse_args()
    slangc = a.slangc or shutil.which("slangc") or os.path.join(os.environ.get("VULKAN_SDK", ""), "Bin" if os.name == "nt" else "bin", "slangc")
    os.makedirs(a.out, exist_ok=True)
    jobs = [(f, f, []) for f in sorted(os.listdir(SRC)) if os.path.splitext(f)[1] in STAGES] + variants()
    # Streamed elevation (shaders/include/terrain_stream.glsl): the terrain clipmap's bake and every reader of it.
    # The passes that stand things on the ground read it there too (the desktop's evaluate the detail or take the DEM).
    clip = ("terrain_clip_bake.comp", "terrain_raster.vert", "water_land.comp", "road_cars.vert")
    jobs += [(s.replace(".comp", "_clip.comp"), s, ["-DTD_CLIPMAP"])
             for s in ("city_sprites.comp", "bolt_ground.comp", "wildfire_ground.comp", "terrain_probe.comp")]
    jobs.append(("city_sprites_phone.comp", "city_sprites.comp", ["-DCITY_PHONE", "-DTD_CLIPMAP"]))
    jobs += [(f"{s}_phone.comp", f"{s}.comp", ["-DPHONE_PIECES"]) for s in ("glare_cluster", "water_points", "sat_rebake")]
    jobs.append(("sat_orbit_stats_phone.comp", "sat_orbit.comp", ["-DSAT_STATS", "-DPHONE_PIECES"]))
    jobs.append(("city_sprites_sensor_clip.comp", "city_sprites.comp", ["-DCITY_SENSOR", "-DTD_CLIPMAP", "-DTD_CLIP_SET=2"]))
    jobs = [(n, s, d + ["-DTD_STREAM", "-DSKY_NO_PLANS"] if "-DTD_CLIPMAP" in d or n in clip else d) for n, s, d in jobs]
    # The lightning pass's five jobs, a pipeline each (cloud_v2_lightning.comp CV2_LT_PART).
    jobs = [j for j in jobs if j[0] != "cloud_v2_lightning.comp"] + [
        (f"cloud_v2_lightning_{i}.comp", "cloud_v2_lightning.comp", [f"-DCV2_LT_PART={i}"]) for i in range(5)]
    if a.variant:
        name, rest = a.variant.split("=", 1)
        jobs, a.names = [(name, rest.split(",")[0], rest.split(",")[1:])], [name]
    # One job a name (CMakeLists.txt and the list above both name some): two writing one file would leave whichever ended last.
    for n in {j[0] for j in jobs}:
        same = [j for j in jobs if j[0] == n]
        if any(j[1] != same[0][1] or set(j[2]) != set(same[0][2]) for j in same):
            sys.exit(f"{n}: asked for from different sources: {same}")
    jobs = list({j[0]: j for j in jobs}.values())
    if a.names:
        jobs = [j for j in jobs if j[0] in a.names]
    with open(__file__, "rb") as f, open(SHIM, "rb") as g, open(far_fields.__file__, "rb") as h:
        tool = hashlib.sha1(f.read() + g.read() + h.read()).hexdigest()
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
                    for ext in (".spv", ".hash"):  # never leave an older shader's output under this name
                        if os.path.exists(os.path.join(a.out, name + ext)):
                            os.remove(os.path.join(a.out, name + ext))
                else:
                    with open(os.path.join(a.out, name + ".hash"), "w") as f:
                        f.write(stamps[name])
    bad = [n for n in failed if n not in MAY_FAIL]
    for n, e in failed.items():
        print(f"  FAILED {n}: {e}" if n in bad else f"  not converted, not used ({MAY_FAIL[n]}): {n}")
    print(f"shaders: {len(jobs)} wanted, {len(todo)} converted now, {len(failed)} failed")
    if bad:
        print(f"ERROR: {len(bad)} shader(s) the browser needs did not convert: {', '.join(bad)}")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
