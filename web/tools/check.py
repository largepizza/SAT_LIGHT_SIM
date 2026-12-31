#!/usr/bin/env python3
"""Does the browser build still take the desktop's code? python web/tools/check.py [--no-browser] [--desktop <shader dir>]

Without Emscripten, a C++ build or the graphics card, in a minute and a half (seconds when few shaders changed):
  1  every shader and variant is converted (build_shaders.py): its patches and hoists must still match the text
  2  no stage binds more than WebGPU gives (what the converter shares, folds or joins has been taken off)
  3  every Vulkan call and image format src/ names exists in web/vkwgpu
  4  a headless Chrome (software adapter) compiles every converted shader
  5  every buffer member lies where the desktop's SPIR-V has it, if a desktop build is there and as new as shaders/
The converted shaders go to web/build/shaders, where the next build finds them. Exits 1 and says what does not fit.
"""
import argparse
import glob
import os
import re
import subprocess
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
TOOLS = os.path.join(ROOT, "web", "tools")
# What a desktop graphics card gives in Chrome, per stage. A texture past 16 shuts out devices with WebGPU's least; the app has a way
# around that for the terrain clipmap (its shaders are not made there), and the cloud march needs 17.
LIMITS = {"texture": 48, "sampler": 16, "storage": 10, "image": 8, "uniform": 12}
FEW_TEXTURES = re.compile(r"_clip\.frag|_clip\.comp|cloud_v2_march\.comp")
# Named in src/ but never reached in a browser.
NOT_THERE = {"vkAllocateMemory", "vkFreeMemory"}


def text(pattern):
    return {p: open(p, encoding="utf-8", errors="replace").read() for p in glob.glob(os.path.join(ROOT, *pattern.split("/")), recursive=True)}


def limits(folder):
    bad = []
    for p in sorted(glob.glob(os.path.join(folder, "*.spv"))):
        n = dict.fromkeys(LIMITS, 0)
        for line in open(p, encoding="utf-8"):
            if not line.startswith("//!"):
                break
            w = line.split()
            if w[0] == "//!b" and w[1] != "3":
                kind = {"copy": "texture"}.get(w[3], w[3])
                n[kind] = n.get(kind, 0) + 1
        name = os.path.basename(p)[:-4]
        bad += [f"{name}: {n[k]} {k} bindings, {most} is the most" for k, most in LIMITS.items() if n[k] > most]
        if n["texture"] > 16 and not FEW_TEXTURES.search(name):
            bad.append(f"{name}: {n['texture']} textures: a device with 16 cannot make it (allow it in FEW_TEXTURES if the app does without)")
    return bad


def vulkan():
    src = "\n".join(re.sub(r"//[^\n]*", "", t) for ext in ("cpp", "h") for t in text(f"src/**/*.{ext}").values())
    web = "\n".join(text("web/vkwgpu/*").values()) + "\n".join(text("web/include/*").values())
    have = set(re.findall(r"\b(vk[A-Z]\w+)\s*\(", web))
    bad = [f"{f}: called in src/, not in web/vkwgpu" for f in sorted(set(re.findall(r"\b(vk[A-Z]\w+)\s*\(", src)) - have - NOT_THERE)]
    known = set(re.findall(r"\bVK_FORMAT_\w+", web))
    feature = re.compile(r"VK_FORMAT_FEATURE_|VK_FORMAT_UNDEFINED")
    return bad, sorted(f for f in set(re.findall(r"\bVK_FORMAT_\w+", src)) - known if not feature.match(f))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out", default=os.path.join(ROOT, "web", "build", "shaders"))
    ap.add_argument("--desktop", help="a desktop build's shaders (default: build/Release/shaders, if they are as new as the sources)")
    ap.add_argument("--no-browser", action="store_true")
    a = ap.parse_args()
    failed = []

    def step(what, bad):
        print(f"{'FAILED' if bad else 'ok'}: {what}", flush=True)
        for b in bad if isinstance(bad, list) else []:
            print("   ", b)
        if bad:
            failed.append(what)

    step("the shaders convert", subprocess.run([sys.executable, os.path.join(TOOLS, "build_shaders.py"), "--out", a.out]).returncode != 0)
    step("bindings a stage", limits(a.out))
    calls, formats = vulkan()
    step("Vulkan calls", calls)
    if formats:
        print("    formats the browser does not have (the app must ask for them first):", " ".join(formats))
    if not a.no_browser:
        r = subprocess.run(["node", os.path.join(TOOLS, "check_shaders.js"), a.out], capture_output=True, text=True, encoding="utf-8")
        step("Chrome compiles them", [x for x in r.stdout.splitlines() if x.startswith(("part", "  ", "FATAL"))] if r.returncode else False)
    desktop = a.desktop or os.path.join(ROOT, "build", "Release", "shaders")
    spv = glob.glob(os.path.join(desktop, "*.spv"))
    newest = max(map(os.path.getmtime, glob.glob(os.path.join(ROOT, "shaders", "**", "*.*"), recursive=True)))
    if not spv or not a.desktop and max(map(os.path.getmtime, spv)) < newest:
        print(f"skipped: buffer layouts (no desktop build as new as shaders/ in {desktop})")
    else:
        r = subprocess.run([sys.executable, os.path.join(TOOLS, "check_layouts.py"), a.out, desktop], capture_output=True, text=True)
        lines = [x for x in r.stdout.splitlines() if x.startswith("    ") and "beamGlowDome" not in x]      # (the one intended difference)
        step("buffer layouts", lines if lines else r.returncode != 0)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
