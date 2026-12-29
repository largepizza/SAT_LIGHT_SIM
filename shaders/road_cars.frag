#version 450
// The lights of a car (road_cars.vert), through the sky's own curve; laid over the picture as light over light (1 - (1 - a)(1 - b)).
layout(push_constant) uniform PC {
    mat4 skyView;
    vec4 proj, obs, tone, look;
} pc;
#define cv2 pc
#include "sky_agx.glsl"
layout(location = 0) in vec2 vAt;
layout(location = 1) flat in vec4 vShape;
layout(location = 2) flat in vec3 vLight;
layout(location = 0) out vec4 outColor;

float erfA(float x)
{
    float x2 = x * x;
    return sign(x) * sqrt(max(1.0 - exp(-x2 * (1.2732395 + 0.147 * x2) / (1.0 + 0.147 * x2)), 0.0));
}
void main()
{
    float len = vShape.x, x = vAt.x, y = vAt.y, k = 0.5 / (vShape.y * vShape.y), a;
    if (vShape.w < 0.5) {
        float p = x * x + y * y, q = (x - len) * (x - len) + y * y, h = k * 0.2;
        a = exp(-k * p) + exp(-k * q) + 0.04 * (exp(-h * p) + exp(-h * q));
    }
    else {
        float u = clamp(x / max(len, 1e-3), 0.0, 1.0), s = mix(vShape.y, vShape.z, u), e = 0.70710678 / vShape.y;
        a = 0.5 * (erfA(clamp(x * e, -6.0, 6.0)) - erfA(clamp((x - len) * 0.70710678 / vShape.z, -6.0, 6.0))) * exp(-0.5 * y * y / (s * s));
        if (vShape.w > 1.5) a *= (1.0 - u) * (1.0 - 0.6 * u);
    }
    outColor = vec4(skyAgX(vLight * (a * pc.obs.w)), 0.0);
}
