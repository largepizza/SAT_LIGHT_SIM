#version 450

// Orbit lines (see orbit_line.vert). Alpha-blended; hidden per pixel by the nearer of the terrain / sea surface and
// an opaque cloud. Bound to the star draw's descriptor set (starDescLayout): only the two images below are read.

layout(location = 0) in vec4 fragColor;
layout(location = 1) in vec3 fragCam;

layout(location = 0) out vec4 outColor;

layout(set = 0, binding = 2) uniform sampler2D cloudTargetA;  // a = distance to >= 90%-opaque cloud (< 0: none)
layout(set = 0, binding = 4) uniform sampler2D sceneDepthTex; // metres to the first surface (1e30 = sky)

layout(push_constant) uniform PC {
    mat4 camFromEci;
    vec4 obsEci;
    vec4 proj;        // zw = the target's size (px)
    vec4 misc;        // y = opacity, z = fade start (m), w = fade end (m; 0 = no fade)
} pc;

void main() {
    float dist = length(fragCam);
    vec2  uv   = gl_FragCoord.xy / pc.proj.zw;
    if (texture(sceneDepthTex, uv).r < dist)
        discard;
    float tCloud = texture(cloudTargetA, uv).a;
    if (tCloud >= 0.0 && tCloud < dist)
        discard;
    float a = fragColor.a * pc.misc.y;
    // The far side of a ring seen from orbit fades a little with distance, so the near arc reads in front.
    if (pc.misc.w > 0.0)
        a *= mix(1.0, 0.45, smoothstep(pc.misc.z, pc.misc.w, dist));
    outColor = vec4(fragColor.rgb * a, a);
}
