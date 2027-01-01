"""The storm map's towers as cloud_v2_stormmap.comp makes them (same lattice, hash, clocks), over a 300 km line:
tops, repeats, jumps in time. Keep it in step with the shader. python lattice.py x [latitude]"""
import numpy as np, sys
R=6371000.; U=np.uint32
def pcg4(v):
    v=[a.astype(U) for a in v]
    with np.errstate(over='ignore'):
        v=[a*U(1664525)+U(1013904223) for a in v]; x,y,z,w=v
        for r in range(2):
            x=x+y*w; y=y+z*x; z=z+x*y; w=w+y*z
            if r==0: x,y,z,w=[a^(a>>U(16)) for a in (x,y,z,w)]
    return np.stack([x,y,z,w],-1)
def rnd(x,y,z,w):
    x=np.asarray(x); s=np.broadcast_shapes(np.shape(x),np.shape(y),np.shape(z),np.shape(w))
    f=lambda a:np.broadcast_to(np.asarray(a).astype(np.int64)&0xffffffff,s)
    return (pcg4([f(x),f(y),f(z),f(w)])>>U(8)).astype(np.float64)/16777216.
ss=lambda a,b,x:(lambda q:q*q*(3-2*q))(np.clip((x-a)/(b-a),0,1))
lat0,lon0=np.radians(float(sys.argv[2]) if len(sys.argv)>2 else 20.),np.radians(-79.)
C=np.array([np.cos(lat0)*np.cos(lon0),np.cos(lat0)*np.sin(lon0),np.sin(lat0)]); ex=np.array([-C[1],C[0],0]);ex/=np.linalg.norm(ex);ey=np.cross(C,ex)
rg=np.random.default_rng(3)
# a line of storm cells along y: a tower each ~14 km, uneven
TY=np.arange(-160e3,160e3,14e3)+rg.normal(0,3e3,23); TX=8e3*np.sin(TY/90e3)+rg.normal(0,2.5e3,23); TS=rg.uniform(.35,1,23); TZ=rg.uniform(0,1,23)
def S(x,y,P):
    s=0
    for a,b,c,d in zip(TX,TY,TS,TZ):
        r=6000*(1+.9*d)+1500; s=s+ss(.02,.7,c)*np.exp(-((x-a)**2+(y-b)**2)/r**2)
    q=P*(R*6.2831853/1000); k=lambda *v:q@np.array(v)
    n=np.sin(k(.043,.061,-.052)+1.3*np.sin(k(-.027,.019,.031)))+np.sin(k(-.071,.038,.066)+1.1*np.sin(k(.022,.035,-.017))+2)+.7*np.sin(k(.093,-.082,.041)+4)
    return 1-np.exp(-1.5*s*np.clip(1+.33*n,.2,2))
def clock(day,sec,K,h):
    k=np.floor(K+.5); x=sec*(k/86400)+h; f=np.floor(x); return x-f,k,(day*k+f).astype(np.int64)
def prims(day,sec,hx=30e3,hy=155e3,span=13500.):
    out=[]; towers=[]
    for cls,s,Rr,p,K,thr,nT,nS in ((0,7600.,(2300,3700),(.62,1.),28.8,.38,16,8),(1,4600.,(1250,2100),(.18,.45),50.8,.30,11,3),(2,2600.,(650,1150),(.06,.18),86.4,.26,7,0)):
        gx,gy,gz=np.meshgrid(np.arange(-hx-9e3,hx+9e3,s/2),np.arange(-hy-9e3,hy+9e3,s/2),np.arange(-2*s,2*s,s/2),indexing='ij')
        rr=R-np.hypot(gx,gy)**2/2/R+gz
        P=(C*(rr)[...,None]+ex*gx[...,None]+ey*gy[...,None]).reshape(-1,3); ic=np.unique(np.floor(P/s).astype(np.int64),axis=0)
        X,Y,Z=ic.T; h0=rnd(X,Y,Z,cls); ph,k,n=clock(day,sec,K*(.8+.45*h0[:,0]),h0[:,1]); sd=cls+16*(n+1)
        h1=rnd(X,Y,Z,sd); P=(ic+h1[:,:3])*s; rad=np.linalg.norm(P,axis=1); wd=P/rad[:,None]; dP=(wd-C)*R; x=dP@ex; y=dP@ey
        st=S(x,y,wd); h2=rnd(X,Y,Z,sd+0x10000000); a=ss(thr,thr+.45,st+.25*(h2[:,0]-.5))
        m=(abs(rad-R)<=.5*s)&(a>.02)&(abs(x)<hx)&(abs(y)<hy)
        X,Y,Z,ph,k,sd,x,y,st,h2,a=[v[m] for v in (X,Y,Z,ph,k,sd,x,y,st,h2,a)]
        r=(Rr[0]+(Rr[1]-Rr[0])*h2[:,1]**1.3)*(.6+.4*a); pk=span*(p[0]+(p[1]-p[0])*h2[:,2])*(.38+.62*ss(.4,.95,st))
        if cls: pk=np.minimum(pk,(1.7 if cls==1 else 1.25)*r)
        g=1-np.minimum(ph/.55,1);g=1-g*g; die=ss(.75,1,ph); top=pk*(.25+.75*g)*(1-.22*die); r=r*(.55+.45*np.minimum(ph/.35,1))*(1-.55*die)
        e=ss(0,.08,ph)*(1-ss(.92,1,ph)); r=r*(.25+.75*e); top=top*(.2+.8*e)
        out.append(np.stack([x,y,top,r*.62],1))
        if cls==0: towers.append(np.stack([x,y,top,r],1))
        for b in range(nS):
            q0=rnd(X,Y,Z,sd+0x20000000+b*0x1000000); cb,_,mm=clock(day,sec,k*(1.6+1.3*q0[:,0]),q0[:,1]); q=rnd(X+mm*7919,Y+mm*7919,Z+mm*7919,sd+0x40000000+b*0x1000000)
            lf=ss(0,.45,cb)*(1-ss(.65,1,cb)); an=6.2831853*(b*.375+.17*q[:,0]); ds=r*(.65+1.15*q[:,1]); tb=top*(.84-.55*q[:,1]+.14*(q[:,3]-.5))*lf; rb=r*(.38+.3*q[:,2])*(.2+.8*lf)
            out.append(np.stack([x+ds*np.cos(an),y+ds*np.sin(an),tb,rb],1))
        for b in range(nT):
            q0=rnd(X,Y,Z,sd+0x50000000+b*0x1000000); cb,_,mm=clock(day,sec,k*(3.1+2.6*q0[:,0]),q0[:,1]); q=rnd(X+mm*7919,Y+mm*7919,Z+mm*7919,sd+0x80000000+b*0x1000000)
            u=.12+.86*((b+.25+.5*q[:,0])/nT); rb=r*(.3+.38*q[:,2])*(1.15-.35*u); lf=ss(0,.35,cb)*(1-ss(.7,1,cb)); an=2.4*b+2*q[:,1]
            of=r*(1.12-.5*u)*(.55+.45*lf)-.15*rb; zc=u*top+.6*rb*(cb-.3)*lf; hi=u>.9; of=np.where(hi,of*.25,of); zc=np.where(hi,top-.35*rb+.7*rb*lf,zc); rr=rb*(.4+.6*lf)*(.3+.7*e)
            out.append(np.stack([x+of*np.cos(an),y+of*np.sin(an),zc+rr,rr],1))
    return np.concatenate(out),np.concatenate(towers)
