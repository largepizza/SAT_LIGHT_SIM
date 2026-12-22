"""Writes the harness script for the buildup as long exposures: one growing-trails video per year, from photo mode's `sensor video`.

    python trail_years.py <folder> [year ...]     -> <folder>/trail_years_<kind>.satcmd, films draft_trail_<year>_<kind>.mp4 into it

The camera of years.py (head of Lake Wakatipu, June, looking ESE), but every year at the same Sun depth (14 degrees) with the Moon down: an
exposure shows the sky's real brightness. The stars then stand within 2 degrees of 2040's. ISO, exposure and levels are given, not metered,
so the years and the two versions compare. Unmitigated = Starmind as filed; balanced = the Mitigation Lab's default (12 degree bus pitch,
15 degree array tilt). 60 one-second subs make a second of video.
"""
import sys
from datetime import datetime,timedelta
import years as Y
EL=8                                            # the aim: low enough that the lake below mirrors the satellites
DEPTH,ISO,SKY,SKYE,WHITE=-14.,400,.25,"10.13,6.61,5.62",150   # SKYE measured on 2040 at t=1, f/1.8. Given, not metered: the years compare. A fat trail is a
                                                                 # Starmind formation (1-2 km across, resolved at 14 mm), not blur.
def moment(y):                                  # the June evening nearest 2040's stars with the Sun at DEPTH and the Moon down for the shot
    c=[]
    for k in range(-20,21):
        a,b=(datetime(y,6,9,h)+timedelta(days=k) for h in (5,9))
        for _ in range(30):
            m=a+(b-a)/2; a,b=(m,b) if Y.height(m,Y.sun(m))>DEPTH else (a,m)
        if all(Y.height(t,Y.moon(t))<-3 for t in (m,m+timedelta(minutes=7))): c.append((abs((Y.gmst(m)-Y.gmst(Y.REF)+180)%360-180),m))
    return min(c)[1]
LAB={"unmitigated":0,"balanced":1}               # the Mitigation Lab's Starmind presets (its buttons also set the bus pitch and the array tilt)
def script(kind,ys,out,frames=None,size="1920x1080"):
    o=["sensor off","time pause","ui hide","follow off","set clouds_v2.coverage 0","set clouds.airglow_gain 0",
       "missions mitigation focus=starmind open=1","wait 5",f"ui click MitSmPre:{LAB[kind]}","wait 10","missions mitigation focus=starmind","ui close missions","wait 40"]
    for i,y in enumerate(ys):
        n=frames or (360 if y==2040 else 160)
        o+=[f"time set {moment(y):%Y-%m-%dT%H:%M:%SZ}",f"observer lat={Y.LAT} lon={Y.LON} agl={Y.AGL}",Y.CAM.replace("el=19",f"el={EL}"),"wait 60"]
        if i==0: o+=["wait 60","sensor use landscape mode=binned"]
        o+=[f"sensor point az=102 alt={EL}","sensor set track=fixed",
            f"sensor video start mode=trails t=1 frames={n} fps=60 size={size} iso={ISO} sky={SKY} skye={SKYE} white={WHITE} out={out}/draft_trail_{y}_{kind}"]
    return "\n".join(o)+"\n"
if __name__=="__main__":
    ys=[int(a) for a in sys.argv[2:]] or Y.YEARS
    for k in LAB: open(f"{sys.argv[1]}/trail_years_{k}.satcmd","w").write(script(k,ys,sys.argv[1]))
