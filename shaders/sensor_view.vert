#version 450
// Photo mode's viewfinder: a fullscreen triangle (sensor_view.frag letterboxes the sensor inside it).
void main()
{
    vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
