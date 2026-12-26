#version 450
// A place in the picture's pixels, from its top left.
layout(push_constant) uniform Push {
    vec2 size;
    uint kind;
    float opacity;
    vec4 color;
    vec4 m0;
    vec4 m1;
    vec4 g;
} pc;
layout(location = 0) in vec2 at;
void main() { gl_Position = vec4(at / pc.size * 2.0 - 1.0, 0.0, 1.0); }
