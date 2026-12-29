// phone_storms.glsl — a phone's thunderstorms as solids: towers, their anvils, rain and lightning (web/MOBILE.md "The storms";
// SatelliteSimPhoneStorms.cpp). They are the simulation's own (wx::Tower, wx::Shield, as clouds_v2 draws them), the kPstMax largest in view of
// each, in ENU from the sea level under the eye. Needs phone_cloud_map.glsl before it, and PST_SET / PST_B0.
#ifndef PHONE_STORMS_GLSL
#define PHONE_STORMS_GLSL
const int kPstMax = 16, kPstFlash = 4;
layout(std140, set = PST_SET, binding = PST_B0) uniform PhoneStorms {
    ivec4 n;             // x towers, y anvils, z flashes
    vec4  rect;          // the texels of the march they can be in: x0, y0, x1, y1
    vec4  k;             // x a tower's extinction (1/m), y an anvil's, z the rain's, w the highest top (m)
    vec4  light;         // x how bright a flash is on the screen
    vec4  ta[kPstMax];   // a tower: xyz its axis' foot at sea level, w its radius (m)
    vec4  tb[kPstMax];   // xyz up there, w its base (m)
    vec4  tc[kPstMax];   // xyz downwind (level), w its top (m)
    vec4  td[kPstMax];   // x how far its head flares (0..1), y the head's radius (m), z how far the head is blown (m), w the radius of a sphere round it all
    vec4  te[kPstMax];   // x the rain below it (0..1), y its share (fades in and out), z a sphere's height, w free
    vec4  sa[kPstMax];   // an anvil, a capsule laid flat: xyz its first end at sea level, w the radius there (m)
    vec4  sb[kPstMax];   // xyz from there to the other end (level), w the radius there
    vec4  sc[kPstMax];   // xyz up, w its top (m)
    vec4  sd[kPstMax];   // x its thickness (m), y its density, z its age (0..1), w a cyclone's eye (m)
    vec4  fl[kPstFlash]; // a flash: xyz where, w how bright
} pst;

