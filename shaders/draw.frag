#version 450
// What a shape is filled with. It comes out premultiplied: the colour times how much of it
// there is.
layout(push_constant) uniform Push {
    vec2 size;      // of the picture
    uint kind;      // 0 a colour, 1 along a line, 2 round a point, 3 a picture, 4 a picture's
                    // alpha in one colour (text), 5 a layer, 6 a picture side by side,
                    // 7 a part of a picture
    float opacity;
    vec4 color;     // straight. 7: the part's first pixel's middle, and its last's
    vec4 m0;        // from the picture's pixels to the paint's own: x = dot(m0.xyz, (px, py, 1));
    vec4 m1;        // and y. m0.w: the gradient's row in the ramp
    vec4 g;         // 1: from x, y to x, y. 2: centre x, y, radius. 3, 4, 6: 1 / the picture's size
} pc;
layout(set = 0, binding = 0) uniform sampler2D pic;
layout(location = 0) out vec4 o;

vec4 ramp(float t) { return texture(pic, vec2((clamp(t, 0.0, 1.0) * 255.0 + 0.5) / 256.0, pc.m0.w)); }

void main() {
    const vec2 f = gl_FragCoord.xy;
    const vec2 p = vec2(dot(pc.m0.xyz, vec3(f, 1.0)), dot(pc.m1.xyz, vec3(f, 1.0)));
    if (pc.kind == 5u) {
        o = texture(pic, f / pc.size) * pc.opacity;
        return;
    }
    if (pc.kind == 3u) {
        o = texture(pic, p * pc.g.xy) * pc.opacity;
        return;
    }
    if (pc.kind == 6u) {
        // Side by side, each copy as the picture is to its own edge (not run into the next).
        const vec2 size = 1.0 / pc.g.xy;
        const vec2 q = clamp(fract(p * pc.g.xy) * size, vec2(0.5), size - 0.5);
        o = texture(pic, q * pc.g.xy) * pc.opacity;
        return;
    }
    if (pc.kind == 7u) {
        // A part of a picture: nothing of what lies beside it (color: its first and last
        // pixels' middles).
        o = texture(pic, clamp(p, pc.color.xy, pc.color.zw) * pc.g.xy) * pc.opacity;
        return;
    }
    if (pc.kind == 4u) {
        const float a = texture(pic, p * pc.g.xy).a * pc.opacity;
        o = vec4(pc.color.rgb * a, a);
        return;
    }
    vec4 c = pc.color;
    if (pc.kind == 1u) {
        const vec2 d = pc.g.zw - pc.g.xy;
        c = ramp(dot(p - pc.g.xy, d) / max(dot(d, d), 1e-12));
    } else if (pc.kind == 2u) {
        c = ramp(length(p - pc.g.xy) / max(pc.g.z, 1e-6));
    }
    c.a *= pc.opacity;
    o = vec4(c.rgb * c.a, c.a);
}
