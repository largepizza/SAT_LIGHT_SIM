"""Sea light bench: how point lights look on the app's own waves, without the app.

    <venv python> tools/sea_bench/bench.py still  --scene tromso --mode ref,new
    <venv python> tools/sea_bench/bench.py motion --scene tromso --mode new --frames 60

mode ref = path traced: the height field of sea_waves.glsl (all octaves, unfiltered) plus real short ripples (a sum of sines on
the capillary-gravity dispersion, with the Cox-Munk slope variance), a mirror ray per sample, sources 0.1 deg wide.
The wave functions are cut out of shaders/include/sea_waves.glsl when it runs, so the two cannot drift apart.
Needs moderngl, numpy, pillow (a venv of its own; nothing in the app's build uses this).
"""
import argparse, math, os, re, sys, time
import numpy as np, moderngl
from PIL import Image
HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(os.path.dirname(HERE))
SKY = ''.join(open(os.path.join(ROOT, 'shaders', f), encoding='utf8').read() for f in ('include/sea_waves.glsl', 'sat_sky.frag'))

def cut(name, text=SKY):
    """One function (its first definition) out of the shader."""
    m = re.search(r'^[a-z]\w* ' + name + r'\(', text, re.M)
    i = text.index('{', m.start()); d = 0
    for j in range(i, len(text)):
        d += (text[j] == '{') - (text[j] == '}')
        if d == 0: return text[m.start():j+1]
def const(name):
    return re.search(r'^const [^\n]*\b' + name + r'\b[^\n]*', SKY, re.M).group(0)

WAVES = '\n'.join(const(n) for n in ('kSeaFreq', 'kSeaChoppy', 'kSeaHeight', 'kSeaSpeed', 'kSeaCells', 'kSeaOctA')) + '''
struct Cl { vec4 seaTune; }; uniform vec4 uTune; 
#define cloud Cl(uTune)
float gSeaAmp = 1.0, gSeaChoppy = 0.0, gSeaFootM = 0.0;
''' + '\n'.join(cut(n) for n in ('seaHash', 'seaNoise', 'seaHash2P', 'seaNoise2P', 'seaOctave', 'seaHeight')).replace('[[dont_unroll]]', '')

COMMON = '''#version 430
layout(local_size_x=8, local_size_y=8) in;
#define PI 3.14159265
layout(rgba32f, binding=0) uniform image2D outImg;
struct Src { vec4 dE; vec4 col; };          // direction, irradiance | colour
layout(std430, binding=1) readonly buffer S { Src src[]; };
layout(std430, binding=2) readonly buffer R { vec4 rip[]; };   // kx, ky, slope amplitude / k, phase0 ; omega in rip[i+N]
uniform int uN, uNR, uSpp, uFrame; uniform ivec2 uRes, uOff;
uniform mat3 uCam;  // columns: right, up, forward
uniform float uTanH, uEye, uTime, uState, uBreeze, uFootK; uniform vec2 uPos;
''' + WAVES + '''
float ampK() { return mix(0.005, 1.0, uBreeze); }
float varK() { return mix(0.00015, 1.0, uBreeze*uBreeze); }
float cmVar() { return (0.003 + 0.00512*7.0*clamp(uState,0.2,2.5))*varK(); }
void setSea() { gSeaAmp = uState*ampK(); gSeaChoppy = clamp((uState-1.0)*1.2, -1.2, 2.0); }
vec3 ray(vec2 px) { vec2 n = (px/vec2(uRes)*2.0-1.0)*uTanH*vec2(float(uRes.x)/uRes.y,1.0); return normalize(uCam*vec3(n.x,-n.y,1.0)); }
float fres(float c) { float s=1.0-clamp(c,0.,1.); return 0.02+0.98*s*s*s*s*s; }
'''

