"""Writes the harness scripts for the shots made in the sim (PLAN.md: N2, N4, N5, N6).

    python sim_shots.py <folder>      # -> n2.satcmd, n4.satcmd, n5.satcmd, n6.satcmd
    python tools/harness/live.py start --window 1280x720 --settings user_data/settings.json
    python tools/harness/live.py send -f <folder>/n6.satcmd      (one app for all of them; stop it at the end)

N6 ends in the pose N5 starts from, so the two join into one move. Riding a satellite pins the lens at 50 degrees, so
N6 eases from 65 to 50. The free camera's eye is 2 m above the altitude it is given and the riding one's is not: EYE
takes that off.

N5 and N6 are superseded by street_to_shell.py (one move, no join); kept here as the hand-keyed way to make them.
"""
from datetime import datetime, timedelta
import sys,math
EYE=2.0
out=sys.argv[1]
ss=lambda u:(lambda v:v*v*(3-2*v))(min(1,max(0,u)))
LAT,LON,AZ,TOP,GR=33.8614501953125,-117.93611145019531,143.816467,999410.25-EYE,60.82
h,up=math.hypot(42,46),-16.0      # from the final eye to the satellite, m
# ---- N6: straight up under the satellite. AGL grows evenly in log, then the distance left shrinks evenly in log
o=["ui hide","set display.dynamic_resolution false","set clouds_v2.coverage 0.6","follow off","time set 2040-12-01T01:50:00Z","time pause",f"observer lat={LAT} lon={LON} agl=3",f"camera az={AZ} el=5 fov=65","wait settle","path clear"]
A0,MID,T1,T2=3.0,420e3,8.0,15.2
k1=math.log(MID/A0)/T1; R=TOP-GR-MID; k2=math.log(R/25)/(T2-T1); end=R*math.exp(-k2*(T2-T1))
import bisect
# distance left against time after T1: slow while rings open, quick through the empty stretch, slow to the satellite
P=[(8.0,R),(10.6,60e3),(11.8,900.),(13.6,60.),(15.2,8.),(16.0,0.)]
X=[x for x,_ in P]; Y=[math.log(y+4) for _,y in P]
def tang(j):
    if j==0: return -k1*MID/R
    if j==len(P)-1: return 0.
    s0=(Y[j]-Y[j-1])/(X[j]-X[j-1]); s1=(Y[j+1]-Y[j])/(X[j+1]-X[j]); return 2*s0*s1/(s0+s1)
def rem_at(t):
    j=min(max(bisect.bisect_right(X,t)-1,0),len(P)-2); hh=X[j+1]-X[j]; u=(t-X[j])/hh
    return max(0.,math.exp((2*u**3-3*u*u+1)*Y[j]+(u**3-2*u*u+u)*hh*tang(j)+(-2*u**3+3*u*u)*Y[j+1]+(u**3-u*u)*hh*tang(j+1))-4)
for i in range(161):
    t=i*.1
    if t<=T1: agl=A0*math.exp(k1*(T1*(ss(t/T1)*.25+.75*t/T1))); rem=TOP-GR-agl
    else: rem=rem_at(t)
    alt=TOP-rem; aim=math.degrees(math.atan2(up+rem,h)); w=ss(math.log10(max(alt-GR,1)/8e3)/math.log10(300e3/8e3))
    o.append(f"path key {t:.2f} alt={alt:.3f} az={AZ} el={5+(min(aim,88.9)-5)*w if t<=T1 else min(aim,88.9):.4f} fov={65-15*ss((t-3)/9):.3f}")
o+=["path play fps=60 video=n6"]
open(out+"/n6.satcmd","w").write("\n".join(o)+"\n")
# ---- N5: from that same pose out to the shell around a dark Earth, the Sun behind it
S=551306; T=16.; n=61; C=(0,0,-7.37e6); s=(.46645,-.8518,-.23845)
q=lambda v:math.sqrt(sum(x*x for x in v)); un=lambda v:[x/q(v) for x in v]
E=[c-1.5e7*x for c,x in zip(C,s)]; d0,d1,d2=un((-42,-46,16)),un((-.45,-.15,.88)),un(E); L0,L1=math.log10(q((42,46,16))),math.log10(q(E))
mix=lambda a,b,u:un([x+(y-x)*u for x,y in zip(a,b)])
o=["follow off","time set 2040-12-01T01:50:00Z","time pause",f"observer lat=34.0522 lon=-118.2550 agl=4","camera fov=60","cine new n5",f"select sat {S}",f"follow sat={S}","camera fov=60",f"cine shot follow {S}","cine shot simnow","cine shot simrate 1","cine shot ease 0"]
lo=1e9
for i in range(n):
    u=i/(n-1); L=L0+(L1-L0)*(.35*u+.65*ss(u)); d=mix(d0,d1,ss((L-3.6)/2.2)) if L<5.8 else mix(d1,d2,ss((L-5.8)/(L1-5.8))); p=[10**L*x for x in d]
    lo=min(lo,q([a-b for a,b in zip(p,C)])); z=-7.37e6*ss((L-5.4)/1.5)
    o+=[f"follow offset={p[0]:.2f},{p[1]:.2f},{p[2]:.2f}","follow aim=sat" if z==0 else f"follow aimat=0,0,{z:.0f}",f"cine key t={u*T:.3f}"]
print("closest to the Earth's centre, km",lo/1e3)
o+=["cine export video fps=60 shot"]
open(out+"/n5.satcmd","w").write("\n".join(o)+"\n")
open(out+"/n4.satcmd","w").write("""ui hide
set display.dynamic_resolution false
set clouds_v2.coverage 0.6
follow off
time pause
time set 2040-12-01T01:10:00Z
observer lat=36.98 lon=-110.10 agl=30
camera az=76 el=22 fov=70
wait settle
time play
time scale 1x
path clear
path key 0 az=76 el=22 fov=70
path key 1.5 az=76 el=23 fov=66
path key 8.5 az=80 el=47 fov=13
path key 11 az=80 el=48 fov=11.5
path play fps=60 video=n4
time pause
""")
# ---- N2: one night a year with the Moon down; a day later = 236.6 s earlier, so the same stars stand in the frame
o=["ui hide","set display.dynamic_resolution false","set clouds_v2.coverage 0"]
for y,k in {2026:0,2029:0,2031:1,2032:0,2034:0,2035:-2,2037:0,2040:0}.items():
    d=datetime(y,12,1,1,10)+timedelta(days=k,seconds=-236.6*k)
    o+=["time pause",f"time set {d:%Y-%m-%dT%H:%M:%SZ}","observer lat=36.98 lon=-110.10 agl=30","camera az=72 el=20 fov=65","wait settle","time play","time scale 1x","path clear","path key 0","path key 3.4",f"path play fps=60 video=n2_{y}"]
open(out+"/n2.satcmd","w").write("\n".join(o)+"\ntime pause\n")
