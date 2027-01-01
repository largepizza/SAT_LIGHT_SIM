"""Writes the v5 shots that replace recordings with dropped frames (the evening of 7 December ran at 30 to 50 fps in a 60 fps file).

    python sun_shots.py <folder> [draft]      -> <folder>/sun_shots.satcmd   (run.py; 1920x1080, `draft` = 1280x720)

sunrise_shell, last_sun: 17 August 2041, when half the satellites are gone and the dust is at its
brightest (June, July and December show little of it), the camera standing over the antisolar side so that the Sun comes out from behind the Earth and lights the shell from the back. The observer turns with the Earth, so
the clock alone moves the Sun: 15 degrees an hour. The dust and the fragments are there only once the worker has got to the date (kessler wait).
"""
import math,sys
from datetime import datetime,timedelta
import years as Y
iso=lambda d:d.strftime("%Y-%m-%dT%H:%M:%SZ")
def subsolar(t):                                   # latitude and longitude under the Sun
    d=(t-datetime(2000,1,1,12)).total_seconds()/86400; g=math.radians(357.529+.98560028*d); L=math.radians(280.459+.98564736*d+1.915*math.sin(g)+.02*math.sin(2*g))
    e=math.radians(23.439); ra=math.degrees(math.atan2(math.cos(e)*math.sin(L),math.cos(L))); dec=math.degrees(math.asin(math.sin(e)*math.sin(L)))
    return dec,(ra-Y.gmst(t)+180)%360-180
def behind(t,off):                                 # the point `off` degrees east of the antisolar one: the Earth's turn brings the Sun out
    la,lo=subsolar(t); return -la,(lo+180+off+180)%360-180
BASE=open(__file__.replace("sun_shots.py","base.satcmd")).read().strip().split("\n")
def take(name,t,obs,cam,sec,rate,extra=(),look=None):
    o=[*extra,f"time set {iso(t)}","wait 5",f"observer {obs}",f"camera {cam}","wait settle","wait 60","path clear","path key 0 simadd=0",f"path key {sec} simadd={sec*rate}"]
    return o+[f"path play fps=60 video={name}"]
def shots():
    L=list(BASE)+["follow off"]
    t=datetime(2041,8,17); L+=["set clouds_v2.coverage 0.75",f"time set {iso(t)}","kessler wait days=82 maxs=900"]
    la,lo=behind(t,ANG1); L+=take("sunrise_shell",t,f"lat={la:.3f} lon={lo:.3f} alt=2600000",CAM1,11.5,RATE1)
    la,lo=behind(t,ANG2); L+=take("last_sun",t,f"lat={la:.3f} lon={lo:.3f} alt=24000000",CAM2,17.5,RATE2)
    return L
ANG1,CAM1,RATE1=43.4,"az=90 el=-44 fov=55",110
ANG2,CAM2,RATE2=10.05,"az=90 el=-82 fov=48",60
if __name__=="__main__": open(sys.argv[1]+"/sun_shots.satcmd","w").write("\n".join(["window 1280x720" if "draft" in sys.argv else "window 1920x1080"]+shots())+"\n")
