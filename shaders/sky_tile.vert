#version 450
// Phase 2 + Phase 6: Position-only vertex shader for stamping 32x32 stencil tiles (SKY_ONLY=0, OCEAN_ONLY=1,
// TERRAIN_ONLY=2) in double-rate stencil-only mode before the 4 fullscreen-triangle sky bucket passes.

struct DrawCmd {
    uint vertexCount;
    uint instanceCount;
    uint firstVertex;
    uint firstInstance;
};

layout(std430, set = 0, binding = 0) readonly buffer SkyTileRead {
    DrawCmd stampCmds[3];
    DrawCmd fsCmds[4];
    uvec4   info;       // x = targetW, y = targetH, z = tilesX, w = tileStride
    uint    tiles[];
};

const vec2 kQuad[6] = vec2[6](
    vec2(0.0, 0.0), vec2(1.0, 0.0), vec2(0.0, 1.0),
    vec2(1.0, 0.0), vec2(1.0, 1.0), vec2(0.0, 1.0)
);

void main()
{
    uint packed = tiles[gl_InstanceIndex];
    uint tx = packed & 0xFFFFu;
    uint ty = packed >> 16u;

    vec2 screen = max(vec2(info.xy), vec2(1.0));
    vec2 p0 = vec2(tx * 32u, ty * 32u);
    vec2 p1 = min(p0 + vec2(32.0), screen);
    vec2 uv = mix(p0, p1, kQuad[gl_VertexIndex]) / screen;
    vec2 ndc = uv * 2.0 - 1.0;
    gl_Position = vec4(ndc, 0.5, 1.0);
}
