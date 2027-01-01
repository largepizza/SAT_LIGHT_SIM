"""Writes the harness scripts for the shots that hold one camera over the years (PLAN.md: N1, N2, N3, N9).

    python years.py <folder>      -> years_ground.satcmd, years_orbit.satcmd, years_after.satcmd

Ground: a village near Leh, Ladakh, looking up the valley, an hour after dusk. Every date is solved for the same sidereal
time (the same stars in the same places) with the Moon down. Orbit: on the line from the Sun through the Earth, so the
Sun is hidden and the satellites are a lit halo; dates near a new Moon, or it lights the globe.
"""
import math,sys
from datetime import datetime,timedelta
LAT,LON,CAM=34.11,77.53,"camera az=52 el=17 fov=65"
J=datetime(2000,1,1,12); days=lambda d:(d-J).total_seconds()/86400
gmst=lambda d:(280.46061837+360.98564736629*days(d))%360
def moon(d):                                   # RA, dec, deg from the Sun (low precision, ~1 deg)
    n=days(d); r=math.radians; L=218.316+13.176396*n; M=134.963+13.064993*n; F=93.272+13.229350*n; g=357.529+.98560028*n
    lam=r(L+6.289*math.sin(r(M))+1.274*math.sin(r(2*(L-280.459-.98564736*n)-M))+.658*math.sin(r(2*(L-280.459-.98564736*n)))); b=r(5.128*math.sin(r(F))); e=r(23.44)
    sun=r(280.459+.98564736*n+1.915*math.sin(r(g)))
    return math.degrees(math.atan2(math.sin(lam)*math.cos(e)-math.tan(b)*math.sin(e),math.cos(lam))),math.degrees(math.asin(math.sin(b)*math.cos(e)+math.cos(b)*math.sin(e)*math.sin(lam))),math.degrees(math.acos(math.cos(b)*math.cos(lam-sun)))
def moon_el(d):
    ra,dec,_=moon(d); H=math.radians(gmst(d)+LON-ra); a,c=math.radians(LAT),math.radians(dec)
    return math.degrees(math.asin(math.sin(a)*math.sin(c)+math.cos(a)*math.cos(c)*math.cos(H)))
REF=datetime(2026,12,1,12,55); G=gmst(REF)
def same_stars(d): return d-timedelta(seconds=((gmst(d)-G+180)%360-180)/360.98564736629*86400)
def pick(y,span,mid=(12,1)):
    c=[same_stars(datetime(y,*mid,12,55)+timedelta(days=k)) for k in span]; c=[d for d in c if moon_el(d)<-4]; return min(c,key=lambda d:abs((d-datetime(y,12,1,12,55)).total_seconds()))
head=["ui hide","set display.dynamic_resolution false","set display.render_scale 1","set display.orbit_render_scale_on false","follow off"]
def rec(d,name,sec,scale="1x"): return ["time pause",f"time set {d:%Y-%m-%dT%H:%M:%SZ}","wait 5"],["time play",f"time scale {scale}","path clear","path key 0",f"path key {sec}",f"path play fps=60 video={name}","time pause"]
def main(out):
    ground=[f"observer lat={LAT} lon={LON} agl=60",CAM,"wait 90"]
    o=head+["set clouds_v2.coverage 0"]
    settle=["wait 110"]*8                                # a big change of light: the exposure needs ~10 s
    for y in (2026,2029,2031,2032,2034,2035,2037,2040):
        d=pick(y,range(-4,5)); a,b=rec(d,f"g_{y}",5.0 if y!=2026 else 13.3); o+=a+ground+(settle if y==2026 else [])+b; print(y,d,"Moon",round(moon_el(d)))
    open(out+"/years_ground.satcmd","w").write("\n".join(o)+"\n")
    d=pick(2041,range(-14,3)); print(2041,d,"Moon",round(moon_el(d))); a,b=rec(d,"g_2041",13.3)
    k=(d-datetime(2041,5,29)).days+2
    open(out+"/years_after.satcmd","w").write("\n".join(head+["set clouds_v2.coverage 0",f"kessler wait days={k} maxs=200"]+a+["wait 30"]+ground+settle+b+["kessler state"])+"\n")
    o=head+["set clouds_v2.coverage 0.6"]
    for y in (2029,2032,2035,2040):
        d=min((datetime(y,12,1,4,30)+timedelta(days=k) for k in range(-6,7)),key=lambda d:moon(d)[2]+abs((d-datetime(y,12,1)).days)); a,b=rec(d,f"o_{y}",5.0,"10x"); print(y,d,"Moon from the Sun",round(moon(d)[2]))
        n=days(d); r=math.radians; lam=r(280.459+.98564736*n+1.915*math.sin(r(357.529+.98560028*n))); dec=math.degrees(math.asin(math.sin(r(23.44))*math.sin(lam))); ra=math.degrees(math.atan2(math.cos(r(23.44))*math.sin(lam),math.cos(lam)))
        o+=a+[f"observer lat={-dec:.3f} lon={(ra+180-gmst(d)+180)%360-180:.3f} alt=8.6e6","camera az=0 el=-90 fov=64","wait 90"]+b
    open(out+"/years_orbit.satcmd","w").write("\n".join(o)+"\n")
if __name__=="__main__": main(sys.argv[1])
