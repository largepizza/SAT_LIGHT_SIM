"""Writes the harness script for the photo mode shots that need no water (the `photo_mode` timeline, and beams_exposure in the main cut).

    python photo_shots.py <folder>      -> photo_dry.satcmd      (run.py --settings user_data/settings.json --timeout 5000)

`sensor video` (docs/subsystems/photo-mode.md, "Video"): trails = subs stacked into one growing exposure, lapse = an exposure a frame.
"""
import os,sys
H=os.path.dirname(os.path.abspath(__file__)); base=open(H+"/base.satcmd").read().strip().split("\n"); dark=open(H+"/sky_look.satcmd").read().strip().split("\n")
film=lambda name,mode,n,extra,fps=60:f"sensor video start mode={mode} {extra} frames={n} fps={fps} size=1920x1080 out={name}"
L=["window 1920x1080"]
# the Gobi site from 17 km away, the air lit by its mirrors: in motion (60x), then as one exposure of four minutes
L+=base+["follow off","time set 2040-12-10T00:00:00Z","wait 30","observer lat=42.8 lon=93.45 agl=30","time sun -13 setting","wait 40","beams go rank=1 dist_km=17 bearing=195 alt=5600 look=site","camera el=-4 fov=60","wait 60","state",
         "path clear","path key 0 simadd=0","path key 11 simadd=660","path play fps=60 video=hami_out"]
L+=dark+["time pause","set clouds_v2.coverage 0.3","observer lat=42.6523 lon=93.3962 alt=5600","time set 2040-12-10T11:16:00Z","wait 60","sensor use landscape mode=binned","sensor set track=fixed","sensor point az=15 alt=14",film("beams_exposure","trails",420,"t=0.6 subs=1")]
# the Orion Nebula through a 135 mm lens: 40 minutes of exposures, nothing removed
L+=dark+["time pause","observer lat=-45.02 lon=168.45 agl=60","time set 2040-12-10T10:30:00Z","wait 60","sensor use widefield mode=binned","sensor set track=equatorial","sensor target goto M42",film("orion","trails",420,"t=4 subs=2")]
# a survey telescope's half-minute visits, six a second
L+=["time set 2040-12-10T11:00:00Z","wait 60","sensor use rubin mode=binned","sensor set track=equatorial","sensor point ra=100 dec=-30",film("rubin","lapse",48,"t=30",6)]
open(sys.argv[1]+"/photo_dry.satcmd","w").write("\n".join(L)+"\n")
