// ── glare_mesh.vert — glare sprites on satellite MESH glints (2026-09-24) ─────────────────────
// One point per glint glare_find.comp listed (drawn indirect on the list's own count), sized and
// weighted exactly as glare.vert does a sprite of the same effectFlare, so a satellite keeps its glare
// across the sprite → mesh hand-off, and on a large model the glare sits on the glint that makes it.
// The list's w field (the mesh's range from the camera) feeds the same proximity size scaling the
// sprite gets from its own rangeM (glare.glsl's glareNearScale) — glare_find.comp writes it.

// GLARE_GRID_SET (glare_mesh_scene.vert, the main view): its glints take their share of the spikes among
// every glaring source around them (glare.glsl's clusters); the viewer's own glare (glare_mesh.vert) has none.
#include "glare.glsl"
#define GLINT_LIST_BINDING 0
#define GLINT_LIST_ACCESS readonly
#include "glint_list.glsl"

layout(location = 0) out vec3  gColor;
layout(location = 1) out float gStrength;
layout(location = 2) out float gRadiusPx;
layout(location = 5) out vec2  gKeep;
layout(location = 6) out float gSrcRadPx;

void main()
{
    vec4 p = glints.glintPos[gl_VertexIndex];
    vec4 c = glints.glintColor[gl_VertexIndex];
    float b = glareLogB(p.z);
    float s = b - gpc.threshold;
    if (s <= 0.0 || gpc.gain <= 0.0) {
        gl_Position  = vec4(0.0, 0.0, 2.0, 1.0);
        gl_PointSize = 1.0;
        gColor = vec3(0.0);
        gStrength = 0.0;
        gRadiusPx = 0.0;
        gKeep = vec2(0.0);
        gSrcRadPx = 0.0;
        return;
    }
    // c.a packs floor(srcRadPx) + clamp(gainScale / 16.0, 1e-4, 0.999); 0.0 = legacy point glint (gainScale 1).
    float srcRad    = c.a > 0.0 ? floor(c.a) : 0.0;
    float gainScale = c.a > 0.0 ? fract(c.a) * 16.0 : 1.0;
    // Point-source radius from glareSizePx + proximity scale, floored by the bright face's own
    // screen extent so close-up panels and mirrors radiate glare cleanly past their silhouette.
    float rPoint = gpc.sizePx * (0.6 + s) * glareNearScale(p.w);
    float rExt   = srcRad > 0.0 ? srcRad * (1.6 + 0.35 * s) : 0.0;
    float radius = max(rPoint, rExt);
    gl_Position  = vec4(p.xy * 2.0 - 1.0, 0.5, 1.0);
    gl_PointSize = min(2.0 * radius, gpc.maxPointSize);
    gColor    = c.rgb;
    gStrength = s * gpc.gain * gainScale;
    gRadiusPx = gl_PointSize * 0.5;
    gSrcRadPx = srcRad;
#ifdef GLARE_GRID_SET
    gKeep = glareClusterKeep(p.xy * gpc.screenSizePx, glareClusterQ(s, 1.0), radius);
#else
    gKeep = vec2(1.0);
#endif
}
