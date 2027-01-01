// CONGESTUS STORMS (clouds_v2.storm_model 2; docs/subsystems/weather.md "Congestus storms"). Every storm -- single cells, lines,
// complexes, the map's own storm regions, the cells under a hurricane's shield -- is ONE surface of growing cumulus towers, made by a
// formula from a smooth strength field (cloud_v2_stormmap.comp) and kept in a map round the eye: six nested levels, the finest with
// voxels of 150 m, each twice as wide as the last. The march reads the map once per sample, whatever the number of storms there.
//
// Two images, in the two bindings after the recorded storms':
//   the margin (R8, metres to the surface on cv2_stormvol.glsl's curve): kCgSlots slots of kCgNX x kCgNX columns x kCgNZ heights over
//   the storm's base; the column's own numbers (RGBA16): x its top over the base, y the base, z the rain core, w how near a large tower's foot is (0 no storm).
// Which slot holds which level, and where it stands: cv2Cells[kCgLevelAt + level].o (centre, map frame; half its width, m), .e (its x axis; the
// slot, < 0 none). A level is baked into the spare slot and then swapped in (SatelliteSimStormMap.cpp), so nothing half done is read.
#ifndef CV2_STORMMAP_GLSL
#define CV2_STORMMAP_GLSL

// (= SatelliteSimStormMap.cpp kCg*)
const int   kCgNX = 512, kCgNZ = 64, kCgLevels = 6, kCgSlots = 7;
const float kCgDz = 240.0, kCgZ0 = -480.0;       // m a slice; the lowest slice's floor under the base
const float kCgReach = 1200.0;                   // how far (m) from the surface the lobes may stand (cv2FieldLow's lobeB)
const float kCgTopM = 16000.0;                   // m at a stored top of 1
const float kCgBaseLo = -500.0, kCgBaseM = 9000.0;   // the stored base: from, range (m above the sea)

// The levels' records are the cells' last ones (SatelliteSimWeather.cpp keeps the towers out of them).
#define kCgLevelAt (int(kCv2StormMaxTowers) - kCgLevels)

#ifdef CV2_STORMVOL_BINDING
layout(set = 0, binding = CV2_STORMVOL_BINDING + 2) uniform sampler3D cv2CgM;
layout(set = 0, binding = CV2_STORMVOL_BINDING + 3) uniform sampler3D cv2CgV;
// The storms at a map-frame direction and height: m the margin (m; -4000 none), bt their base above the sea and top over it (m),
// rain their rain core, prox the lead-in of the cumulus round them, give where a mid or high sheet makes way.
void cv2CongWalk(vec3 wd, float h, float fpM, out float m, out vec2 bt, out float rain, out float prox, out float give)
{
    float mA = 0.0, wL = 1.0;
    vec4  iA = vec4(0.0);
    // (A level whose voxel is far under the footprint is passed over.)
    [[dont_unroll]] for (int L = clamp(int(log2(max(fpM, 1.0) * (1.0 / 600.0)) + 1.0), 0, kCgLevels - 1); L < kCgLevels; ++L) {
        vec4 o = cv2Cells[kCgLevelAt + L].o, e = cv2Cells[kCgLevelAt + L].e;
        vec2 p = vec2(dot(wd, e.xyz), dot(wd, cross(o.xyz, e.xyz))) * (R_EARTH / o.w);
        float a = max(abs(p.x), abs(p.y));
        if (e.w < 0.0 || a >= 0.97 || dot(wd, o.xyz) < 0.5) continue;
        float w = wL * (1.0 - smoothstep(0.82, 0.97, a));
        p = p * 0.5 + 0.5;
        vec4  i  = textureLod(cv2CgV, vec3(p, (e.w + 0.5) * (1.0 / float(kCgSlots))), 0.0);
        float hb = h - (kCgBaseLo + i.y * kCgBaseM), tp = i.x * kCgTopM;
        float mL = -4000.0;
        if (i.w > 0.0) {
            mL = tp - hb;                                // (over its top by more than the surface's reach: no read)
            if (mL > -kCgReach - 200.0) {
                float s = clamp((hb - kCgZ0) * (1.0 / kCgDz), 0.5, float(kCgNZ) - 0.5);
                float t = clamp(textureLod(cv2CgM, vec3(p, (e.w * float(kCgNZ) + s) * (1.0 / float(kCgNZ * kCgSlots))), 0.0).r * 2.0 - 1.0, -0.87, 0.87);
                mL = kCv2VolKM * t / (1.0 - abs(t));
            }
        }
        mA += w * mL; iA += w * i;
        wL -= w;
        if (wL < 0.002) break;
    }
    m    = mA - 4000.0 * wL;
    iA  /= max(1.0 - wL, 1e-3);
    bt   = vec2(kCgBaseLo + iA.y * kCgBaseM, iA.x * kCgTopM);
    rain = iA.z * (1.0 - wL);
    prox = smoothstep(0.05, 0.45, iA.w) * (1.0 - wL);
    give = smoothstep(-900.0, -200.0, m);
}

// The march's per-ray test for storms (cv2_storms.glsl) asks the map, which also holds the storms no tower stands for.
bool cv2CongNear(vec3 wd)
{
    if (!CV2_STORM_M) return cv2StormsNear(wd);
    [[dont_unroll]] for (int L = 1; L < kCgLevels; ++L) {
        vec4 o = cv2Cells[kCgLevelAt + L].o, e = cv2Cells[kCgLevelAt + L].e;
        vec2 p = vec2(dot(wd, e.xyz), dot(wd, cross(o.xyz, e.xyz))) * (R_EARTH / o.w);
        if (e.w < 0.0 || max(abs(p.x), abs(p.y)) >= 0.97 || dot(wd, o.xyz) < 0.5) continue;
        if (textureLod(cv2CgV, vec3(p * 0.5 + 0.5, (e.w + 0.5) * (1.0 / float(kCgSlots))), 0.0).w > 0.0) return true;
        break;
    }
    return cv2StormsNear(wd);
}
#define cv2StormsNear cv2CongNear
#endif
#endif
