#version 450
// Photo mode Live View background pass: converts liveSceneTex (RGBA32F radiance in u) into
// electrons per target pixel over the live exposure time, with cos^3(fieldAngle) vignetting.
layout(set = 0, binding = 0) uniform sampler2D uLiveScene;

layout(push_constant) uniform PC
{
    vec4 ePerU; // rgb = e-/targetPx at 1 u over live exposure time per band; a = darkE per targetPx
    vec4 geom;  // x = tanHalfFovX, y = tanHalfFovY, z = liveW, w = liveH
} pc;

layout(location = 0) out vec4 outE;

void main()
{
    ivec2 px = ivec2(gl_FragCoord.xy);
    vec2 uv = gl_FragCoord.xy / max(pc.geom.zw, vec2(1.0));
    vec2 ndc = uv * 2.0 - 1.0;
    float rx = ndc.x * pc.geom.x;
    float ry = ndc.y * pc.geom.y;
    float invC = inversesqrt(1.0 + rx * rx + ry * ry);
    float cos3 = invC * invC * invC;
    vec3 uRad = max(texelFetch(uLiveScene, px, 0).rgb, vec3(0.0));
    outE = vec4(uRad * pc.ePerU.rgb * cos3 + vec3(pc.ePerU.a), 0.0);
}
