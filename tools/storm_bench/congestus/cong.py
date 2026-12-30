"""Test generator for the congestus storms (clouds_v2.storm_model 2): one margin from a strength field, written as a storm_bench storm.
Run in a scratch folder: python noise.py; python poof.py (B only); python cong.py A|B <out folder> [seconds] [voxel m]; then
storm_bench render <out folder> --out <pictures> --views ga. A = formula and noise (what cloud_v2_stormmap.comp does); B = a simulated
turret (poof.py) turned, mirrored and scaled as building stone, stamped where A puts its large and middle towers."""
import numpy as np, sys, json, os
from scipy import ndimage as nd
var,out=sys.argv[1],sys.argv[2]; t=float(sys.argv[3]) if len(sys.argv)>3 else 5400.; dx=float(sys.argv[4]) if len(sys.argv)>4 else 150.
NX,NY,NZ=[int(v/dx) for v in (54000,72000,15000)]
base,span=1100.,10800.
X=(np.arange(NX)+.5)*dx; Y=(np.arange(NY)+.5)*dx; Z=(np.arange(NZ)+.5)*dx
W=np.load('w.npy')
def h(*k):   # hash -> [0,1)
    v=np.uint64(1469598103934665603)
    with np.errstate(over='ignore'):
        for a in k: v=(v^np.uint64(int(a)&0xffffffff))*np.uint64(1099511628211); v^=v>>np.uint64(29)
        v=v*np.uint64(0xBF58476D1CE4E5B9); v^=v>>np.uint64(32)
    return float(v>>np.uint64(11))/2**53
ss=lambda a,b,x: (lambda q:q*q*(3-2*q))(np.clip((x-a)/(b-a),0,1))
def S(x,y):  # the strength field: a line along y, bowed, uneven along its length, steps down on the inflow side
    xc=27000+3500*np.sin(y/72000*np.pi)+1800*np.sin(y/11000.+1); u=(x-xc)
    a=np.exp(-(u/np.where(u>0,11000.,7500.))**2)
    c=sum(g*np.exp(-((x-xc-ox)**2+(y-cy)**2)/(rr*rr)) for cy,ox,g,rr in ((9000,1500,.55,8500),(30000,-1000,1.0,10500),(47000,2500,.45,7500),(63000,0,.8,9500))); return np.clip(1-np.exp(-(c*1.6+.33*a)),0,1)
M=np.full((NZ,NY,NX),-4000.,np.float32)
def smax(a,b,k):
    w=np.maximum(k-np.abs(a-b),0)/k; return np.maximum(a,b)+w*w*k*.25
def box(x0,x1,y0,y1,z0,z1):
    f=lambda a,b,n:slice(int(np.clip(a/dx,0,n)),int(np.clip(b/dx+1,0,n)))
    return f(z0,z1,NZ),f(y0,y1,NY),f(x0,x1,NX)
lean=.22
def body(cx,cy,R,top,w0,w1,k):
    ztop=base+top; r1=R*w1; ext=max(R*w0,r1)+1500
    b=box(cx-ext,cx+ext+lean*top,cy-ext,cy+ext,base-600,ztop+1500)
    if b[0].stop<=b[0].start or b[1].stop<=b[1].start or b[2].stop<=b[2].start: return
    z=Z[b[0]][:,None,None]; y=Y[b[1]][None,:,None]; x=X[b[2]][None,None,:]
    q=np.minimum(z,ztop-r1); u=np.clip((q-base)/max(top,1),0,1); r=R*(w0+(w1-w0)*u)
    d=np.sqrt((x-cx-lean*(q-base))**2+(y-cy)**2+(z-q)**2)
    M[b]=smax(M[b],(r-d).astype(np.float32),k)
def ball(cx,cy,cz,r,k):
    e=r+1200; b=box(cx-e,cx+e,cy-e,cy+e,cz-e,cz+e)
    if b[0].stop<=b[0].start or b[1].stop<=b[1].start or b[2].stop<=b[2].start: return
    d=np.sqrt((X[b[2]][None,None,:]-cx)**2+(Y[b[1]][None,:,None]-cy)**2+((Z[b[0]][:,None,None]-cz)*1.05)**2)
    M[b]=smax(M[b],(r-d).astype(np.float32),k)