#ifdef PST_FAR
float gPstOver = 0.0;   // how far p stands straight over the round of its top
#endif
// The margin of tower i at p (m, over 0 = inside), without its lobes. zeta: the height in it, 0 base .. 1 top; lat: how far outside its side.
float pstTower(int i, vec3 p, out float zeta, out float lat)
{
    vec4  a = pst.ta[i], b = pst.tb[i], c = pst.tc[i], d = pst.td[i];
    vec3  q = p - a.xyz;
    float z = dot(q, b.xyz);
    vec3  o = q - b.xyz * z;
    float hb = z + dot(o, o) * (0.5 / kPclR) - b.w, H = c.w - b.w;
    zeta = hb / H;
    float s = smoothstep(0.55, 1.0, zeta);
    o -= c.xyz * (d.z * s * d.x + 0.04 * clamp(hb, 0.0, H));
    float r = mix(a.w * mix(1.0, 0.93, smoothstep(0.03, 0.5, zeta)), d.y, smoothstep(0.6, 0.94, zeta) * d.x);
    // (none is round from over it: two and three bulges round its axis, its own, and its top lower toward them)
    float l = length(o), A = pst.te[i].w, B = 1.0 - 2.0 * abs(A);
    vec2  g = vec2(dot(o, c.xyz), dot(o, cross(b.xyz, c.xyz))) / max(l, 1.0);
    r *= 1.0 + 0.2 * ((g.x * g.x - g.y * g.y) * A + 2.0 * g.x * g.y * B + 0.8 * (g.x * (4.0 * g.x * g.x - 3.0) * (1.0 - 2.0 * B * B) + g.y * (3.0 - 4.0 * g.y * g.y) * A));
    float up = H - 0.16 * H * min(l * l / (r * r), 1.0);
    float rnd = min(3500.0, 0.5 * H), zh = clamp((hb - up + rnd) / rnd, 0.0, 1.0);
#ifdef PST_FAR
    lat = l - r;                                                // (from over it: without the round of its top, a walk that took that for the way to its side ran past it)
    {
        float f = 0.3 * d.x, x = clamp((l / max(r, 1.0) - f) / (1.0 - f), 0.0, 1.0);
        gPstOver = hb - (up - rnd + rnd * sqrt(1.0 - x * x));
    }
#endif
    r *= mix(sqrt(max(1.0 - zh * zh, 0.0)), 1.0, 0.3 * d.x);   // (one that reaches its anvil is flatter on top)
#ifndef PST_FAR
    lat = l - r;                                                // (level past the round of its top the way to its side is that to the round: a walk that took the other for it stood still there)
#endif
    return min(r - l, min(hb, up - hb));
}
// Anvil i at p: x 0..1 how much of it (its frayed outline: fray is 1 on average), y the height over its underside (0..1), z how far beside it (m), w its underside (m).
vec4 pstAnvil(int i, vec3 p, float fray, out float h)
{
    vec4  a = pst.sa[i], b = pst.sb[i], c = pst.sc[i], d = pst.sd[i];
    vec3  q = p - a.xyz;
    float z = dot(q, c.xyz);
    vec3  o = q - c.xyz * z;
    h = z + dot(o, o) * (0.5 / kPclR);
    float s = clamp(dot(o, b.xyz) / max(dot(b.xyz, b.xyz), 1.0), 0.0, 1.0), r = mix(a.w, b.w, s), l = length(o - b.xyz * s);
    float u = 1.0 - smoothstep(0.3, 1.2, l / r * max(fray, 0.8));
    u *= d.w > 0.0 ? smoothstep(0.6 * d.w, 1.2 * d.w, l) : 1.0;
    float t = d.x * mix(0.25, 1.0, u * u);
    return vec4(u, (h - (c.w - t)) / t, l - 1.5 * r, c.w - t);
}
// How far p stands under a tower's foot, 0..1: there the sky's light and the open country's are gone too, not the Sun's alone.
float pstUnder(vec3 p)
{
    float u = 0.0;
    for (int i = 0; i < pst.n.x; ++i) {
        vec3  q = p - pst.ta[i].xyz;
        float z = dot(q, pst.tb[i].xyz);
        u = max(u, (1.0 - smoothstep(0.75, 1.4, length(q - pst.tb[i].xyz * z) / pst.ta[i].w)) * (1.0 - smoothstep(0.0, 1500.0, z - pst.tb[i].w)) * pst.te[i].y);
    }
    return u;
}
// How deep the storms stand in the light's way from p toward dir (optical depth), without their lobes.
float pstShade(vec3 p, vec3 dir)
{
    float od = 0.0, vz = max(dir.z, 0.06), z, l, h;
    for (int i = 0; i < pst.n.x; ++i) {
        float h0 = max(pst.tb[i].w - p.z, 0.0) / vz, h1 = max(pst.tc[i].w - p.z, 0.0) / vz, R = pst.td[i].w + 3500.0;
        if (h1 <= 0.0) continue;
        vec3  c = p - (pst.ta[i].xyz + pst.tb[i].xyz * pst.te[i].z + pst.tc[i].xyz * (0.5 * pst.td[i].z)), s0 = dir * mix(h0, h1, 0.2), s1 = dir * mix(h0, h1, 0.65);
        if (dot(c + s0, c + s0) < R * R) od += smoothstep(-3500.0, 4000.0, pstTower(i, p + s0, z, l)) * 8.0 * pst.te[i].y;
        if (dot(c + s1, c + s1) < R * R) od += smoothstep(-3500.0, 4000.0, pstTower(i, p + s1, z, l)) * 8.0 * pst.te[i].y;
    }
    for (int i = 0; i < pst.n.y; ++i) {
        vec4 s = pstAnvil(i, p + dir * (max(pst.sc[i].w - 0.5 * pst.sd[i].x - p.z, 0.0) / vz), 1.0, h);
        od += p.z < pst.sc[i].w ? s.x * s.x * pst.k.y * pst.sd[i].x * pst.sd[i].y / max(vz, 0.2) : 0.0;
    }
    return od;
}
// The lightning's light at p.
float pstFlash(vec3 p)
{
    float g = 0.0;
    for (int i = 0; i < pst.n.z; ++i) {
        float d = length(p - pst.fl[i].xyz);
        g += pst.fl[i].w * (exp(-d * (1.0 / 2400.0)) + 0.2 * exp(-d * (1.0 / 9000.0)));
    }
    return g;
}
#endif
