#version 450
// ── water_points.vert — the images water_points.comp listed (sources mirrored in water, 2026-12-21) ──
struct WaterPoint { vec4 posPsf; vec4 color; };   // ndc xy, PSF sigma (px), peak | colour, the water's distance (m)
layout(std430, set = 1, binding = 4) readonly buffer WaterPoints { uint args[8]; WaterPoint pts[]; } wp;
layout(location = 0) flat out vec3 vColor;
layout(location = 1) flat out vec2 vPsf;      // sigma px, peak
layout(location = 2) flat out float vSize;
layout(location = 3) flat out float vRange;
void main() {
#ifdef PHONE_PIECES    // a phone's draw goes past the list's end (SatelliteSim::recordWaterPointsDraw): what stands there is an earlier frame's
    if (uint(gl_VertexIndex) >= wp.args[4]) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        gl_PointSize = vSize = 1.0;
        vColor = vec3(0.0);
        vPsf = vec2(1.0, 0.0);
        vRange = 0.0;
        return;
    }
#endif
    WaterPoint p = wp.pts[gl_VertexIndex];
    gl_Position  = vec4(p.posPsf.xy, 0.5, 1.0);
    vSize        = 2.0 * (3.0 * p.posPsf.z + 1.0);   // point_style.glsl pointSpriteSizePx
    gl_PointSize = vSize;
    vColor = p.color.rgb;
    vPsf   = p.posPsf.zw;
    vRange = p.color.w;
}
