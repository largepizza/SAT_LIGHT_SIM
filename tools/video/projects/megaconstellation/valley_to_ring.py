"""Writes N6 (PLAN.md): from a snowy slope in the Engadin, along the line of sight into the lattice, to one Starmind.

    python valley_to_ring.py <out.json>      harness: cine load <out.json>; cine export video fps=60 shot

valley_pass.json holds where the app puts the satellite from that slope every 2 s (azimuth, elevation, range). The camera
is always on the line from the slope to the satellite, so the sim clock runs at 1x throughout and the lattice moves from
the first frame. A follow shot: every frame has a key with offset, look and up in the satellite's along / cross / radial
frame, which is rebuilt here from the samples. One second of handle in front, 70 frames behind.
"""
import bisect,json,os,sys
import numpy as np
J=json.load(open(os.path.join(os.path.dirname(os.path.abspath(__file__)),"valley_pass.json"))); X=np.array(J["samples"]); T0=X[0,0]; ts=X[:,0]-T0
FPS,FRAMES,HANDLE,STAND=60,1091,1.0,62.0            # STAND: metres from the satellite at the end
AZ0,EL0=57.0,15.5                                   # the opening look, down the valley
U=np.array(J["eye"]); E=np.array([-U[1],U[0],0.]); E/=np.linalg.norm(E); N=np.cross(U,E); G=U*(6371000.+X[0,4]+2.)
az,el=np.radians(X[:,1]),np.radians(X[:,2]); D=np.sin(az)[:,None]*np.cos(el)[:,None]*E+np.cos(az)[:,None]*np.cos(el)[:,None]*N+np.sin(el)[:,None]*U
m,h=ts.mean(),np.ptp(ts)/2; C=np.polynomial.polynomial.polyfit((ts-m)/h,G+X[:,3:4]*D,5); pv=np.polynomial.polynomial.polyval
sat=lambda t:pv((t-m)/h,C); vel=lambda t:pv((t-m)/h,np.polynomial.polynomial.polyder(C))/h
print("fit error m",np.round(max(np.linalg.norm(sat(t)-(G+r*d)) for t,r,d in zip(ts,X[:,3],D)),2),"; satellite radius km",[round(np.linalg.norm(sat(t))/1e3,3) for t in ts[::5]])
s3=lambda u:(lambda v:v*v*(3-2*v))(min(1.,max(0.,u))); un=lambda v:v/np.linalg.norm(v)
def turn(a,b,w): g=np.arccos(min(1.,a@b)); return a if g<1e-9 else (np.sin((1-w)*g)*a+np.sin(w*g)*b)/np.sin(g)
# ---- distance along the line for a line of length R0: away from the slope evenly in log, then what is left evenly in log
R0=np.linalg.norm(sat(7.5)-G)-STAND; T1,MID,A=6.5,420e3,25.
g=lambda t:t*t/(t+1.2)/(T1*T1/(T1+1.2)); away=lambda t:A*(np.exp(np.log(MID/A+1)*g(t))-1)
KT=[(T1,R0-MID),(8.7,60e3),(11.0,7e3),(12.8,900.),(14.2,70.),(15.4,9.),(16.4,0.)]; x=[a for a,_ in KT]; y=[np.log(b+4) for _,b in KT]
def tang(j):
    if j==0: return -(away(T1)-away(T1-1e-4))/1e-4/(R0-MID)
    if j==len(KT)-1: return 0.
    a=(y[j]-y[j-1])/(x[j]-x[j-1]); b=(y[j+1]-y[j])/(x[j+1]-x[j]); return 2*a*b/(a+b)
def left(t):
    if t<=0: return R0
    if t<=T1: return R0-away(t)
    if t>=x[-1]: return 0.
    j=min(max(bisect.bisect_right(x,t)-1,0),len(x)-2); d=x[j+1]-x[j]; u=(t-x[j])/d
    return max(0.,np.exp((2*u**3-3*u*u+1)*y[j]+(u**3-2*u*u+u)*d*tang(j)+(-2*u**3+3*u*u)*y[j+1]+(u**3-u*u)*d*tang(j+1))-4)
W=np.array([0,0,7.2921159e-5]); K=[]; look0=np.sin(np.radians(AZ0))*np.cos(np.radians(EL0))*E+np.cos(np.radians(AZ0))*np.cos(np.radians(EL0))*N+np.sin(np.radians(EL0))*U
looks=[]
for i in range(FRAMES):
    t=i/FPS-HANDLE; q=t+HANDLE; P=sat(q); u=un(P-G); full=np.linalg.norm(P-G)-STAND; pos=P-u*(STAND+left(t)*full/R0)
    f=un(turn(look0,u,s3((t-1.2)/7.0))); up=un(U-(U@f)*f); looks.append(f)
    R=un(P); v=vel(q)+np.cross(W,P); v-=(v@R)*R; T=un(v); Nh=np.cross(R,T); B=np.array([T,Nh,R])
    K.append(dict(t=round(i/FPS,6),fov=65-15*s3((t-3)/9),offset_m=list(B@(pos-P)),view_sat=list(B@f),up_sat=list(B@up),sim_j2000_s=T0+q))
json.dump({"format":"sat-light-sim-cinematic/1","name":"valley_to_ring","fps":FPS,"shots":[{"name":"valley_to_ring","ease":0.,"sim_rate":1.,"follow_sat":J["sat"],"keys":K}]},open(sys.argv[1],"w"))
r=np.degrees([np.arccos(min(1.,a@b)) for a,b in zip(looks,looks[1:])])*FPS
print(len(K),"keys; look deg/s each second",np.round([r[i:i+60].max() for i in range(0,len(r),60)],1),"biggest change between frames",round(np.abs(np.diff(r)).max(),2))
print("km left at each second",[round(float(np.linalg.norm(K[i]["offset_m"]))/1e3,3) for i in range(0,FRAMES,60)])
