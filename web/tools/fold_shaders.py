"""The terrain clipmap's shaders for the software adapter (16 textures a stage; they take 21): a build whose Moon
and Milky Way read the noise texture instead and whose streets read the pictures (so `set clouds.ground_streets 0`), and whose full sky shaders march the air themselves
(with the air volume's code beside the march the adapter's compiler gives up and takes the graphics process with it).
For tests of the terrain only:
    python web/tools/fold_shaders.py web/build <folder>
    node web/tools/run.js --build <folder> --textures 23 ..."""
import json, os, re, shutil, subprocess, sys

FOLD = {"moonTex": "noiseTex", "milkyWayTex": "noiseTex", "stLightTex": "giTex", "stGainTex": "giTex", "stNearTex": "noiseTex"}
SMALLER = {"sat_sky_clip.frag": "-DTD_CLIPMAP", "sat_sky_taa_clip.frag": "-DSKY_TAA,-DTD_CLIPMAP"}
src, out = sys.argv[1:3]
os.makedirs(out, exist_ok=True)
for f in ("satlightsim.js", "satlightsim.wasm", "files.json"):
    shutil.copy2(os.path.join(src, f), out)
with open(os.path.join(src, "sources.json")) as f:
    sources = json.load(f)
n = 0
for k, v in sources.items():
    if not re.fullmatch(r"shaders/sat_sky.*_clip\.frag\.spv", k):
        continue
    name = os.path.basename(k)[:-4]
    if name in SMALLER:
        tool = os.path.join(os.path.dirname(os.path.abspath(__file__)), "build_shaders.py")
        subprocess.run([sys.executable, tool, "--out", out, "--variant", f"{name}=sat_sky.frag,{SMALLER[name]},-DTD_STREAM,-DSKY_NO_PLANS"], check=True)
        v = os.path.join(out, name + ".spv")
    with open(v, encoding="utf-8") as h:
        t = h.read()
    for tex, other in FOLD.items():
        t = re.sub(r"^//!b[^\n]*\b%s_texture_0\n" % tex, "", t, flags=re.M)
        t = re.sub(r"^@binding\(\d+\) @group\(\d+\) var %s_texture_0 : [^\n]*\n" % tex, "", t, flags=re.M)
        t = re.sub(r"\b%s_texture_0\b" % tex, (other if f"var {other}_texture_0 " in t else "earthDayTex") + "_texture_0", t)
    sources[k] = os.path.abspath(os.path.join(out, name + ".spv"))
    with open(sources[k], "w", encoding="utf-8", newline="\n") as h:
        h.write(t)
    n += 1
with open(os.path.join(out, "sources.json"), "w") as f:
    json.dump(sources, f)
print(f"{n} shaders folded into {out}")
