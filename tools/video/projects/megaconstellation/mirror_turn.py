"""Writes the shot of one mirror turning to its next site (PLAN.md): the camera rides beside it, the clock runs fast.

    python mirror_turn.py <out.json> <along,cross,radial> [start ISO] [seconds] [rate] [fov] [aim along,cross,radial]
    harness: cine load <out.json>; cine export video fps=60 shot

The satellite is mirror_to_site.py's. A mirror holds a site for 60 s, then turns at 0.25 degrees a second.
"""
import json,math,os,sys
from datetime import datetime
J=json.load(open(os.path.join(os.path.dirname(os.path.abspath(__file__)),"mirror_pass.json"))); a=sys.argv[1:]+[None]*7
P=[float(x) for x in a[1].split(",")]; T=datetime.fromisoformat((a[2] or "2040-12-10T11:37:20").rstrip("Z")); sec,rate,fov=float(a[3] or 12),float(a[4] or 20),float(a[5] or 50); aim=[float(x) for x in (a[6] or "0,0,0").split(",")]
un=lambda v:[x/math.sqrt(sum(y*y for y in v)) for x in v]; f=un([y-x for x,y in zip(P,aim)]); up=un([-f[2]*f[0],-f[2]*f[1],1-f[2]*f[2]]); t0=(T-datetime(2000,1,1,12)).total_seconds()
K=[dict(t=round(i/60,6),fov=fov,offset_m=P,view_sat=f,up_sat=up,sim_j2000_s=t0+rate*i/60) for i in range(int(sec*60)+1)]
n=os.path.splitext(os.path.basename(a[0]))[0]
json.dump({"format":"sat-light-sim-cinematic/1","name":n,"fps":60,"shots":[{"name":n,"ease":0.,"sim_rate":0.,"follow_sat":J["sat"],"keys":K}]},open(a[0],"w")); print(n,len(K),"keys")
