"""Writes the Reflect act's first shot (PLAN.md): beside one mirror over the terminator, then down its own beam to the ground it lights.

    python mirror_to_site.py <out.json>      harness: cine load <out.json>; cine export video fps=60 shot

mirror_pass.json holds where the app puts the mirror from the site every 2 s (as valley_pass.json). valley_to_ring.py run the other way:
the camera leaves the mirror along the line to the site, evenly in log distance, then what is left goes evenly in log height. The
clock runs at 1x throughout. Offsets are in the mirror's along / cross / radial frame, rebuilt here from the samples.
"""
import bisect,json,os,sys
import numpy as np
J=json.load(open(os.path.join(os.path.dirname(os.path.abspath(__file__)),"mirror_pass.json"))); X=np.array(J["samples"]); T0=X[0,0]; ts=X[:,0]-T0
FPS,FRAMES=60,1420
START=np.array([float(v) for v in os.environ.get("START","-48,-78,14").split(",")])    # along / cross / radial metres: from here the lit face shows
LAND_AGL,END_AZ,END_EL=float(os.environ.get("AGL",70)),float(os.environ.get("AZ",-30)),float(os.environ.get("EL",19))
G0,G1=2.2,22.2                                      # the move leaves the mirror and reaches the ground (s; frame 60 is the cut)
U=np.array(J["eye"]); E=np.array([-U[1],U[0],0.]); E/=np.linalg.norm(E); N=np.cross(U,E); O=U*(6371000.+X[0,4]); G=O.copy()
az,el=np.radians(X[:,1]),np.radians(X[:,2]); D=np.sin(az)[:,None]*np.cos(el)[:,None]*E+np.cos(az)[:,None]*np.cos(el)[:,None]*N+np.sin(el)[:,None]*U
m,h=ts.mean(),np.ptp(ts)/2; C=np.polynomial.polynomial.polyfit((ts-m)/h,O+X[:,3:4]*D,5); pv=np.polynomial.polynomial.polyval
sat=lambda t:pv((t-m)/h,C); vel=lambda t:pv((t-m)/h,np.polynomial.polynomial.polyder(C))/h
print("fit error m",np.round(max(np.linalg.norm(sat(t)-(O+r*d)) for t,r,d in zip(ts,X[:,3],D)),2),"; mirror radius km",[round(np.linalg.norm(sat(t))/1e3,3) for t in ts[::4]])
s3=lambda u:(lambda v:v*v*(3-2*v))(min(1.,max(0.,u))); s5=lambda u:(lambda v:v*v*v*(v*(6*v-15)+10))(min(1.,max(0.,u))); un=lambda v:v/np.linalg.norm(v)
def turn(a,b,w): g=np.arccos(min(1.,a@b)); return a if g<1e-9 else (np.sin((1-w)*g)*a+np.sin(w*g)*b)/np.sin(g)
# distance travelled along a line of length R0: even in log from the mirror (scale A), then even in log of the height left (scale B)
R0=np.linalg.norm(sat(12.)-G); MID,A,B=330e3,60.,700.; QUICK=float(os.environ.get("QUICK",2.5))
LA,LB=np.log(MID/A+1),np.log((R0-MID)/B+1)
# the course through that measure: slow at both ends, and twice as fast where nothing in the picture changes (1 to 200 km below the mirror)
FAST=(np.log(900/A+1),LA-.45); g=lambda z:1+QUICK*s3((z-FAST[0]+1.2)/2.4)*s3((FAST[1]+1.2-z)/2.4); _t=np.linspace(0,1,4001); _e=np.array([s3(q/.22)*s3((1-q)/.4) for q in _t])
def run(k):
    z,o=0.,[]
    for e in _e: o.append(z); z+=k*e*g(z)/4000
    return o
lo,hi=1.,200.
for _ in range(40): mid=(lo+hi)/2; lo,hi=(mid,hi) if run(mid)[-1]<LA+LB else (lo,mid)
_z=run(hi)
def course(t): return float(np.interp((t-G0)/(G1-G0),_t,_z))/(LA+LB)
def gone(t):
    z=course(t)*(LA+LB)
    a=lambda q:A*(np.exp(q)-1); b=lambda q:R0-B*(np.exp(LB+LA-q)-1)
    w=s5((z-(LA-.9))/1.8)                            # the two halves meet over 1.8 e-folds
    return (1-w)*a(min(z,LA+1))+w*b(max(z,LA-1))
W=np.array([0,0,7.2921159e-5]); K=[]; looks=[]; P=sat(0.); u0=un(P-G)
a1=np.radians(END_AZ); e1=np.radians(END_EL); land=np.sin(a1)*np.cos(e1)*E+np.cos(a1)*np.cos(e1)*N+np.sin(e1)*U
for i in range(FRAMES):
    t=i/FPS; P=sat(t); u=un(P-G); d=gone(t); Rn=un(P); drift=1-.16*s3(t/G0*.9)
    R=un(P); v=vel(t)+np.cross(W,P); v-=(v@R)*R; T=un(v); Nh=np.cross(R,T); M=np.array([T,Nh,R])
    pos=P+(START@M)*drift/(1+(d/260.)**2)-u*d*(np.linalg.norm(P-G)/R0)
    f0=un(P-pos-u*(1.3*d)-Rn*4.)                      # the mirror, sliding out of the frame as the camera passes it
    f=turn(f0,-u,s3((np.log10(d+1)-1.2)/2.6)); f=un(turn(f,land,s5((t-14.6)/7.4)))
    up=un(U*s3((t-9)/8)+Rn*(1-s3((t-9)/8))); up=un(up-(up@f)*f); looks.append(f)
    K.append(dict(t=round(t,6),fov=52+18*s3((t-13)/7),offset_m=list(M@(pos-P)),view_sat=list(M@f),up_sat=list(M@up),sim_j2000_s=T0+t))
    if i==0: print("start offset along/cross/radial",np.round(M@(pos-P)))
    if i%60==0: print(f"{t:4.0f} s  from the mirror {np.linalg.norm(pos-P):10.0f} m  above the ground {np.linalg.norm(pos)-np.linalg.norm(G):9.0f} m  look down {-np.degrees(np.arcsin(f@un(pos))):5.1f}")
json.dump({"format":"sat-light-sim-cinematic/1","name":"mirror_to_site","fps":FPS,"shots":[{"name":"mirror_to_site","ease":0.,"sim_rate":1.,"follow_sat":J["sat"],"keys":K}]},open(sys.argv[1],"w"))
r=np.degrees([np.arccos(min(1.,a@b)) for a,b in zip(looks,looks[1:])])*FPS
print(len(K),"keys; look deg/s each second",np.round([r[i:i+60].max() for i in range(0,len(r),60)],1),"biggest change between frames",round(np.abs(np.diff(r)).max(),2))
