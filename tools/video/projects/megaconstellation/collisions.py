"""Stages and films the two collision shots (PLAN.md: N7 the hit, N8 the chain), five days after the Sun's Fury.

    python collisions.py <folder>   -> n7.json, n7.satcmd, n8.json, n8.satcmd     (kessler wait days=5 first)

`kessler collide a b` breaks satellite a up where it is; b comes in on its real relative velocity. The camera rides
satellite 551306, which survives, so nothing hands over at the impact. Its ring is 10 satellites (551306-551315) on a
1.5 km circle. Offsets are along / cross (left) / radial metres. The two shots are whole orbits before 2041-06-03T06:00, for the same light.
"""
import json,math,sys
from datetime import datetime,timedelta
FPS,ANCHOR,PRE=60,551306,60                                   # PRE: the 1 s handle resolve.py cuts off
ORBIT=2*math.pi*math.sqrt(7.37e6**3/3.986004e14); REF=datetime(2041,6,3,6); at=lambda k:REF-timedelta(seconds=k*ORBIT)
j2k=lambda d:(d-datetime(2000,1,1,12)).total_seconds(); iso=lambda d:d.strftime("%Y-%m-%dT%H:%M:%S.")+f"{d.microsecond//1000:03d}Z"
dot=lambda a,b:sum(x*y for x,y in zip(a,b)); un=lambda v:[x/math.sqrt(dot(v,v)) for x in v]
ss=lambda u:(lambda v:v*v*v*(v*(6*v-15)+10))(min(1,max(0,u)))
def key(i,p,f,fov,t):
    f=un(f); u=un([-f[2]*f[0],-f[2]*f[1],1-f[2]*f[2]]); return dict(t=round(i/FPS,6),fov=fov,offset_m=p,view_sat=f,up_sat=u,sim_j2000_s=t)
def write(out,name,K,hits,t0):
    json.dump({"format":"sat-light-sim-cinematic/1","name":name,"fps":FPS,"shots":[{"name":name,"ease":0.,"sim_rate":0.,"follow_sat":ANCHOR,"keys":K}]},open(f"{out}/{name}.json","w"))
    L=open(__file__.replace("collisions.py","base.satcmd")).read().split("\n")[:-1]+["set clouds_v2.coverage 0.6"]
    for t,a,b in sorted(hits): L+=[f"time set {iso(t)}","wait 3",f"kessler collide {a} {b}"]
    p,f=K[0]["offset_m"],K[0]["view_sat"]; aim=[x+100*y for x,y in zip(p,f)]
    L+=[f"time set {iso(t0)}","wait 5",f"follow sat={ANCHOR} offset={','.join(f'{x:.1f}' for x in p)} aimat={','.join(f'{x:.1f}' for x in aim)}",f"camera fov={K[0]['fov']}"]+["wait 60"]*6+["kessler state",f"cine load {out}/{name}.json","cine export video fps=60 shot"]
    open(f"{out}/{name}.satcmd","w").write("\n".join(L)+"\n")
def n7(out,name="n7",k=2,target=551307,T=(323.,-753.,-435.),b=610400,look=(623,-453,-535),crawl=1.,dist=190.,n=500,hit=PRE+80):
    te=at(k); d0=un(look); K=[]
    def rate(i):                                              # the sim clock's speed at frame i
        k=i-hit; lg=math.log(crawl); return math.exp(lg*(ss((k+75)/35) if k<0 else 1-ss((k-45)/170)))
    c=[0.]
    for i in range(n): c.append(c[-1]+(rate(i)+rate(i+1))/2/FPS)
    for i in range(n+1):                                      # a slow arc round the target, 10 degrees in all
        a=math.radians(-5+10*i/n); d=[d0[0]*math.cos(a)-d0[1]*math.sin(a),d0[0]*math.sin(a)+d0[1]*math.cos(a),d0[2]]
        K.append(key(i,[x-dist*y for x,y in zip(T,d)],d,50.,j2k(te)+c[i]-c[hit]))
    write(out,name,K,[(te,target,b)],te+timedelta(seconds=c[0]-c[hit])); print(name,"starts",round(c[hit],3),"s before the hit, ends",round(c[-1]-c[hit],2),"s after")
CHAIN=[(0,551310,566200),(40,509645,455700),(80,551311,499900),(80,551313,698800),(120,422854,588300),(120,472048,853500),(160,551309,897700),(160,397512,234700),(160,509641,477800),(160,523340,676700),(190,551317,720900),(200,551308,831400),(220,384947,566210),(230,366801,455710),(240,551315,765100),(250,560843,499910),(265,482949,853510),(280,551314,588310),(290,397517,698810),(305,570651,234710)]     # frame after the start, target, impactor
def n8(out,rate=.5,n=420,p=(-3000.,-300.,1500.),look=(1600.,440.,400.),fov=55.):
    t0=at(4); f=[x-y for x,y in zip(look,p)]
    K=[key(i,list(p),f,fov,j2k(t0)+rate*i/FPS) for i in range(n+1)]
    write(out,"n8",K,[(t0+timedelta(seconds=rate*(PRE+k)/FPS),a,b) for k,a,b in CHAIN],t0)
if __name__=="__main__": n7(sys.argv[1]); n7(sys.argv[1],"n7b",6,551312,(2675.,861.,496.),765100,(.93,.12,-.35),dist=210.,n=320,hit=PRE+20); n8(sys.argv[1])
