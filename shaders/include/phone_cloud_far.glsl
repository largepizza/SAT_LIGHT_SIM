// phone_cloud_far.glsl — what the flat clouds and the flat storms from high up share (phone_cloud_far.frag, phone_storm_far.frag). The march's own
// numbers (phone_cloud_march.comp: keep in step). Needs potato_sky.glsl, phone_cloud_map.glsl, lutTex, potatoTex, sky_agx.glsl.
vec3  lutMu(int row, float mu) { return textureLod(lutTex, vec2(potatoUOfMu(mu), (float(row) + 0.5) / 32.0), 0.0).rgb; }
vec3  lutPh(float cosK, float od) { return textureLod(lutTex, vec2((potatoVOfCos(cosK) * 63.0 + 0.5) / 64.0, (8.5 + 23.0 * sqrt(clamp(od, 0.0, 40.0) / 40.0)) / 32.0), 0.0).rgb; }
vec4  tab(int row0, int n, float u, float v) { return textureLod(potatoTex, vec2(u, (float(row0) + 0.5 + v * float(n - 1)) / float(kPotatoH)), 0.0); }
vec3  inClouds(vec3 q) { return vec3(dot(pcl.shp[0].xyz, q), dot(pcl.shp[1].xyz, q), dot(pcl.shp[2].xyz, q)); }
float airMean(float h0, float h1, float H)
{
    float a = max(h0, 0.0) / H, b = max(h1, 0.0) / H, d = b - a;
    if (abs(d) < 0.01) return exp(-0.5 * (a + b));
    return (exp(-a) - exp(-b)) / d;
}
vec3 airT(float t, float h) { return exp(-t * (pcl.beta.rgb * airMean(pcl.eye.x, h, 8000.0) + vec3(1.1 * pcl.beta.w * airMean(pcl.eye.x, h, 1200.0)))); }
// Where a ray from over it first meets the sphere h over the sea (m; -1: never). bz: the eye's radius x dir.z.
float shell(float bz, float eyeH, float h)
{
    float c = (eyeH - h) * (2.0 * kPclR + eyeH + h), d = bz * bz - c;
    return bz < 0.0 && d > 0.0 && c > 0.0 ? c / (-bz + sqrt(d)) : -1.0;
}
// The clouds give way by night, place by place: the glow in the air and the aurora stand before them and are in the background already, and with the
// Sun gone nothing is left of a cloud but its cover. (The march's clouds do the same past 25 km.)
float byNight(float muS) { return smoothstep(-0.13, -0.06, muS); }
// The Sun on the high clouds: its last rays there pass low over other land, through the air and the clouds of it, and go over 150 km, not at one line.
vec3  sunHigh(float muS) { return lutMu(1, muS) * smoothstep(-0.053, -0.028, muS); }
// The air's own light before something far off: the sky's rows over the limb, the ground's haze under it.
vec3 hazeAt(vec3 dir)
{
    vec2  sH = potatoSunAz(pcl.sun.xyz);
    float uA = potatoUOfAz(vec2(dot(dir.xy, sH), sH.x * dir.y - sH.y * dir.x));
    float hA = pcl.eye.w, limbZ = -sqrt(hA * (2.0 * kPclR + hA)) / (kPclR + hA);
    if (dir.z > limbZ) {
        float zTop = potatoSkyTop(hA, limbZ, R_ATMOS);
        vec3  s = tab(0, kPotatoSkyN, uA, potatoVOfAB(max(dir.z - limbZ, 0.0), zTop - dir.z)).rgb;
        return s * s;                                                                      // (the sky's rows hold roots)
    }
    float b = (kPclR + pcl.eye.x) * dir.z, d = max(b * b - pcl.eye.x * (2.0 * kPclR + pcl.eye.x), 0.0);
    float tHor = sqrt(hA * (2.0 * kPclR + hA)), tG = clamp(hA * (2.0 * kPclR + hA) / max(-b + sqrt(d), 1.0), hA, tHor * 0.9999);
    float v = potatoVOfAB(tG - hA, tHor - tG);
    vec3  G = tab(kPotatoRowG, kPotatoGndN, uA, v).rgb;
    vec3  shape = tab(kPotatoRowL + 2, 1, potatoUOfMu(potatoAirMu(dir, hA, normalize(pcl.sun.xyz))), 0.0).rgb;   // (the A block is stored over it)
    return skyAgX(tab(kPotatoRowA, kPotatoGndN, uA, v).rgb * shape / max(vec3(1.0) - G, vec3(0.02)));
}
