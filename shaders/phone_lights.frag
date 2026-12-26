#version 450
// A phone's engine lights onto the picture: phone_lights.comp's texels, tonemapped as lightning.frag's (screen blend).
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 outColor;

layout(set = 0, binding = 0) uniform sampler2D lightTex;
layout(set = 0, binding = 1) uniform sampler2D sceneDepthTex;
layout(set = 0, binding = 2, r32f) uniform readonly image2D meshDistImg;

layout(push_constant) uniform PC {
    vec4 light;      // xyz the strongest light (view space, m), w its haze's core (m)
    vec2 tanHalf;    // of the view, across and up
    float rolloff;   // the sky's highlight roll-off
    float meshes;    // 1: models in this picture
} pc;

void main()
{
    vec4 c = texture(lightTex, uv);
    if (pc.meshes > 0.5) {
        // A model has its own share of the light (sat_mesh.frag): of this only the haze in front of it.
        ivec2 ms = imageSize(meshDistImg);
        float md = imageLoad(meshDistImg, min(ivec2(uv * vec2(ms)), ms - 1)).r;
        if (md > 0.0) {
            vec4 g = textureGather(sceneDepthTex, uv, 0), h = textureGather(lightTex, uv, 3);
            float ground = min(min(g.x, g.y), min(g.z, g.w));
            if (md < ground * 1.05 + 2.0) {
                // The texel's haze goes on to the ground behind it: the strongest light's share of it up to the model
                // (phone_lights.comp's integral).
                vec3  dir = normalize(vec3((uv * 2.0 - 1.0) * vec2(pc.tanHalf.x, -pc.tanHalf.y), -1.0));
                float t0 = dot(dir, pc.light.xyz), d = length(vec2(length(pc.light.xyz - dir * t0), pc.light.w)), a0 = atan(t0 / d);
                float part = (atan((md - t0) / d) + a0) / max(atan((min(ground, 4.0e5) - t0) / d) + a0, 1e-4);
                c.rgb *= min(min(h.x, h.y), min(h.z, h.w)) * clamp(part, 0.0, 1.0) / max(dot(c.rgb, vec3(0.2126, 0.7152, 0.0722)), 1e-6);
            }
        }
    }
    vec3 x = c.rgb;
    outColor = vec4(mix(vec3(1.0) - exp(-x), vec3(1.0) - 1.0 / (vec3(1.0) + x + 0.5 * x * x), pc.rolloff), 0.0);
}
