#version 410 core
#extension GL_ARB_explicit_uniform_location : require
layout(location=0) in ivec4 box;
layout(location=0) uniform mat4 vp;
layout(location=4) uniform vec3 eye;
flat out vec3 color;
out float viewDepth;
const vec2 corner[6] = vec2[6](vec2(0),vec2(1,0),vec2(1),vec2(0),vec2(1),vec2(0,1));
void main() {
    int face = gl_VertexID / 6;
    vec2 uv = corner[gl_VertexID%6];
    float scale = float(box.w&255);
    vec3 p = vec3(box.x,(box.z>>16)-1024,box.y) - eye;
    vec3 local = face == 0 ? vec3(uv.x,0,uv.y)
               : face < 3 ? vec3(uv.x,-uv.y,face-1) : vec3(face-3,-uv.y,uv.x);
    p += local*vec3(float((box.w>>8)&255)*scale,float(box.w>>16),scale);
    vec4 clip = vp*vec4(p,1);
    // A separate depth target extends past Hytale's far clip.
    viewDepth = clip.w;
    gl_Position = vec4(clip.xy,0.0,clip.w);
    color = vec3((box.z>>10)&31,(box.z>>5)&31,box.z&31)/31.0;
    // The face rides on red: 0 top, 1 -z, 2 +z, 3 -x, 4 +x. See AU_Horizons.glsl.
    color.r += 2.0*float(face);
}
