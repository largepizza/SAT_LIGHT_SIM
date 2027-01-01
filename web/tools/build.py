#!/usr/bin/env python3
"""Build the web app: python web/tools/build.py [--build web/build] [--emsdk <dir>] [--jobs N] [--only cpp|shaders|files]

Needs Emscripten 7 (EMSDK or --emsdk), CMake, Ninja and the Vulkan SDK (headers, slangc). Dependencies are fetched at the
desktop build's pins; a desktop build tree's copies are used when they are there.
"""
import argparse
import glob
import os
import shutil
import subprocess
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
WEB = os.path.join(ROOT, "web")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--build", default=os.path.join(WEB, "build"))
    ap.add_argument("--emsdk", default=os.environ.get("EMSDK"))
    ap.add_argument("--deps", default=os.path.join(ROOT, "build", "_deps"), help="a desktop build's _deps folder to reuse")
    ap.add_argument("--jobs", type=int, default=max(2, (os.cpu_count() or 4) - 4))
    ap.add_argument("--only", choices=["cpp", "shaders", "files"])
    a = ap.parse_args()
    if not a.emsdk:
        sys.exit("set EMSDK (or --emsdk) to an Emscripten SDK folder")
    build = os.path.abspath(a.build)
    os.makedirs(build, exist_ok=True)
    em = os.path.join(a.emsdk, "upstream", "emscripten")
    env = dict(os.environ, EM_CONFIG=os.path.join(a.emsdk, ".emscripten"))
    py = glob.glob(os.path.join(a.emsdk, "python", "*", "python.exe"))
    if py:
        env["EMSDK_PYTHON"] = py[0]
    ninja = shutil.which("ninja") or next(iter(glob.glob(
        "C:/Program Files/Microsoft Visual Studio/*/*/Common7/IDE/CommonExtensions/Microsoft/CMake/Ninja/ninja.exe")), "ninja")
    low = {"creationflags": subprocess.BELOW_NORMAL_PRIORITY_CLASS} if os.name == "nt" else {}  # the machine stays usable
    if a.only in (None, "cpp"):
        if not os.path.exists(os.path.join(build, "build.ninja")):
            cmd = ["cmake", "-S", WEB, "-B", build, "-G", "Ninja", "-DCMAKE_MAKE_PROGRAM=" + ninja, "-DCMAKE_BUILD_TYPE=Release",
                   "-DCMAKE_TOOLCHAIN_FILE=" + os.path.join(em, "cmake", "Modules", "Platform", "Emscripten.cmake")]
            for d in ("glm", "clay", "stb", "miniaudio", "nlohmann_json"):
                p = os.path.join(a.deps, d + "-src")
                if os.path.isdir(p):
                    cmd.append(f"-DFETCHCONTENT_SOURCE_DIR_{d.upper()}={p}")
            subprocess.run(cmd, env=env, check=True)
        r = subprocess.run([ninja, "-C", build, "-j", str(a.jobs)], env=env, **low)
        if r.returncode:
            return r.returncode
    if a.only in (None, "shaders"):
        subprocess.run([sys.executable, os.path.join(WEB, "tools", "build_shaders.py"), "--out", os.path.join(build, "shaders")], check=True)
    if a.only in (None, "files", "shaders"):
        subprocess.run([sys.executable, os.path.join(WEB, "tools", "phone_maps.py"), build], check=True)
        subprocess.run([sys.executable, os.path.join(WEB, "tools", "storm_library.py"), build], check=True)
        subprocess.run([sys.executable, os.path.join(WEB, "tools", "files.py"), build], check=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
