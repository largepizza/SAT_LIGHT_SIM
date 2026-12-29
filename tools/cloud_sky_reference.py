"""Path-traced reference for the SKY'S light on clouds (cloud_v2_march.comp cv2SkyThru / cv2SkyBehind, 2026-12-29).

Small cloud blobs (tools/cloud_ms_reference.py's: conservative scattering, HG g = 0.85) under a single-scattering clear sky
of the app's own constants, by backward path tracing; no direct Sun. Against it, on the same blobs:

  old  the ambient alone: (upper hemisphere x ambVis + lower x ambLow) at every sample, whatever way the eye looks
  new  1 - g(tau) of that + (g(tau) - e^-tau) x the sky about the ray, blurred by the phase (narrow -> wide with tau)

(the march weights each sample's ambient by the drop of g across it; here 1 - g of the ray's mean, 0.01 apart in rms) and prints the rms error of each, and per cloud the mean radiance (reference / old / new) in bins of the view's optical depth
(0.05, 0.5, 2, 5, 12, 30, 99). `--fit` searches the constants. numpy only (the harness venv); ~8 min.

    tools/harness/.venv/Scripts/python tools/cloud_sky_reference.py [--fit] [--spp 40]

Measured 2026-12-29: rms error (relative) old 0.60 at the user's gain 2.66 (0.46 at its best gain, 2), new 0.30; thin edges
(tau < 2) old 0.2-14x the reference (too bright against a dark sky or the ground, too dark toward the glow), new 0.8-1.4x.
"""
import argparse, os, sys
import numpy as np
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cloud_ms_reference as cm  # noqa: E402

rng = cm.rng
R=6371000.;RA=6471000.;HR=7994.;HM=1200.
BR=np.array([5.8e-6,13.5e-6,33.1e-6]);BM=2.1e-5
def rs(p,d,r):
    b=(p*d).sum(-1);c=(p*p).sum(-1)-r*r;D=b*b-c
    s=np.sqrt(np.maximum(D,0));return np.where(D>0,-b-s,-1),np.where(D>0,-b+s,-1)
def sunT(p,s,n=60):
    _,t=rs(p,s,RA);g0,g1=rs(p,s,R);sh=(g0>0)&(g1>0)
    u=(np.arange(n)+.5)/n;w=2*u/n
    q=p[...,None,:]+s*(t[...,None]*u*u)[...,None]
    h=np.maximum(np.linalg.norm(q,axis=-1)-R,0)
    ds=t[...,None]*w
    od=(np.exp(-h/HR)*ds).sum(-1);om=(np.exp(-h/HM)*ds).sum(-1)
    return np.where(sh[...,None],0,np.exp(-(BR*od[...,None]+1.1*BM*om[...,None])))
def pR(c):return .75*(1+c*c)
def hg(c,g):return (1-g*g)/(1+g*g-2*g*c)**1.5
def sky(p,d,s,N=40):
    _,te=rs(p,d,RA);g0,g1=rs(p,d,R);hit=g0>0;te=np.where(hit,g0,te)
    u=np.arange(N+1)/N;e=te[...,None]*u*u;ds=np.diff(e);m=.5*(e[...,1:]+e[...,:-1])
    q=p+d[...,None,:]*m[...,None];h=np.maximum(np.linalg.norm(q,axis=-1)-R,0)
    dr=np.exp(-h/HR)*ds;dm=np.exp(-h/HM)*ds
    odr=np.cumsum(dr,-1)-.5*dr;odm=np.cumsum(dm,-1)-.5*dm
    T=np.exp(-(BR*odr[...,None]+1.1*BM*odm[...,None]))
    c=(d*s).sum(-1)[...,None,None]
    sc=BR*dr[...,None]*pR(c)+BM*dm[...,None]*hg(c,.76)
    return (T*sc*sunT(q,s)).sum(-2)+(T*(BR*dr[...,None]+BM*dm[...,None])*.15*np.exp(-0)*sunT(np.array([0,0,R+8000.])[None],s)[0]).sum(-2)
nz,na=96,96
def envgrid(el):
    u=(np.arange(-nz,nz)+.5)/nz; z=u*np.abs(u); a=(np.arange(na)+.5)/na*2*np.pi
    Z,A=np.meshgrid(z,a,indexing='ij');q=np.sqrt(1-Z*Z)
    D=np.stack([q*np.cos(A),q*np.sin(A),Z],-1);e=np.radians(el);s=np.array([np.cos(e),0,np.sin(e)])
    L=np.concatenate([sky(np.array([0,0,R+2000.]),D[i:i+16],s) for i in range(0,2*nz,16)])
    w=np.repeat((np.abs(u)*2/nz)[:,None],na,1)*2*np.pi/na
    return D,L,w
def look(L,d):
    u=np.sign(d[:,2])*np.sqrt(np.abs(d[:,2]));i=np.clip(((u+1)*nz).astype(int),0,2*nz-1)
    a=(np.arctan2(d[:,1],d[:,0])%(2*np.pi));j=(a/(2*np.pi)*na).astype(int)%na
    return L[i,j]
