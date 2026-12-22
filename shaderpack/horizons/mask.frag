#version 420 core
#extension GL_ARB_shading_language_420pack : require
layout(binding=0) uniform sampler2D horizon;
void main() {
    if (texelFetch(horizon,ivec2(gl_FragCoord.xy),0).a <= 0.0) discard;
    gl_FragDepth = 1.0 - exp2(-22.0); // 1,021 blocks with Hytale's planes at 0.1 and 1,024
}
