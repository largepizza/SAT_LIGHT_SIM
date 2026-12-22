"""Writes the harness script for the lake shots in 1080p: the storm's aurora, collisions at dusk, the debris as one exposure.

    python lake_shots.py <folder>       -> lake.satcmd      (run.py --settings user_data/settings.json --timeout 6000)

The lake is trail_years.py's (Wakatipu, 45.02 S 168.45 E). The hits are sky_shots.py's, without its ring_dots.
"""
import os,subprocess,sys
H=os.path.dirname(os.path.abspath(__file__)); out=sys.argv[1]; dark=open(H+"/sky_look.satcmd").read().strip().split("\n"); SPOT="observer lat=-45.02 lon=168.45 agl=60"
cam=["wait 60","sensor use landscape mode=binned","sensor set track=fixed"]
L=["window 1920x1080"]+dark+["time pause","time set 2041-05-29T07:00:00Z",SPOT,*cam,"sensor point az=165 alt=24","sensor video start mode=lapse t=4 gap=6 frames=240 fps=30 size=1920x1080 out=aurora_lake","sensor off"]
subprocess.run([sys.executable,H+"/sky_shots.py",out],check=True); s=open(out+"/sky_shots.satcmd").read().strip().split("\n")
L+=dark+["time pause"]+s[s.index("kessler wait days=6 maxs=300"):]
L+=dark+["time pause","time set 2041-06-03T07:10:00Z",SPOT,*cam,"sensor point az=108 alt=28","sensor video start mode=trails t=0.2 subs=1 frames=680 fps=60 size=1920x1080 out=debris_lake"]
open(out+"/lake.satcmd","w").write("\n".join(L)+"\n")
