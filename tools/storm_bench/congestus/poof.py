"""poof.npy for cong.py B: eleven moments of a simulated turret (steps125_fine, a local simulation: not in the repository) as margins."""
import numpy as np
from scipy import ndimage as nd
D='E:/storm_data/steps125_fine/'; nx,ny,nz=384,320,144
out=[]; info=[]
for f in range(20,42,2):
    q=np.fromfile(D+'qc_%04d.f16'%f,np.float16).reshape(nz,ny,nx).astype(np.float32)*150+np.fromfile(D+'qi_%04d.f16'%f,np.float16).reshape(nz,ny,nx).astype(np.float32)*41
    m=q>2e-3

    # drop the skin along the condensation level: keep what has cloud 750 m over it, and the biggest piece
    base=int(np.argmax(m.any((1,2))));
    col=m[base+8:base+14].any(0); col=nd.binary_dilation(col,iterations=4); m[:base+6]&=col
    l,n=nd.label(m); s=np.bincount(l.ravel()); s[0]=0; big=np.isin(l,np.where(s>0.04*s.max())[0]); m=big
    w=m[base:base+40].sum(0).astype(float); yy,xx=np.mgrid[0:ny,0:nx]; cx=int((w*xx).sum()/w.sum()); cy=int((w*yy).sum()/w.sum())
    d=np.where(m,nd.distance_transform_edt(m)-.5,-(nd.distance_transform_edt(~m)-.5)).astype(np.float32)*125
    H=48; p=np.full((110,2*H,2*H),-3000,np.float32)
    x0,y0=cx-H,cy-H; ys=slice(max(y0,0),min(y0+2*H,ny)); xs=slice(max(x0,0),min(x0+2*H,nx))
    p[:, ys.start-y0:ys.stop-y0, xs.start-x0:xs.stop-x0]=np.concatenate([d[base:base+110,ys,xs]])
    top=np.where(m.any((1,2)))[0].max()-base; out.append(p); info.append((f,base*125,top*125,cx,cy)); print(info[-1],flush=True)
np.save('poof.npy',np.stack(out)); np.save('poof_top.npy',np.array([i[2] for i in info]))
