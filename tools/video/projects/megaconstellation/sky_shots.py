"""Writes the harness script for the v4 ground shots: the still rings, and collisions seen from the lake of the buildup.

    python sky_shots.py <folder>      -> sky_shots.satcmd   (live.py start --window 1280x720 --settings user_data/settings.json)

The lake at dusk, 3 June 2041, five days into the storm's aftermath. `kessler collide a b` breaks satellite a up where it is; the
satellites were picked on screen with `select at`. HITS are (frame of the clip, target, impactor); frame 60 is the first downbeat (the
second before it is the handle). Stage them in
time order: a breakup at an earlier time rolls the later ones back.
"""
import sys
from datetime import datetime,timedelta
iso=lambda d:d.strftime("%Y-%m-%dT%H:%M:%S.")+f"{d.microsecond//1000:03d}Z"
LOOK=open(__file__.replace("sky_shots.py","sky_look.satcmd")).read().strip().split("\n")
SPOT="observer lat=-45.02 lon=168.45 agl=60"
SHOTS=[dict(name="sky_hits_close",t=datetime(2041,6,3,6,20,3),rate=2,ev=2.0,cam="az=100 el=40 fov=16",sec=7.0,
            hits=[(60,286850,566200),(160,132459,455700),(260,1340722,499900)]),
       dict(name="sky_hits_wide",t=datetime(2041,6,3,6,26,0),rate=4,ev=2.8,cam="az=102 el=25 fov=46",sec=7.0,
            hits=[(60,458365,588300),(100,176970,853500),(140,132163,897700),(180,509185,234700),(220,251639,477800),(260,466798,676700),(300,379505,720900),(340,458279,765100)])]
o=list(LOOK)+["time set 2040-06-09T06:30:00Z","wait 5",SPOT,"set clouds_v2.exposure_ev 0.18","camera az=98 el=33 fov=4.5","wait settle",
              "time play","time scale 1x","path clear","path key 0","path key 9","path play fps=60 video=ring_dots","time pause","kessler wait days=6 maxs=300"]
for s in SHOTS:
    for f,a,b in s["hits"]: o+=[f"time set {iso(s['t']+timedelta(seconds=f/60*s['rate']))}","wait 3",f"kessler collide {a} {b}"]
    o+=[f"time set {iso(s['t'])}","wait 5",SPOT,"set clouds_v2.exposure_ev %g"%s["ev"],"camera "+s["cam"],"wait settle","wait 60","path clear","path key 0 simadd=0",f"path key {s['sec']} simadd={s['sec']*s['rate']}",
        f"path play fps=60 video={s['name']}"]
open(sys.argv[1]+"/sky_shots.satcmd","w").write("\n".join(o)+"\n")
