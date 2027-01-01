"""Writes the harness scripts for the shots that hold one camera over the years (PLAN.md: N2 the buildup, N9 afterwards).

    python years.py <folder>      -> years_1.satcmd, years_2.satcmd (2026-2040, one clip a year), years_after.satcmd (2042)

Head of Lake Wakatipu, New Zealand, June, an hour after sunset. The densest part of the lattice stands opposite the Sun, and in June
the Milky Way's core rises there. Every date has the same sidereal time (the same stars in the same places) with the Moon down.
"""
import math,sys
from datetime import datetime,timedelta
LAT,LON,AGL,CAM=-45.02,168.45,60,"camera az=102 el=19 fov=62"
LOOK=["ui hide","set display.dynamic_resolution false","set display.render_scale 1","set display.orbit_render_scale_on false","follow off","set clouds_v2.coverage 0",
      "set clouds.airglow_gain 0","set photometry.milky_way_gain_ground 0.4","set clouds_v2.tonemap_contrast 1.7","set clouds_v2.auto_exposure 0"]
YEARS=(2026,2028,2029,2031,2032,2034,2037,2039,2040)      # the others have the Moon up or a Sun too far from 13.5 deg down
J=datetime(2000,1,1,12); days=lambda d:(d-J).total_seconds()/86400; r=math.radians
gmst=lambda d:(280.46061837+360.98564736629*days(d))%360
def sun(d):
    n=days(d); lam=r(280.459+.98564736*n+1.915*math.sin(r(357.529+.98560028*n))); e=r(23.44)
    return math.degrees(math.atan2(math.cos(e)*math.sin(lam),math.cos(lam))),math.degrees(math.asin(math.sin(e)*math.sin(lam)))
def moon(d):                                   # RA, dec (low precision, ~1 deg)
    n=days(d); L=218.316+13.176396*n; M=134.963+13.064993*n; F=93.272+13.229350*n; D=L-280.459-.98564736*n; e=r(23.44)
    lam=r(L+6.289*math.sin(r(M))+1.274*math.sin(r(2*D-M))+.658*math.sin(r(2*D))); b=r(5.128*math.sin(r(F)))
    return math.degrees(math.atan2(math.sin(lam)*math.cos(e)-math.tan(b)*math.sin(e),math.cos(lam))),math.degrees(math.asin(math.sin(b)*math.cos(e)+math.cos(b)*math.sin(e)*math.sin(lam)))
def height(d,radec):
    H=r(gmst(d)+LON-radec[0]); a,c=r(LAT),r(radec[1]); return math.degrees(math.asin(math.sin(a)*math.sin(c)+math.cos(a)*math.cos(c)*math.cos(H)))
REF=datetime(2040,6,9,6,30)
def night(y):                                  # the June night nearest the reference with its stars, the Moon down, the Sun 11.5-17 deg down
    c=[]
    for k in range(-16,17):
        d=datetime(y,6,9,6,30)+timedelta(days=k); d-=timedelta(seconds=((gmst(d)-gmst(REF)+180)%360-180)/360.98564736629*86400)
        if height(d,moon(d))<-2 and -17<height(d,sun(d))<-11.5: c.append((abs(height(d,sun(d))+14),d))
    return min(c)[1] if c else None
# The night sky brightens steeply as the Sun sinks past 13 deg, so each year has its own exposure, trimmed to one brightness.
EV={2026:.26,2028:.48,2029:-.07,2031:.24,2032:.01,2034:.33,2037:-.03,2039:.15,2040:.18,2042:.18}
def take(y,d,name,sec,settle):
    return [f"set clouds_v2.exposure_ev {EV.get(y,1.5)}","time pause",f"time set {d:%Y-%m-%dT%H:%M:%SZ}","wait 5",f"observer lat={LAT} lon={LON} agl={AGL}",CAM]+["wait 60"]*settle+["time play","time scale 1x","path clear","path key 0",f"path key {sec}",f"path play fps=60 video={name}","time pause"]
if __name__=="__main__":
    out=sys.argv[1]; Y={y:night(y) for y in YEARS}
    for y,d in Y.items(): print(y,d and f"{d:%m-%d %H:%M}",d and (round(height(d,sun(d)),1),round(height(d,moon(d)))))
    ys=[y for y in Y if Y[y]]
    for i,part in enumerate((ys[:len(ys)//2],ys[len(ys)//2:])):
        L=list(LOOK)
        for j,y in enumerate(part): L+=take(y,Y[y],f"b_{y}",6.0 if y==2040 else 3.5,10 if j==0 else 3)
        open(f"{out}/years_{i+1}.satcmd","w").write("\n".join(L)+"\n")
    d=night(2042); print("after",d); k=(d-datetime(2041,5,29)).days+2
    open(out+"/years_after.satcmd","w").write("\n".join(LOOK+[f"kessler wait days={k} maxs=200"]+take(2042,d,"b_2042",13.3,12)+["kessler state"])+"\n")
