"""Path-traced reference for a thunderstorm's SHADED FLANK (cloud_v2_march.comp cv2FaceOpen, 2026-12-29).

A cylinder of cloud (optionally with an anvil disc) over a lit ground, the Sun to the side, the clear sky of
tools/cloud_sky_reference.py: backward path tracing with similarity-scaled isotropic scattering (sigma (1 - g)), split into the
light of the Sun through the cloud, of the sky, and of the ground (with the storm's shadow on it). Against it, on the same
ray, the march's ambient + bounce: as it was (`now`: the sky through the cloud above alone), with the light through the face the
eye looks at (`face`), and with the anvil's shade on that (`shade`). Luminance per unit solar irradiance; numpy (the harness venv), ~3 min.

    tools/harness/.venv/Scripts/python tools/cloud_tower_reference.py [--spp 2500]

Measured 2026-12-29, model / traced: an 11 km tower now 0.17, face 0.92; with anvils now 0.16-0.41 (3 km up .. just under the
anvil), face 1.10-1.37, shade 0.93-0.61; a 5.5 km congestus now 0.28 (the fade by depth leaves it 0.30; a storm object's own
cloud takes the face's light at any depth). The app takes 0.75 / 2.2
of the level computed here (1.5 / 2.2 with clouds_v2.storm_flank_folds).
"""
import argparse, os, sys
import numpy as np
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cloud_sky_reference as c  # noqa: E402

rng, LUM = np.random.default_rng(3), c.LUM
SIG, G = .04, .85
SP = SIG * (1 - G) * 1e3                                     # per km, reduced
GAIN = 2.2986 * 1.1584                                       # the user's sky gains


def chord(p, d, R, z0, z1):
    a = d[:, 0]**2 + d[:, 1]**2 + 1e-12; b = p[:, 0]*d[:, 0] + p[:, 1]*d[:, 1]; q = p[:, 0]**2 + p[:, 1]**2 - R*R
    D = b*b - a*q; s = np.sqrt(np.maximum(D, 0))
    t0 = np.where(D > 0, (-b - s)/a, 1e9); t1 = np.where(D > 0, (-b + s)/a, -1e9)
    dz = np.where(abs(d[:, 2]) < 1e-9, 1e-9, d[:, 2]); u0 = (z0 - p[:, 2])/dz; u1 = (z1 - p[:, 2])/dz
    return np.maximum(np.minimum(np.minimum(t1, np.maximum(u0, u1)) - np.maximum(np.maximum(t0, np.minimum(u0, u1)), 0), 1e9), 0)


class Tower:                                                 # radius, top, the anvil's radius (km; 0 none); base 1 km
    def __init__(s, rt, top, ra=0.):
        s.rt, s.top, s.ra, s.b = rt, top, ra, top - 1.5
        s.cyl = [(rt, 1, top)] + ([(ra, s.b, top + .5)] if ra else [])

    def inside(s, p):
        return np.any([(p[:, 0]**2 + p[:, 1]**2 < R*R) & (p[:, 2] > a) & (p[:, 2] < b) for R, a, b in s.cyl], 0)

    def tau(s, p, d):
        l = sum(chord(p, d, *q) for q in s.cyl)
        return (l - chord(p, d, s.rt, s.b, s.top) if s.ra else l) * SP


def trace(tw, p0, dv, el, az, alb, n, sky):
    e = np.radians(el); S = np.array([np.cos(e)*np.cos(az), np.cos(e)*np.sin(az), np.sin(e)])
    p = np.repeat(p0[None], n, 0) + dv*1e-4; d = np.repeat(dv[None], n, 0)
    ts, tg = (c.sunT(np.array([[0, 0, c.R + h]]), S[None])[0] for h in (6000., 100.)); D, Ls, w = sky
    Es = (Ls * (w*np.maximum(D[..., 2], 0))[..., None]).sum((0, 1)); o = dict(sun=np.zeros(3), sky=np.zeros(3), gnd=np.zeros(3))
    ca, sa = np.cos(-az), np.sin(-az)
    for _ in range(8000):
        if not len(p): break
        p = p + d*(-np.log(rng.random(len(p)))/SP)[:, None]
        ob = (np.abs(p[:, :2]) > 40).any(1) | (p[:, 2] < 0) | (p[:, 2] > tw.top + 1); ins = tw.inside(p)
        if ob.any():
            q, dd = p[ob], d[ob]; up = dd[:, 2] >= -1e-3
            r = np.stack([ca*dd[:, 0] - sa*dd[:, 1], sa*dd[:, 0] + ca*dd[:, 1], dd[:, 2]], 1); o['sky'] += (c.look(Ls, r)*up[:, None]).sum(0)
            g = q[~up] - dd[~up]*(q[~up][:, 2]/dd[~up][:, 2])[:, None]
            if len(g): o['gnd'] += (Es + tg*S[2]*np.exp(-tw.tau(g, np.repeat(S[None], len(g), 0)))[:, None]).sum(0)*alb/np.pi
            p, d, ins = p[~ob], d[~ob], ins[~ob]
        if ins.any():
            q = p[ins]; o['sun'] += np.exp(-tw.tau(q, np.repeat(S[None], len(q), 0)))[:, None].sum(0)*ts/(4*np.pi)
            z = 2*rng.random(len(q)) - 1; a = 2*np.pi*rng.random(len(q)); k = np.sqrt(1 - z*z)
            d[ins] = np.stack([k*np.cos(a), k*np.sin(a), z], 1)
    return {k: v/n for k, v in o.items()}