REF = COMMON + '''
uint st; float rnd(){ st=st*747796405u+2891336453u; uint w=((st>>((st>>28u)+4u))^st)*277803737u; return float((w>>22u)^w)/4294967296.0; }
float H(vec2 p, int n) { return seaHeight(p, 1.0+uTime*kSeaSpeed, n); }
vec2 ripSlope(vec2 p, float foot) {
  vec2 s = vec2(0);
  for (int i=0;i<uNR;++i){ vec4 r=rip[i]; s += r.xy*(r.z*cos(dot(r.xy,p)+r.w-rip[uNR+i].x*uTime)); }
  return s;
}
void main(){
  ivec2 p = ivec2(gl_GlobalInvocationID.xy)+uOff; if (any(greaterThanEqual(p,uRes))) return;
  st = uint(p.x*1973+p.y*9277+uFrame*26699)|1u; rnd(); rnd();
  setSea(); vec3 acc = vec3(0);
  const float sig = radians(0.10), inv = 1.0/(sig*sig);
  for (int s=0;s<uSpp;++s){
    vec3 d = ray(vec2(p)+vec2(rnd(),rnd()));
    if (d.z > -1e-3) continue;
    float top = 2.0*kSeaHeight*gSeaAmp*1.28, t0 = max((uEye-top)/-d.z,0.05), t1 = uEye/-d.z;
    float a=t0, ha=uEye+d.z*a-H(uPos+d.xy*a,3); float t=t1;
    for (int i=1;i<=14;++i){ float b=mix(t0,t1,float(i)/14.0), hb=uEye+d.z*b-H(uPos+d.xy*b,3);
      if (hb<0.0){ for(int k=0;k<4;++k){ float m=mix(a,b,ha/(ha-hb)), hm=uEye+d.z*m-H(uPos+d.xy*m,3); if(hm<0.0){b=m;hb=hm;} else {a=m;ha=hm;} } t=mix(a,b,ha/(ha-hb)); break; }
      a=b; ha=hb; }
    vec2 q = uPos+d.xy*t; float e=0.03, h0=H(q,5);
    vec2 sl = vec2(H(q+vec2(e,0),5)-h0, H(q+vec2(0,e),5)-h0)/e + ripSlope(q,0.0);
    vec3 n = normalize(vec3(-sl,1.0)); float c=-dot(n,d); if (c<=0.0) continue;
    vec3 w = d+2.0*c*n; if (w.z<=0.0) continue;
    float F=fres(c);
    for (int i=0;i<uN;++i){ float x=(1.0-dot(w,src[i].dE.xyz))*inv; if (x<12.0) acc += src[i].col.rgb*(src[i].dE.w*F*exp(-x)*inv/(2.0*PI)); }
  }
  vec4 o = imageLoad(outImg,p); imageStore(outImg,p,o+vec4(acc,float(uSpp)));
}'''

def ripples(var, n=96, seed=5):
    """Short waves 2 cm .. 0.5 m, equal slope variance per octave, spread +-60 deg about the wind; sum of slope variances = var."""
    g = np.random.default_rng(seed); k = 2*np.pi/np.exp(g.uniform(np.log(.02), np.log(.5), n)); th = g.normal(.6, .9, n)
    amp = np.sqrt(2*var/n)/k; om = np.sqrt(9.81*k+7.4e-5*k**3)
    return np.concatenate([np.stack([k*np.cos(th), k*np.sin(th), amp, g.uniform(0, 6.28, n)], 1), np.stack([om]+[om*0]*3, 1)]).astype('f4')

def chain(az0, el0, az1, el1, n, e, bow=8., jit=.0, seed=1):
    t = np.linspace(0, 1, n); az = np.radians(az0+(az1-az0)*t); el = np.radians(el0+(el1-el0)*t+bow*4*t*(1-t))
    return np.stack([np.cos(el)*np.sin(az), np.cos(el)*np.cos(az), np.sin(el), np.full(n, e)*np.sin(np.pi*(.08+.84*t))], 1)
