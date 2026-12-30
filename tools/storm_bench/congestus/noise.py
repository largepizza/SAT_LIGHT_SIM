"""w.npy for cong.py: three tiling inverted-Worley volumes."""
import numpy as np
from scipy.spatial import cKDTree
def worley(n, cells, seed):
    r=np.random.default_rng(seed); g=np.stack(np.meshgrid(*[np.arange(cells)]*3,indexing='ij'),-1).reshape(-1,3)
    p=(g+r.random(g.shape))/cells; t=cKDTree(p%1.0,boxsize=1.0)
    a=(np.arange(n)+.5)/n; q=np.stack(np.meshgrid(a,a,a,indexing='ij'),-1).reshape(-1,3)
    d,_=t.query(q,workers=6); return (d*cells).reshape(n,n,n).astype(np.float32)
if __name__=='__main__':
    n=160; out=[]
    for i,c in enumerate((4,8,16)): out.append(np.clip(1-1.35*worley(n,c,7+i)**1.0,-0.4,1))
    np.save('w.npy',np.stack(out).astype(np.float32)); print([ (o.mean(),o.std()) for o in out])