def march(tw, z, dv, el, alb, sky, face=False, shade=False):  # a ray into the flank at z; the shader's constants
    D, Ls, w = sky; mu = np.sin(np.radians(el)); s1 = np.array([[np.cos(np.radians(el)), 0, mu]])
    hU = (Ls*(w*(D[..., 2] > 0))[..., None]).sum((0, 1))/(2*np.pi); hD = alb*(Ls*(w*np.maximum(D[..., 2], 0))[..., None]).sum((0, 1))/np.pi
    sun = c.sunT(np.array([[0, 0, c.R + 100.]]), s1)[0]*mu/(4*np.pi)
    dt = .005; t = (np.arange(1200) + .5)*dt; h = z + dv[2]*t; ds = SIG*1e3*dt; tau = ds*np.arange(1200); W = np.exp(-tau)*(1 - np.exp(-ds))
    hf = np.clip((h - 1)/(tw.top - 1), 0, 1); tU = np.maximum(SIG*250, .6*SIG*1e3*np.maximum(tw.top - h, 0))
    cap = lambda v, q: v/(1 + (v/q)**4)**.25
    a = cap(GAIN*(.7 + .3*hf)/(1 + .11*tU)*(.7 + .3*np.exp(-SIG*150)), 1.1); b = cap(GAIN*(1 - hf)*(.3 + .7/(1 + .11*tU)), 1.5); n = .15*(1 - hf)**2
    if face:
        x = np.clip((tw.top - 1 - 3.5)/3.5, 0, 1); o = x*x*(3 - 2*x)/(1 + .11*tau); v = 1.
        if shade:
            R = max(tw.ra - .92*tw.rt, 0); r = 6*np.clip(R - 2.5, 0, 1) + 12*np.clip(R - 10.5, 0, 1); z1 = np.maximum(tw.cyl[-1][2] - 2 - h, .3); v = (z1/np.hypot(z1, r))**.3
        a = np.maximum(a, 1.1*o*v*(1 - dv[2])); b = np.maximum(b, 1.1*o*(1 - dv[2]**2)); n = np.maximum(n, .18*o*(1 - dv[2]**2))
    return (W*a).sum()*.5*hU + (W*b).sum()*.5*hD + (W*n).sum()*sun


if __name__ == '__main__':
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter); ap.add_argument('--spp', type=int, default=2500)
    A = ap.parse_args(); dv = np.array([1., 0, 0])
    print(' Sun  tower r, top, anvil r   z    albedo | traced (sun sky gnd) b/r | now  face  shade  (model / traced)')
    for el in (60, 25):
        sky = c.envgrid(el)
        for rt, top, ra in ((5, 11, 0), (5, 11, 8), (5, 11, 11), (5, 11, 16), (5, 11, 24), (4, 8, 0), (2.5, 5.5, 0), (2, 4, 0), (1.2, 2.6, 0)):
            tw = Tower(rt, top, ra)
            for hf in (.2, .5, .7, .83) if ra else (.2, .5, .8):
                for alb in (.06, .3):
                    z = 1 + hf*(top - 1); y = -.4*rt; r = trace(tw, np.array([-np.sqrt(rt*rt - y*y), y, z]), dv, el, np.pi/2, alb, A.spp, sky); t = sum(r.values())
                    m = [march(tw, z, dv, el, alb, sky, f, s) @ LUM/(t @ LUM) for f, s in ((0, 0), (1, 0), (1, 1))]
                    print(f'{el:4d}  {rt:4} {top:4} {ra:4}  {z:4.1f}  {alb:.2f} | {t @ LUM:.3f} ({r["sun"] @ LUM:.3f} {r["sky"] @ LUM:.3f} {r["gnd"] @ LUM:.3f}) {t[2]/t[0]:.2f} | ' + ' '.join('%.2f' % q for q in m), flush=True)