def sources(kind, t=0.):
    dr = .03*t   # a satellite's ~0.5-1 deg/s is far faster than the waves need; trains keep their spacing
    L = [chain(-40, 12, 14, 48, 70, 1., 10), chain(-28, 10, 18, 36, 45, 1., 8), chain(-20, 9, 22, 30, 60, .7, 6), chain(-6, 30, 6, 62, 40, 1., 0), chain(10, 20, 26, 52, 30, .5, 0)]
    if kind == 'one': L = [chain(0, 15, 0, 15.01, 1, 60., 0)]
    if kind == 'sun': L = [chain(0, 25, 0, 25.01, 1, 200., 0)]
    d = np.concatenate(L); a = np.radians(.4*t); c, s = math.cos(a), math.sin(a)
    d[:, :2] = np.stack([c*d[:, 0]-s*d[:, 1], s*d[:, 0]+c*d[:, 1]], 1)
    col = np.ones((len(d), 4)); col[:, :3] = (1., .97, .92)
    return np.concatenate([d, col], 1).astype('f4')

SCENES = {  # eye m, pitch, fovY, sea state, breeze, source set
 'tromso':  dict(eye=17., pitch=-16., fov=60., state=1.0, breeze=.15, src='trains'),
 'tromsoc': dict(eye=17., pitch=-16., fov=60., state=1.0, breeze=.08, src='trains'),
 'tromsoh': dict(eye=630., pitch=-20., fov=60., state=1.0, breeze=.15, src='trains'),
 'sea':     dict(eye=17., pitch=-16., fov=60., state=1.0, breeze=1., src='trains'),
 'seah':    dict(eye=312., pitch=-16., fov=60., state=1.0, breeze=1., src='trains'),
 'one':     dict(eye=17., pitch=-16., fov=60., state=1.0, breeze=.15, src='one'),
}
def cam(pitch, yaw=0.):
    p, y = math.radians(pitch), math.radians(yaw); f = np.array([math.sin(y)*math.cos(p), math.cos(y)*math.cos(p), math.sin(p)])
    r = np.array([math.cos(y), -math.sin(y), 0]); u = np.cross(r, f); return np.concatenate([r, u, f]).astype('f4')

