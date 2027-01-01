"""Writes the street-to-shell move (PLAN.md: N6 into N5) as one cinematic with a key for every video frame.

    python street_to_shell.py <out.json> [seconds of hold at the satellite] [first frame]
    harness: cine load <out.json>; cine export video fps=60 shot

One follow shot, so the camera is in double precision the whole way and there is no join. Each key holds the camera's
offset from the satellite, its look and its up, all in the satellite's along / cross / radial frame. The way out drifts
back on the side the camera arrived on, so the look never comes near straight down, where a level camera spins. The sim clock stands still on the climb and eases to 1x at the satellite,
then to 30x on the way out, so that the shell still turns when the camera has come to rest.
"""
import bisect,json,math,sys
from datetime import datetime
S,FPS=551306,60
T0=(datetime(2040,12,1,1,50)-datetime(2000,1,1,12)).total_seconds()
HOLD=float(sys.argv[2]) if len(sys.argv)>2 else 1.0
dot=lambda a,b:sum(x*y for x,y in zip(a,b)); q=lambda v:math.sqrt(dot(v,v)); un=lambda v:[x/q(v) for x in v]
add=lambda a,b,k=1.:[x+k*y for x,y in zip(a,b)]
ss=lambda u:(lambda v:v*v*v*(v*(6*v-15)+10))(min(1,max(0,u)))      # no jump in speed or acceleration
s3=lambda u:(lambda v:v*v*(3-2*v))(min(1,max(0,u)))
C=[0,0,-7.37e6]; EYE=[42.,46.,-16.]; H=un([-42,-46,0]); h,up=math.hypot(42,46),16.
TOP,GR=999410.25,60.82                                              # the last eye's height, the street's
# ---- the climb (16 s): the height grows evenly in log, then the distance left shrinks evenly in log
A0,MID,T1,TC=4.0,420e3,8.0,16.0; k1=math.log(MID/A0)/T1; R=TOP-GR-MID
P=[(8.0,R),(10.6,60e3),(11.8,900.),(13.6,60.),(15.2,8.),(16.0,0.)]; X=[x for x,_ in P]; Y=[math.log(y+4) for _,y in P]
def tang(j):
    if j==0: return -k1*MID/R
    if j==len(P)-1: return 0.
    a=(Y[j]-Y[j-1])/(X[j]-X[j-1]); b=(Y[j+1]-Y[j])/(X[j+1]-X[j]); return 2*a*b/(a+b)
def left(t):                                                        # metres still to climb
    if t<=T1: return TOP-GR-A0*math.exp(k1*(T1*(s3(t/T1)*.25+.75*t/T1)))
    j=min(max(bisect.bisect_right(X,t)-1,0),len(P)-2); d=X[j+1]-X[j]; u=(t-X[j])/d
    return max(0.,math.exp((2*u**3-3*u*u+1)*Y[j]+(u**3-2*u*u+u)*d*tang(j)+(-2*u**3+3*u*u)*Y[j+1]+(u**3-u*u)*d*tang(j+1))-4)
# ---- the pull-out (16 s): distance even in log, the look moving from the satellite to the Earth's centre
TP,REST=18.0,4.0; sun=(.46645,-.8518,-.23845); E=add(C,sun,-1.95e7); L0,L1=math.log10(q(EYE)),math.log10(q(E))
d0,d1,d2=un(EYE),un((.25,.9,.2)),un(E); mix=lambda a,b,u:un([x+(y-x)*u for x,y in zip(a,b)])
W=[0.]                                                              # the pull-out's course: quick to start, a long slow stop
for i in range(2000): W.append(W[-1]+ss((i+.5)/2000/.12)*ss((1-(i+.5)/2000)/.5))
def course(u):
    x=min(1,max(0,u))*2000; i=min(int(x),1999); return (W[i]+(x-i)*(W[i+1]-W[i]))/W[-1]
def pull(u):
    L=L0+(L1-L0)*course(u); d=mix(mix(d0,d1,ss((L-L0)/3.9)),d2,ss((L-4.8)/(L1-4.8)))
    return [10**L*x for x in d],L
def turn(a,b,w):                                                     # from direction a to b, evenly in angle
    g=math.acos(min(1,dot(a,b))); return a if g<1e-9 else [(math.sin((1-w)*g)*x+math.sin(w*g)*y)/math.sin(g) for x,y in zip(a,b)]
SPIN=30.; K=[]; N=int(round((TC+HOLD+TP+REST)*FPS)); fwd=upv=None; simt=0.; ROLL=[]
for i in range(N+1):
    t=i/FPS
    if t<=TC+HOLD:
        rem=left(min(t,TC)); p=[EYE[0],EYE[1],EYE[2]-rem]; aim=math.atan2(up+rem,h); hgt=TOP-GR-rem
        w=s3(math.log10(max(hgt,1)/1.2e3)/math.log10(420e3/1.2e3)); el=math.radians(5)+(aim-math.radians(5))*w if t<=T1 else aim
        f=[math.cos(el)*H[0],math.cos(el)*H[1],math.sin(el)]; lvl=[-math.sin(el)*H[0],-math.sin(el)*H[1],math.cos(el)]
    else:
        p,L=pull((t-TC-HOLD)/TP); f=turn(un([-x for x in p]),un(add(C,p,-1)),s3((L-3.6)/(L1-3.6)))
        lvl=un(add([0,0,1.],f,-f[2]))
    if fwd: ROLL.append(math.degrees(math.acos(min(1,dot(lvl,upv))))*FPS)
    upv=lvl
    fwd=f; simt+=ss((t-(TC-1.5))/2.0)*(1+SPIN*s3((t-TC-HOLD-8)/8))/FPS
    K.append(dict(t=round(t,6),fov=65-15*ss((t-3)/9),offset_m=p,view_sat=f,up_sat=upv,sim_j2000_s=T0+simt))
FROM=int(sys.argv[3]) if len(sys.argv)>3 else 0                      # leave out the frames before this one
K=[dict(k,t=round(k["t"]-FROM/FPS,6)) for k in K[FROM:]]
json.dump({"format":"sat-light-sim-cinematic/1","name":"street_to_shell","fps":FPS,"shots":[{"name":"street_to_shell","ease":0.,"sim_rate":0.,"follow_sat":S,"keys":K}]},open(sys.argv[1],"w"))
# ---- the path's own smoothness: how far the picture turns each frame, and how much that changes
rate=[math.degrees(math.acos(min(1,dot(a["view_sat"],b["view_sat"]))))*FPS for a,b in zip(K,K[1:])]
print(len(K),"keys; closest to the Earth's centre km",min(q(add(k["offset_m"],C,-1)) for k in K)/1e3)
print("look deg/s each second",[round(max(rate[i:i+60]),1) for i in range(0,len(rate),60)])
print("biggest change of look rate between frames, deg/s",round(max(abs(a-b) for a,b in zip(rate,rate[1:])),2),"; steepest look down deg",round(max(-math.degrees(math.asin(k["view_sat"][2])) for k in K),1),"; up turns deg/s up to",round(max(map(abs,ROLL)),2))
