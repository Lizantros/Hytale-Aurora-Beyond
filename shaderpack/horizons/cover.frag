#version 410 core
#extension GL_ARB_explicit_uniform_location : require
// Closes the depth of the distant terrain wherever the scene already covers the sky.
layout(location=0) uniform sampler2D sceneDepth;
void main() {
    if (texelFetch(sceneDepth,ivec2(gl_FragCoord.xy),0).r >= 1.0) discard;
    gl_FragDepth = 0.0;
}