class Bench:
    def __init__(s, w, h):
        s.w, s.h = w, h; s.c = moderngl.create_standalone_context(require=430); s.img = s.c.texture((w, h), 4, dtype='f4'); s.prog = {}
    def program(s, mode):
        if mode not in s.prog:
            src = REF if mode == 'ref' else open(os.path.join(HERE, mode+'.glsl'), encoding='utf8').read().replace('//COMMON', COMMON)
            for m in re.findall(r'//CUT (\w+)', src): src = src.replace('//CUT '+m, cut(m))
            s.prog[mode] = s.c.compute_shader(src)
        return s.prog[mode]
    def sources_map(s, n, N=1024):
        if not hasattr(s, 'map'):
            s.map = s.c.texture((N, N), 4, dtype='f4'); s.map.build_mipmaps(); s.map.filter = (moderngl.LINEAR_MIPMAP_LINEAR, moderngl.LINEAR); s.map.anisotropy = 16.; s.map.repeat_x = s.map.repeat_y = False
        p = s.program('map'); L = 0
        while N >> L >= 8:
            s.map.bind_to_image(0, level=L); p['uN'].value = n; p['uSide'].value = N >> L; p['uSig'].value = .8; g = (N >> L)//8; p.run(g, g, 1); L += 1
        s.c.memory_barrier(); s.map.use(3); s.img.bind_to_image(0)
    def render(s, scene, mode, t=0., spp=256, pos=(5000., 7000.), pitch=0., yaw=0., frame=0, footK=.1, **over):
        sc = dict(SCENES[scene], **over); p = s.program(mode); S = sources(sc['src'], t); cm = (.003+.00512*7*sc['state'])*(.00015+(1-.00015)*sc['breeze']**2)
        rp = ripples(cm); s.c.clear(); s.img.write(np.zeros((s.h, s.w, 4), 'f4'))
        b1 = s.c.buffer(S.tobytes()); b2 = s.c.buffer(rp.tobytes()); b1.bind_to_storage_buffer(1); b2.bind_to_storage_buffer(2); s.img.bind_to_image(0)
        if mode != 'ref': s.sources_map(len(S))
        def u(n, v):
            if n in p: p[n].value = v if not isinstance(v, np.ndarray) else tuple(v.tolist())
        u('uN', len(S)); u('uNR', len(rp)//2); u('uRes', (s.w, s.h)); u('uCam', cam(sc['pitch']+pitch, yaw)); u('uTanH', math.tan(math.radians(sc['fov']/2)))
        u('uEye', sc['eye']); u('uTime', t); u('uState', sc['state']); u('uBreeze', sc['breeze']); u('uFootK', footK); u('uPos', tuple(pos)); u('uTune', (0., 2.8235, 1.6697, 1.5))
        u('uMap', 3); u('uSide', 1024.); u('uRip', 1)
        chunk = 8 if mode == 'ref' else 1; n = spp//chunk if mode == 'ref' else 1; u('uSpp', chunk); T = 256
        for k in range(n):
            u('uFrame', frame*1000+k)
            for y in range(0, s.h, T):
                for x in range(0, s.w, T): u('uOff', (x, y)); p.run(T//8, T//8, 1); s.c.memory_barrier()
            s.c.finish()
        a = np.frombuffer(s.img.read(), 'f4').reshape(s.h, s.w, 4); b1.release(); b2.release()
        return a[..., :3]/np.maximum(a[..., 3:], 1e-9)
def tone(a, ev=0., sky=(.010, .018, .034)):
    x = a*2.**ev+np.array(sky); return (np.clip(1-np.exp(-x), 0, 1)**(1/2.2)*255).astype('u1')

if __name__ == '__main__':
    A = argparse.ArgumentParser(); A.add_argument('what'); A.add_argument('--scene', default='tromso'); A.add_argument('--mode', default='ref'); A.add_argument('--size', default='1280x704')
    A.add_argument('--spp', type=int, default=256); A.add_argument('--ev', type=float, default=-4.); A.add_argument('--frames', type=int, default=60); A.add_argument('--fps', type=float, default=60.); A.add_argument('--out', default='.')
    a = A.parse_args(); w, h = map(int, a.size.split('x')); B = Bench(w, h); os.makedirs(a.out, exist_ok=True)
    for sc in a.scene.split(','):
        for m in a.mode.split(','):
            t0 = time.time()
            if a.what == 'still':
                r = B.render(sc, m, t=3., spp=a.spp); Image.fromarray(tone(r, a.ev)).save(f'{a.out}/{sc}_{m}.png'); np.save(f'{a.out}/{sc}_{m}.npy', r.astype('f2'))
            else:   # motion: the eye still, time running; the frame-to-frame change beside the reference's own
                V = []
                for k in range(a.frames):
                    r = B.render(sc, m, t=3.+k/a.fps, spp=a.spp, frame=k); V.append(tone(r, a.ev)); Image.fromarray(V[-1]).save(f'{a.out}/{sc}_{m}_{k:04d}.png')
                f = np.stack([v[:, :, 1] for v in V]).astype('f4'); lit = f.mean(0) > f.min()+4; d = np.abs(np.diff(f, axis=0))
                fl = np.abs(f[1:-1]-.5*(f[:-2]+f[2:]))        # what comes and goes within one frame
                print(sc, m, 'region means', np.round(f[:8].mean((1, 2)), 2), '|next-this| lit', d[:, lit].mean().round(2), 'one-frame flashes', fl[:, lit].mean().round(2), 'p99', np.percentile(fl[:, lit], 99).round(1))
            print(sc, m, 'mean', r.mean().round(5), 'max', r.max().round(2), f'{time.time()-t0:.1f}s', flush=True)
