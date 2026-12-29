// phone_cloud_map.glsl — a phone's clouds: the maps round the eye and how a point finds its texel (web/MOBILE.md "The clouds").
// Five square levels (kPclLevels) of kPclN x kPclN texels, each 4x coarser than the one before (128 m .. 32 km), laid flat about a
// point near the eye by Lambert's equal-area projection in the frame that drifts with the weather map, so they stand still in the
// clouds and are baked again only when the eye or the weather has moved on.
//   pclCol   x how far the column's widest point is inside the cloud's edge (the desktop's coverage units, < 0 clear), y the base over the sea (km),
//            z the cloud's height there (km), w how convective (0 sheet .. 1 cumulus)
//   pclLight what comes through toward the Sun (by night the Moon), e^(-od / kPclOd), at 0, 1/3, 2/3 and 1 of the column's own height (pclTop)
//   pclUp    x / y what the middle and the high layer let through straight up, z the city's light below, w what the thin wisps at 2 km let through
// Needs PCL_SET, PCL_B0 (the first of its bindings: uniform, pclCol, pclLight, pclUp). PCL_NO_UP: without pclLight and pclUp; PCL_UBO_ONLY: the
// numbers alone.
#ifndef PHONE_CLOUD_MAP_GLSL
#define PHONE_CLOUD_MAP_GLSL
const int   kPclLevels = 6;
const float kPclN      = 512.0;
const float kPclR      = 6371000.0;
const float kPclOd     = 10.0;
const float kPclSharp  = 0.4;   // a coarse level's fields are read this much finer than its texels

layout(std140, set = PCL_SET, binding = PCL_B0) uniform PhoneClouds {
    vec4 lx[6], ly[6], lz[6];   // ENU at the eye -> a level's frame (rows); w: the window's middle x, y (m), 1 / its width (1/m)
    vec4 eye;                   // x its height over the sea (m), y the finest level in use, z the pixel (rad, the resolved picture's), w the eye's height for the air
    vec4 camX, camY, camZ;      // the ray of (x, y) in -1..1: x camX + y camY + camZ (ENU); camX.w / camY.w the frame's number / 1 = no history
    vec4 prevX, prevY, prevZ;   // a point from the eye (ENU, m) -> last frame's x, y (-1..1, times -z) and depth
    vec4 key;                   // the light's direction (ENU), w 1 = the Sun
    vec4 sun, moon;             // directions (ENU), sun.w its sine of elevation, moon.w the Moon's lit share
    vec4 shp[3];                // ENU at the eye -> the clouds' frame (rows)
    vec4 size;                  // xy the march's picture, zw the resolved one's
    vec4 jit;                   // xy the 2x2 cell marched this frame, z the ground's shadow, w the clouds' share (fades in)
    vec4 beta;                  // the air's scattering at the sea (1/m): rgb molecules, w dust
    vec4 lay[6];                // x the image layer a level is in now (one more is being baked)
    vec4 fx, fy, fz;            // a level's new map while it fades in: as lx, ly, lz
    vec4 fade;                  // x that level, y its image layer, z the new map's share (0 none); w how far the standing view turned since the last frame (texels of the joined picture)
    vec4 look;                  // x extinction (1/m) of a sheet, y of a cumulus; z not 0: the view stands (by how much the exposure rose since the last frame); w which of its texels the march takes (pclMarchedX)
} pcl;
// While the view moves, and once it stands, the march takes every fourth of its texels, the rows shifted by two against each other: the first of them in the row y (look.w 1 .. 4; 0: all are taken).
int pclMarchedX(int y) { return (int(pcl.look.w + 0.5) - 1 + 2 * y) & 3; }
#ifndef PCL_UBO_ONLY
layout(set = PCL_SET, binding = PCL_B0 + 1) uniform sampler2DArray pclCol;
#endif
#ifndef PCL_NO_UP
layout(set = PCL_SET, binding = PCL_B0 + 2) uniform sampler2DArray pclLight;
layout(set = PCL_SET, binding = PCL_B0 + 3) uniform sampler2DArray pclUp;
#endif

float pclTexel(int l) { return l > 4 ? 50000.0 : 128.0 * float(1 << (2 * l)); }

