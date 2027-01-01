#!/usr/bin/env python3
"""The noise volumes the app computes on the graphics card at startup, computed on the CPU: python web/tools/bake_noise.py

For tests on Chrome's software adapter, where those three dispatches take an hour: the Vulkan layer loads
<build>/test_noise/<shader>.rgba8 there instead (web/vkwgpu/commands.cpp, softBake). The shaders' own text is compiled as
C++ (they are plain arithmetic), so the texels are the shaders' own. Needs EMSDK and a desktop build's glm sources
(--glm <dir>).
"""
import argparse
import os
import re
import subprocess
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
JOBS = {"cloud_noise.comp": (192, 192, 192), "cloud_warp_noise.comp": (192, 192, 192), "aurora_noise.comp": (1024, 16, 256)}
HEAD = """#include <glm/glm.hpp>
#include <cstdint>
#include <cstdio>
#include <thread>
#include <vector>
#include <atomic>
using namespace glm;
struct Image { ivec3 n; std::vector<uint8_t> px; };
static ivec3 imageSize(const Image &i) { return i.n; }
static void imageStore(Image &i, ivec3 c, vec4 v)
{
    uint8_t *p = &i.px[4 * (c.x + (size_t)i.n.x * (c.y + (size_t)i.n.y * c.z))];
    for (int k = 0; k < 4; ++k) p[k] = (uint8_t)(clamp(v[k], 0.f, 1.f) * 255.f + 0.5f);
}
"""


def convert(name, size):
    with open(os.path.join(ROOT, "shaders", name), encoding="utf-8") as f:
        s = re.sub(r"//[^\n]*", "", f.read())
    s = re.sub(r"#version[^\n]*|layout\(local_size[^;]*;", "", s)
    image = re.search(r"layout\(rgba8[^;]*image3D (\w+);", s)
    s = s.replace(image.group(0), f"static Image {image.group(1)};\nstatic thread_local uvec3 gl_GlobalInvocationID;")
    s = re.sub(r"(?<![\w.])(\d+\.\d*(?:e-?\d+)?|\d+e-?\d+)(?![\w.])", r"\1f", s)
    s = s.replace("void main()", "static void shaderMain()")
    ns = re.sub(r"\W", "_", name)
    return ns, f"namespace {ns} {{\n{s}\nstatic Image &run() {{ {image.group(1)}.n = ivec3{size}; " \
               f"{image.group(1)}.px.resize({4 * size[0] * size[1] * size[2]}); slices({size[2]}, [](int z) {{ " \
               f"for (int y = 0; y < {size[1]}; ++y) for (int x = 0; x < {size[0]}; ++x) {{ " \
               f"gl_GlobalInvocationID = uvec3(x, y, z); shaderMain(); }} }}); return {image.group(1)}; }}\n}}\n"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--glm", default=os.path.join(ROOT, "build", "_deps", "glm-src"))
    ap.add_argument("--out", default=os.path.join(ROOT, "web", "build", "test_noise"))
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    src = HEAD + """template <class F> static void slices(int n, F f)
{
    std::atomic<int> next{0};
    std::vector<std::thread> t;
    for (int i = 0; i < 6; ++i) t.emplace_back([&] { for (int z; (z = next++) < n;) f(z); });
    for (auto &x : t) x.join();
}
"""
    names = []
    for name, size in JOBS.items():
        ns, code = convert(name, size)
        src += code
        names.append((ns, name))
    src += "int main(int, char **v)\n{\n"
    for ns, name in names:
        src += f'    {{ Image &i = {ns}::run(); FILE *f = fopen((std::string(v[1]) + "/{name}.rgba8").c_str(), "wb");\n' \
               f'      if (!f || fwrite(i.px.data(), 1, i.px.size(), f) != i.px.size()) return 1; fclose(f); puts("{name}"); }}\n'
    src += "}\n"
    work = os.path.join(a.out, "..", "bake_noise")
    os.makedirs(work, exist_ok=True)
    cpp, js = os.path.join(work, "bake.cpp"), os.path.join(work, "bake.js")
    with open(cpp, "w", newline="\n") as f:
        f.write(src.replace("#include <cstdio>\n", "#include <cstdio>\n#include <string>\n"))
    emcc = os.path.join(os.environ["EMSDK"], "upstream", "emscripten", "em++.exe" if os.name == "nt" else "em++")
    env = dict(os.environ, EM_CONFIG=os.path.join(os.environ["EMSDK"], ".emscripten"))
    subprocess.run([emcc, "-std=c++20", "-O3", "-msimd128", "-pthread", "-sPROXY_TO_PTHREAD", "-sEXIT_RUNTIME", "-sNODERAWFS",
                    "-sPTHREAD_POOL_SIZE=7", "-sINITIAL_MEMORY=256MB", "-I", a.glm, cpp, "-o", js], check=True, env=env)
    subprocess.run(["node", js, a.out.replace("\\", "/")], check=True)


if __name__ == "__main__":
    sys.exit(main())
