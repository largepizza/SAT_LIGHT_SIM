"""Writes one harness script that films the sim shots without water as finals: 1920x1080, 60 fps, render scale 1.

    python finals.py <folder>     -> finals_dry.satcmd      (run.py --settings user_data/settings.json --timeout 3000)

The lake shots (sky_shots.py, trail_years.py, years.py) and the mirror shots have their own scripts.
"""
import os,re,subprocess,sys
H=os.path.dirname(os.path.abspath(__file__)); out=os.path.abspath(sys.argv[1]).replace("\\","/"); py=lambda *a:subprocess.run([sys.executable,os.path.join(H,a[0]),*a[1:]],check=True,stdout=subprocess.DEVNULL)
py("valley_to_ring.py",out+"/street_to_satellite.json"); py("street_to_shell.py",out+"/ring_to_shell.json","1","960"); py("collisions.py",out)
base=open(H+"/base.satcmd").read().strip().split("\n"); lake=open(H+"/sky_look.satcmd").read().strip().split("\n")
cine=lambda t,obs,f:base+["follow off",f"time set {t}",f"observer {obs}","wait 60",f"cine load {out}/{f}.json","cine export video fps=60 shot maxs=900","cine stop"]
L=["window 1920x1080"]+lake+["time pause","time set 2040-06-09T06:30:00Z","wait 5","observer lat=-45.02 lon=168.45 agl=60","set clouds_v2.exposure_ev 0.18","camera az=98 el=33 fov=4.5","wait settle",
   "path clear","path key 0 simadd=0","path key 13 simadd=13","path play fps=60 video=ring_dots"]
L+=cine("2040-12-01T01:50:00Z","lat=46.42 lon=9.73 agl=60","street_to_satellite")+cine("2040-12-01T01:50:00Z","lat=46.42 lon=9.73 agl=60","ring_to_shell")
L+=base+["follow off","set launches.plume_cover_max 400","set clouds_v2.coverage 0.45","time set 2041-01-02T12:36:00Z","observer lat=29.0 lon=-96.5 alt=12000","camera az=94 el=19 fov=62"]+["wait 60"]*6
L+=["path clear","path key 0 simadd=0","path key 9 simadd=2160","path play fps=60 video=launches_dawn","kessler wait days=6 maxs=400"]
for n in ("n7b","n8"):
    s=open(f"{out}/{n}.satcmd").read().strip().replace("cine export video fps=60 shot","cine export video fps=60 shot maxs=900"); L+=s.split("\n")+["cine stop"]
open(out+"/finals_dry.satcmd","w").write("\n".join(L)+"\n")