if var=='B':
    P=np.load('poof.npy'); PT=np.load('poof_top.npy').astype(float)
def poof(cx,cy,top,phi,seed,wide):
    # the frame whose top suits; the height then set by the scale
    i=np.interp(np.clip(phi/.6,0,1),[0,1],[2,len(P)-1.001]); i0=int(i); f=i-i0; p=P[i0]*(1-f)+P[i0+1]*f; pt=PT[i0]*(1-f)+PT[i0+1]*f
    sz=top/pt; sx=sz*wide; a=6.2832*h(seed,91); mir=1 if h(seed,92)<.5 else -1
    e=6000*sx; b=box(cx-e,cx+e+lean*top*.4,cy-e,cy+e,base-600,base+top*1.15+800)
    if b[0].stop<=b[0].start or b[1].stop<=b[1].start or b[2].stop<=b[2].start: return
    z,y,x=np.meshgrid(Z[b[0]],Y[b[1]],X[b[2]],indexing='ij'); xx=x-cx-lean*.4*(z-base); yy=y-cy
    u=(np.cos(a)*xx+np.sin(a)*yy)/sx; v=mir*(-np.sin(a)*xx+np.cos(a)*yy)/sx; w=(z-base)/sz
    m=nd.map_coordinates(p,[w/125-.5,v/125+47.5,u/125+47.5],order=1,mode='nearest')*min(sx,sz)
    edge=5600-np.sqrt(u*u+v*v); m=np.minimum(m,edge)-1500*max(phi-.72,0)/.28
    M[b]=smax(M[b],m.astype(np.float32),350.)
stat=[]; cores=[]
def level(s,seed,R0,R1,p0,p1,per,thr,nb,kind):
    for j in range(-1,int(72000/s)+2):
        for i in range(-1,int(54000/s)+2):
            tt=t/per+h(i,j,seed,1); n=int(np.floor(tt)); ph=tt-n
            g=lambda q:h(i,j,seed,q,n)
            x=(i+.12+.76*g(2))*s; y=(j+.12+.76*g(3))*s; st=float(S(x,y)); a=ss(thr,thr+.45,st+.25*(g(4)-.5))
            if a<=.02: continue
            R=(R0+(R1-R0)*g(5)**1.3)*(.60+.40*a); pk=span*(p0+(p1-p0)*g(6))*(.38+.62*ss(.4,.95,st))
            if s<4000: pk=min(pk,1.25*R)
            elif s<9000: pk=min(pk,1.7*R)
            cores.append((x,y,R)) if s>4000 else None
            grow=1-(1-min(ph/.55,1))**2; die=ss(.75,1,ph); top=pk*(.25+.75*grow)*(1-.22*die); R*=(.55+.45*min(ph/.35,1))*(1-.55*die)
            if kind=='poof': poof(x,y,top,ph,int(g(7)*1e6),np.clip(.9*(R*2.3)/top*1.9,.75,1.5)); stat.append((top,R,s)); continue
            body(x,y,R,top,1.12,.62,700.); stat.append((top,R,s))
            for b in range(8 if s>8000 else 3 if s>4000 else 0):
                pb=per/2.2*(.7+.6*h(i,j,seed,b,31)); tb=t/pb+h(i,j,seed,b,32); m=int(np.floor(tb)); fb=tb-m; q=lambda c:h(i,j,seed,b,m,c,n,5)
                an=6.2832*(b/8.*3+.17*q(1)); dd=q(2); ds=R*(.65+1.15*dd); lf=ss(0,.45,fb)*(1-ss(.72,1,fb)); body(x+ds*np.cos(an),y+ds*np.sin(an),R*(.38+.3*q(3))*(.5+.5*lf),top*(.84-.55*dd+.14*(q(4)-.5))*(.45+.55*lf),1.15,.7,450.)
            for b in range(nb):    # turrets on the body, each on its own clock
                pb=per/4*(.7+.6*h(i,j,seed,b,11)); tb=t/pb+h(i,j,seed,b,12); m=int(np.floor(tb)); fb=tb-m; q=lambda c:h(i,j,seed,b,m,c,n)
                u=.12+.86*((b+.5*q(1)+.25)/nb); an=2.4*b+2.0*q(2); rb=R*(.30+.38*q(3))*(1.15-.35*u); life=ss(0,.35,fb)*(1-ss(.7,1,fb))
                rad=R*(1.12-.5*u); off=rad*(.55+.45*life)-.15*rb; zc=base+u*top+(.6*rb)*(fb-.3); rr=rb*(.45+.55*life)
                if u>.9: off*=.25; zc=base+top-.35*rb+.7*rb*life
                ball(x+lean*(zc-base)+off*np.cos(an),y+off*np.sin(an),zc,rr,260.)
