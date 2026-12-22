#version 410 core
#extension GL_ARB_explicit_uniform_location : require
flat in vec3 color;
in float viewDepth;
layout(location=0) out vec4 terrain;
void main() {
    gl_FragDepth = clamp(viewDepth / 8192.0, 0.0, 1.0);
    terrain = vec4(color,viewDepth);
}
