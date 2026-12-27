#version 450
// A piece of a launch's trail (SatelliteSimPhonePlumes.cpp): a round column between two ends of their own radius, whose optical depth
// along the ray has a closed form. Neighbours share their ends, and the parts of the ray they take add up to one: no
// beads. All pieces are added; phone_plume_lay.frag lays the sum over the picture.
// A piece wider than high is round in a space stretched along its up: the ray is stretched alike.
// Out: 0 rgb the light x the optical depth, a the optical depth; 1 r the share of the sky in front x it, g the distance x it (100 km).
#include "phone_plume.glsl"
layout(location = 0) in vec3 vDir;
layout(location = 1) flat in int vPiece;
layout(location = 0) out vec4 outLight;
layout(location = 1) out vec2 outMore;
layout(set = 0, binding = 1) uniform sampler2D sceneDepthTex;   // m to the first surface, 1e30 sky
layout(set = 0, binding = 2) uniform sampler2D billowTex;       // rounded lumps, mean 0.5, the same on opposite edges

float erfA(float x)
{
    float x2 = x * x;
    return sign(x) * sqrt(max(1.0 - exp(-x2 * (1.2732395 + 0.147 * x2) / (1.0 + 0.147 * x2)), 0.0));
}

void main()
{
    vec4  P0 = pieces[vPiece].p0, P1 = pieces[vPiece].p1, k = pieces[vPiece].k, b = pieces[vPiece].b, h = pieces[vPiece].h;
    vec4  fl = pieces[vPiece].flat_;
    vec3  dir = normalize(vDir);
    dir += fl.xyz * ((fl.w - 1.0) * dot(dir, fl.xyz));
    float str = length(dir);
    dir /= str;
    float T = texelFetch(sceneDepthTex, ivec2(gl_FragCoord.xy * pc.size.zw), 0).r * str;
    vec3  off, across;      // from the axis to the ray where they pass; along the ray, across the axis
    float t, u, s, sa, lam, part;
    vec2  uv;
    vec3  ax = vec3(0.0, 0.0, 1.0);
    bool  puff = b.w < 0.0;
    if (puff) {
        t = dot(P0.xyz, dir);
        s = P0.w, u = 0.0, sa = 1.0, part = 1.0;
        off = dir * t - P0.xyz;
        across = dir;
    } else {
        vec3  d = P1.xyz - P0.xyz;
        float L = length(d);
        ax = d / L;
        float ca = dot(dir, ax), s2 = max(1.0 - ca * ca, 1e-4), p0a = dot(P0.xyz, ax);
        t = (dot(P0.xyz, dir) - ca * p0a) / s2;
        float x = t * ca - p0a;                     // along the axis where they pass
        u = clamp(x / L, 0.0, 1.0);
        s = mix(P0.w, P1.w, u);
        sa = sqrt(s2);
        off = dir * t - (P0.xyz + ax * x);
        across = (dir - ax * ca) / sa;
        // What of a line of round Gaussians from end to end the ray gets: as wide past its ends as across it.
        float e = sa / (1.41421 * s);
        part = 0.5 * (erfA((L - x) * e) + erfA(x * e));
    }
    float rho = length(off) / s;
    if (rho > 4.6 || part < 1e-4) discard;

    // Billows: read on the side toward the eye, round the axis and along the trail as it was laid, at two sizes that follow its radius.
    float bil = puff ? h.z : mix(h.z, h.w, u) * smoothstep(0.3, 0.8, sa), n = 0.5;   // (end-on the lumps along it would only be stripes)
    float R = 1.35, dep = sqrt(max(R * R - rho * rho, 0.0));
    vec3  front = off / s - across * dep;           // that side's point (radii from the axis)
    if (bil > 0.01) {
        if (puff) {
            vec3 q = front * 0.17 + k.z * vec3(3.7, 5.1, 7.3);
            float wx = dir.x * dir.x, wy = dir.y * dir.y, wz = dir.z * dir.z;
            n = textureLod(billowTex, q.yz, 0.0).r * wx + textureLod(billowTex, q.xz, 0.0).r * wy + textureLod(billowTex, q.xy, 0.0).r * wz;
        } else {
            float ph = atan(dot(front, cross(ax, b.xyz)), dot(front, b.xyz)) * 0.15915494;
            float lv = log2(max(s, 1.0)), fl = floor(lv), al = mix(k.z, k.w, u) / (8.5 * exp2(fl));
            n = mix(textureLod(billowTex, vec2(al, ph), 0.0).r, textureLod(billowTex, vec2(al * 0.5 + 0.37, ph), 0.0).r, lv - fl);
        }
        rho *= 1.0 + bil * 0.9 * (0.5 - n);         // its outline
    }
    float prof = exp(-0.5 * rho * rho);
    float hol = puff ? 0.0 : mix(h.x, h.y, u);
    if (hol > 0.01) {                               // gas that runs outward all at one speed: a shell, bright where it is seen edge-on
        float q = rho * (1.0 / 1.6);
        prof = mix(prof, 1.25 * (1.0 - smoothstep(0.86, 1.14, q)) * (0.42 + 0.95 * smoothstep(0.4, 1.0, q)), hol);
        float st = mix(pieces[vPiece].q1.z, pieces[vPiece].q1.w, u);
        if (st > 0.01 && b.w > 0.5) {               // where the engines' plumes meet: sheets, seen on the near and the far side
            vec3  c2 = cross(ax, b.xyz), o = off / s;
            float dp = sqrt(max(1.21 - rho * rho, 0.0));
            vec3  f0 = o - across * dp, f1 = o + across * dp;
            float a0 = cos(0.5 * b.w * atan(dot(f0, c2), dot(f0, b.xyz))), a1 = cos(0.5 * b.w * atan(dot(f1, c2), dot(f1, b.xyz)));
            a0 *= a0, a1 *= a1, a0 *= a0 * a0, a1 *= a1 * a1; // (^6: a mean of 0.31)
            prof *= mix(1.0, 0.45 + 0.9 * (a0 + a1), st);
        }
    }
    float mid = puff ? k.x / (6.2831853 * s * s) : mix(k.x, k.y, u) / (2.5066283 * s * sa);   // through the middle
    float tau = mid * prof * part;
    float cut = 0.7071 * sa / s;
    tau *= (0.5 + 0.5 * erfA((T - t) * cut)) * (0.5 + 0.5 * erfA(t * cut));   // up to the ground, from the eye on
    tau *= fl.w / str;
    tau *= mix(1.0, max(1.0 + 2.2 * (n - 0.5) * bil, 0.1), min(bil, 1.0));
    if (!(tau > 1e-6)) discard;
    tau = min(tau, 60.0);

    // Its own shadow: toward the Sun bright, away from it dark, the more the thicker it is.
    float thick = 1.0 - exp(-0.6 * mid);
    float face = dot(front / R, pc.sun.xyz) + (n - 0.5) * 1.6 * bil;
    float shade = mix(1.0, 0.28 + 0.72 * smoothstep(-0.7, 0.9, face), thick);
    float x = 1.8 * tau, ms = 0.075 * (1.0 - exp(-0.6 * x)) + 0.17 * (1.0 - exp(-0.25 * x * x));
    vec4  c = mix(pieces[vPiece].c0, pieces[vPiece].c1, u), i = mix(pieces[vPiece].i0, pieces[vPiece].i1, u);
    vec3  light = c.rgb * ((1.0 + ms * c.w) * shade) + i.rgb * ((0.0795775 + ms) * mix(shade, 1.0, 0.5));
    float at = (T < 2.0e7 ? 0.9 * min(max(t, 0.0), T) : max(t, 0.0)) / str;
    outLight = vec4(min(light * tau, vec3(3.0e4)), tau);
    outMore = vec2(i.w * tau, min(at * 1e-5, 500.0) * tau);
}