k='poof' if var=='B' else 'A'
level(9000,1,2300,3700,.62,1.0,3000,.38,16,k)
level(4600,2,1250,2100,.18,.45,1700,.30,11,k)
level(2600,3,650,1150,.06,.18,1000,.26,7,'A')
# the mass between the towers
XX,YY=np.meshgrid(X,Y); st=S(XX,YY)
def tile(ch,per,ox=0,oz=0,scz=1.):   # noise volume read over the grid at period per
    n=W.shape[1]; zz=((Z*scz+oz)/per*n)%n; yy=(Y/per*n)%n; xx=((X+ox)/per*n)%n
    o=np.empty((NZ,NY,NX),np.float32)
    for kz,zv in enumerate(zz):
        i0=int(zv); f=zv-i0; a=W[ch,i0%n]*(1-f)+W[ch,(i0+1)%n]*f; a=np.pad(a,((0,1),(0,1)),mode='wrap')
        gy,gx=np.meshgrid(yy,xx,indexing='ij'); o[kz]=nd.map_coordinates(a,[gy,gx],order=1)
    return o
core=np.zeros_like(st)
for (cx,cy,R) in cores: core=np.maximum(core,np.exp(-((XX-cx)**2+(YY-cy)**2)/(2.1*R)**2))
hb=(.03+.05*ss(.35,.95,st)+.17*core*ss(.2,.7,st))*span*ss(.22,.6,st)
for kz in range(NZ):
    m=(hb-(Z[kz]-base))*.75; M[kz]=smax(M[kz],np.where(st>.2,m-150,-4000).astype(np.float32),600.)
# lobes: 1.1 km, 500 m, 250 m + the creases of the bigger ones left smooth
l=tile(0,4600.)*1.0; L=430*(l-.3); crown=np.clip(l+.1,0,1)
L+=230*(tile(1,4600.,900)-.3)*(.4+crown)+ (130*(tile(2,4600.,300)-.3)*(.4+crown) if dx<=160 else 0)
hz=(Z-base)[:,None,None]; L*=np.clip(.25+hz/900,.25,1)
near=np.clip(1+M/1100,0,1); M+=(L*near).astype(np.float32); del L,near
bump=70*(tile(1,3100.)[:1]-.3)+60*(l[:1]-.3); M=np.minimum(M,(hz+bump*2).astype(np.float32))
q=np.clip(M/(2.0*dx)+.2,0,1)*.0006*(.55+.45*np.clip(hz/2500,0,1)); del l
os.makedirs(out,exist_ok=True); q.transpose(0,2,1).astype(np.float16).tofile(out+'/qc_0000.f16')
json.dump(dict(name='cong'+var,source='prototype',nx=NY,ny=NX,nz=NZ,dx_m=dx,dz_m=dx,nt=1,dt_s=60,t0_s=t,ground_z_m=0,fields=['qc']),open(out+'/storm.json','w'))
tp=np.where((M>0).any(0),Z[NZ-1-np.argmax((M>0)[::-1],0)],0); np.save(out+'/top.npy',tp.astype(np.float32)); a=np.array(stat); print(var,len(a),'towers; tops p10/50/90',np.percentile(tp[tp>2500],[10,50,90,99]))