// The point p (ENU, from the sea level under the eye) in a level's window: 0..1 inside it.
vec2 pclUV(vec3 p, vec4 lx, vec4 ly, vec4 lz)
{
    vec3  q = vec3(p.xy, kPclR + p.z);
    vec3  v = vec3(dot(lx.xyz, q), dot(ly.xyz, q), dot(lz.xyz, q)) * inversesqrt(dot(q, q));
    float s = kPclR * sqrt(2.0 / max(1.0 + v.z, 0.05));
    return (v.xy * s - vec2(lx.w, ly.w)) * lz.w + 0.5;
}
// How far inside its window a texel lies: over 0 = usable.
float pclInside(vec2 uv) { vec2 d = 0.496 - abs(uv - 0.5); return min(d.x, d.y); }

// The level for a footprint fp (m) at p and where it is there: uv, the image layer, the level; dith in 0..1 mixes neighbouring levels (over the outer 40% of a window, and
// between two footprints) and a level's old map with its new one. False: past the last level.
bool pclFind(vec3 p, float fp, float dith, out vec4 at)
{
    float lf = max(0.5 * log2(max(fp, 1.0) * (1.0 / 128.0)), pcl.eye.y);
    int   l  = int(min(lf + 0.35 + dith * 0.5, 4.0));
    at = vec4(0.0);
    for (int k = 0; k < kPclLevels; ++k) {
        if (l >= kPclLevels) return false;
        float ly = pcl.lay[l].x;
        vec4  rx = pcl.lx[l], ry = pcl.ly[l], rz = pcl.lz[l];
        if (l == int(pcl.fade.x) && fract(dith * 5.0 + 0.37) < pcl.fade.z) { rx = pcl.fx; ry = pcl.fy; rz = pcl.fz; ly = pcl.fade.y; }
        vec2  uv = pclUV(p, rx, ry, rz);
        float d  = pclInside(uv);
        if (d > (l == kPclLevels - 1 ? 0.0 : 0.2 * dith)) { at = vec4(uv, ly, float(l)); return true; }
        ++l;
    }
    return false;
}

// Height over the sea of a point p (ENU from the sea level under the eye).
float pclHeight(vec3 p)
{
    float h2 = dot(p.xy, p.xy), rz = kPclR + p.z;
    return (h2 + p.z * (2.0 * kPclR + p.z)) / (sqrt(h2 + rz * rz) + kPclR);
}

// A shallow cumulus is a flat heap ("pucks", cv2LowA's shK), told by its height.
float pclHeap(vec4 c) { return c.w * (1.0 - smoothstep(0.6, 1.0, c.z)); }
// How much margin a column loses with height (zeta: 0 its base .. 1 its top): a cumulus is widest at half its height and round on
// top, a sheet keeps its width and thins out upward (cv2LowA's reqC and gStrat).
float pclProf(vec4 c, float zeta)
{
    float s = pclHeap(c), m = mix(0.55, 0.12, s), v = max(zeta - m, 0.0) / (1.0 - m);
    return mix(1.2 * smoothstep(0.3, 1.0, zeta), mix(1.2, 0.5, s) * v * v, c.w);
}
// Where the column itself ends (a share of its height): over it only lobes stand. pclLight's four heights go from the base to there.
float pclTop(vec4 c)
{
    float s = pclHeap(c), m = mix(0.55, 0.12, s), x = max(c.x, 0.0);
    return clamp(mix(0.3 + 0.6 * sqrt(x * (1.0 / 1.2)), m + (1.0 - m) * sqrt(x / mix(1.2, 0.5, s)), c.w), 0.2, 1.1);
}
// The share of a footprint fp (m) that is cloud, where it holds many cells.
float pclShare(vec4 c, float fp)
{
    float s = 0.03 + 0.2 * smoothstep(0.0, 3.0, log2(max(fp, 1.0) * (1.0 / 250.0)));
    return clamp((c.x * 0.55 - 0.06) / (1.9 * s) + 0.4, 0.0, 1.0);
}

#ifndef PCL_UBO_ONLY
// THE SHARED QUESTION: what comes through the low clouds straight down to the point p (ENU from the sea level under the eye) from
// above: 1 = clear, 0 = thick. Two reads at most.
float phoneCloudAbove(vec3 p)
{
    vec4 at;
    if (!pclFind(p, 128.0, 0.0, at)) return 1.0;
    vec4  c  = textureLod(pclCol, at.xyz, 0.0);
    float h  = pclHeight(p), hi = 1000.0 * (c.y + c.z), lo = 1000.0 * c.y;
    float m  = clamp(1.5 * c.x, 0.0, 1.0) * clamp((hi - h) / max(hi - lo, 1.0), 0.0, 1.0);
    return mix(1.0, exp(-m * 1000.0 * c.z * mix(pcl.look.x, pcl.look.y, c.w)), pcl.jit.w);
}
#endif   // PCL_UBO_ONLY
#endif