def topmap(P,d=300.,hx=30e3,hy=150e3):
    nx,ny=int(2*hx/d),int(2*hy/d); T=np.zeros((ny,nx))
    for x,y,t,r in P:
        i0,i1=int((x-r+hx)/d),int((x+r+hx)/d)+1; j0,j1=int((y-r+hy)/d),int((y+r+hy)/d)+1
        i0,j0=max(i0,0),max(j0,0)
        if i1<=i0 or j1<=j0 or i0>=nx or j0>=ny: continue
        X=(np.arange(i0,min(i1,nx))+.5)*d-hx-x; Y=(np.arange(j0,min(j1,ny))+.5)*d-hy-y; q=r*r-X[None]**2-Y[:,None]**2
        T[j0:j1,i0:i1]=np.maximum(T[j0:j1,i0:i1],np.where(q>0,t-r+np.sqrt(np.maximum(q,0)),0))
    return T
def autocorr(T):
    # height with its large shape (the line itself) taken off; the highest peak beyond the middle one
    from scipy import ndimage as nd
    A=T-nd.gaussian_filter(T,(25,25)); A=A*(nd.gaussian_filter((T>0).astype(float),3)>.3); A-=A.mean(); n=[2*v for v in A.shape]; F=np.fft.rfft2(A,n); c=np.fft.irfft2(F*np.conj(F),n); c/=c[0,0]
    M=(A!=0).astype(float); G=np.fft.rfft2(M,n); o=np.fft.irfft2(G*np.conj(G),n); c=c*(o[0,0]/np.maximum(o,.15*o[0,0])); c=np.fft.fftshift(c); cy,cx=n[0]//2,n[1]//2
    yy,xx=np.ogrid[:n[0],:n[1]]; far=np.hypot(yy-cy,xx-cx)*.3>8; o=np.fft.fftshift(o); far&=o>.15*o.max(); return c[far].max()
if __name__=='__main__':
    day=14970; P,T=prims(day,40000.); M=topmap(P); np.save('lat_top.npy',M)
    print('prims',len(P),'large towers',len(T),'tops km p10/50/90 of the large',np.round(np.percentile(T[:,2],[10,50,90])/1e3,1),'spread',round((T[:,2].max()-T[:,2].min())/1e3,1))
    big=T[T[:,2]>3000]; d=np.hypot(*(big[:,None,:2]-big[None,:,:2]).transpose(2,0,1)); np.fill_diagonal(d,1e9); print('nearest neighbour km',np.round(np.percentile(d.min(0)/1e3,[10,50,90]),1),'height difference to it (m) p10/50',np.round(np.percentile(abs(big[:,2]-big[d.argmin(0),2]),[10,50])))
    print('highest autocorrelation beyond 8 km',round(autocorr(M),3))
    from scipy import ndimage as nd; a=topmap(prims(day,40000.)[0]);
    for dt in (.2,2,20,60): b=topmap(prims(day,40000.+dt)[0]); mx,mn=nd.maximum_filter(a,3),nd.minimum_filter(a,3); e=np.maximum(np.maximum(b-mx,mn-b),0); print('top change in',dt,'s: p99 / p99.9 / max m',np.round([np.percentile(e,99),np.percentile(e,99.9),e.max()]))
    from PIL import Image; Image.fromarray(np.uint8(np.clip(M.T/13000,0,1)**.7*255)).resize((1500,300)).save('lat_top.png')
