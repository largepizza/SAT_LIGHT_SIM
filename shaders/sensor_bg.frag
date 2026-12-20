#version 450
layout(location = 0) in vec3 vE;
layout(location = 0) out vec4 outE;
void main()
{
    outE = vec4(vE, 0.0);
}
