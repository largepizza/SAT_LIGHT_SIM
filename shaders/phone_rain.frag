#version 450
// A phone's rain: one streak (phone_rain.vert), over the finished picture (blend: colour + (1 - alpha) x what is there).
layout(location = 0) in vec2 vLocal;
layout(location = 1) flat in vec4 vColor;
layout(location = 2) flat in vec2 vSeg;
layout(location = 0) out vec4 outColour;
void main()
{
    float d = length(vec2(vLocal.x - clamp(vLocal.x, 0.0, vSeg.x), vLocal.y));
    float a = vColor.a * clamp(0.5 * vSeg.y + 0.5 - d, 0.0, 1.0);
    if (a < 2e-3) discard;
    outColour = vec4(vColor.rgb * a, a);
}