def ref(blob,view,L,N,spp,g=.85,maxb=2000):
    u,w=cm.basis(view);xs=(np.arange(N)+.5)/N*2.2-1.1;X,Yy=np.meshgrid(xs,xs)
    P=np.repeat(np.stack([X.ravel(),Yy.ravel()],1),spp,0);o=P[:,:1]*u+P[:,1:]*w-view*1.5
    d=np.tile(view,(len(P),1));b=(o*d).sum(1);disc=b*b-((o*o).sum(1)-1)
    p=o+d*(-b-np.sqrt(np.maximum(disc,0)))[:,None]
    out=np.zeros((len(P),3));idx=np.nonzero(disc>0)[0];nb=0
    pp=p[idx];dd=d[idx];first=np.ones(len(idx),bool)
    while len(idx) and nb<maxb*4:
        nb+=1
        st=-np.log(rng.random(len(idx)))/blob.s0;lv=st>=cm.chord_exit(pp,dd)
        if lv.any():
            k=lv&~first; out[idx[k]]=look(L,dd[k])
        keep=~lv;idx,pp,dd,first,st=idx[keep],pp[keep]+dd[keep]*st[keep][:,None],dd[keep],first[keep],st[keep]
        c=rng.random(len(idx))<blob.dens(pp)
        if c.any(): dd[c]=cm.hg_sample(dd[c],g,c.sum());first[c]=False
    return out.reshape(-1,spp,3).mean(1).reshape(N,N,3)
def inputs(blob,view,N,ns=200):
    d=cm.march_inputs(blob,view,np.array([0,0,1.]),N,ns);return d
LUM=np.array([.2126,.7152,.0722]);GAIN=2.66      # the user's "Sky light on clouds" x the layer's ambient
def ambient(blob,view,D,L,w,N):      # the march's ambient with exact optical depths: as it was, and capped
    d=cm.march_inputs(blob,view,np.array([0,0,1.]),N,200);sig,dt=d['sig'],d['dt'];W=d['T']*(1-np.exp(-sig*dt))
    hU=(L*w[...,None]*(D[...,2:]>0)).sum((0,1))/(2*np.pi);hD=(L*w[...,None]*(D[...,2:]<0)).sum((0,1))/(2*np.pi)
    tU,tD=d['tT'],d['tB'];hf=tD/np.maximum(tU+tD,1e-6)
    vU=(.7+.3*hf)/(1+.11*tU);vL=(1-hf)*(.3+.7/(1+.11*tU))
    cap=lambda v,c: v/(1+(v/c)**4)**.25              # cv2SkyCap
    amb=lambda u,l: (W[...,None]*(.5*hU*u[...,None]+.5*hD*l[...,None])).sum(1).reshape(N,N,3)
    tau=(sig*dt).sum(1)
    return amb(GAIN*vU,GAIN*vL),amb(cap(GAIN*vU,1.1),cap(GAIN*vL,1.5)),np.exp(-tau).reshape(N,N),tau.reshape(N,N)

BANDS = (.85, .72, .6, .5, .4, .3)


def scenes(N, spp):
    for el in (-1.5, 8, 35):
        D, L, w = envgrid(el)
        for kind, s0 in (('soft', 12), ('cauli', 40), ('slab', 60)):
            bl = cm.Blob(s0, kind)
            for vn, az, ev in (('up-anti', 180, 40), ('up-sun', 0, 40), ('low-sun', 0, 8), ('low-anti', 180, 8), ('down', 90, -40)):
                a, e = np.radians(az), np.radians(ev)
                v = np.array([np.cos(e) * np.cos(a), np.cos(e) * np.sin(a), np.sin(e)])
                o, oc, T, tau = ambient(bl, v, D, L, w, N)
                B = {}
                for g in BANDS:
                    ph = cm.hg(D @ v, g) * w
                    B[g] = (L * ph[..., None]).sum((0, 1)) / ph.sum()
                yield dict(name=f'{el} {kind} {vn}', r=ref(bl, v, L, N, spp), o=o, oc=oc, T=T, tau=tau, B=B)


def model(c, k=.04, turn=.4, g2=.4, od=18.):
    T, t = c['T'], c['tau']
    F, m = (np.exp(-k * t) - T) / (1 - k) * np.exp(-(t / od) ** 2), np.exp(-turn * t)[..., None]
    s = np.where(T < 1 - 1e-6, (1 - T - F) / np.maximum(1 - T, 1e-6), 0)
    return c['oc'] * s[..., None] + F[..., None] * (c['B'][.85] * m + c['B'][g2] * (1 - m))


def rms(a, b, m):
    return np.sqrt(np.mean((a - b)[m] ** 2) / np.mean(b[m] ** 2))


if __name__ == '__main__':
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--fit', action='store_true'); ap.add_argument('--spp', type=int, default=40); ap.add_argument('-N', type=int, default=40)
    a = ap.parse_args()
    R_ = list(scenes(a.N, a.spp))
    def score(f): return np.mean([rms(f(c) @ LUM, c['r'] @ LUM, c['T'] < .98) for c in R_])
    print(f'old: {score(lambda c: c["o"]):.3f}   capped alone: {score(lambda c: c["oc"]):.3f}   new: {score(model):.3f}')
    if a.fit:
        res = sorted((score(lambda c: model(c, k, t, g, od)), k, t, g, od) for k in (.02, .04, .07, .1, .2) for t in (.1, .2, .4, .8)
                     for g in BANDS[1:] for od in (6., 9., 12., 18., 30., 1e9))
        for r in res[:8]: print('  rms %.3f  k %.2f  turn %.1f  wide g %.2f  thick cut-off %.0f' % r)
    bins = [(.05, .5), (.5, 2), (2, 5), (5, 12), (12, 30), (30, 99)]
    for c in R_:
        t, n = c['tau'], model(c)
        print('%-20s' % c['name'], ' '.join('%.3f/%.3f/%.3f' % tuple(q[(t > p) & (t <= u)].mean() for q in (c['r'] @ LUM, c['o'] @ LUM, n @ LUM))
                                          for p, u in bins if ((t > p) & (t <= u)).any()))
