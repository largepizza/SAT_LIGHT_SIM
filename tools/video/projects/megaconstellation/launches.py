"""Writes launches.satcmd: the opening (PLAN.md: N1) and the two mass-launch time-lapses (N11, N12).  python launches.py <folder>"""
import os,sys
HERE=os.path.dirname(os.path.abspath(__file__)); base=open(HERE+"/base.satcmd").read()
def take(name,t,obs,cam,sec,scale,extra=()):
    return [*extra,f"time set {t}",f"observer {obs}",f"camera {cam}",*extra,*["wait 60"]*6,"time play",f"time scale {scale}","path clear","path key 0",f"path key {sec}",f"path play fps=60 video={name}","time pause"]
L=[base,"follow off","set launches.plume_cover_max 400"]
# the app's intro: its place and evening, turned south to the Starship that climbs out of the sunset
L+=take("i_open","2040-11-09T23:26:45Z","lat=33.563546975 lon=-91.289080902 alt=350","az=176 el=14 fov=52",12.5,"10x",("set clouds.airglow_gain 0","drift phase=2.356"))
# 20 February 2041: 16 Starships from Louisiana and the Gulf in 38 minutes, all at dawn
L+=["set clouds.airglow_gain 0.24887","set clouds_v2.coverage 0.45"]
L+=take("l_west","2041-02-20T12:07:20Z","lat=29.0 lon=-96.5 alt=12000","az=94 el=13 fov=62",17.5,"1m")
L+=take("l_north","2041-02-20T12:10:40Z","lat=31.6 lon=-92.6 alt=8000","az=172 el=16 fov=62",13.5,"1m")
open(sys.argv[1]+"/launches.satcmd","w").write("\n".join(L)+"\n")
