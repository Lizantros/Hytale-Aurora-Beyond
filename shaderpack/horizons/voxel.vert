#version 420 core
#extension GL_ARB_explicit_uniform_location : require
#extension GL_ARB_shader_storage_buffer_object : require
#extension GL_ARB_shading_language_420pack : require
// One quad for each surfel of hook/horizon_voxels.h: the face of a voxel, or a tuft of leaves.
layout(std430,binding=1) readonly buffer Surfels { uvec2 surfels[]; };
layout(std430,binding=2) readonly buffer Native { uint native[]; };
layout(location=0) in ivec4 node; // origin in blocks, relative to the window; blocks for one voxel
layout(location=0) uniform mat4 vp;
layout(location=4) uniform vec3 eye; // relative to the window
layout(location=5) uniform ivec2 wrap; // chunk of the world at the corner of the window
flat out vec3 color;
flat out uint info;   // kind, sky light, detail
flat out uint seed;
flat out vec3 normal; // leaves
out vec2 uv;
out float viewDepth;

const vec2 corner[6] = vec2[6](vec2(0),vec2(1,0),vec2(1),vec2(0),vec2(1),vec2(0,1));
void main() {
    uvec2 s = surfels[gl_VertexID/6];
    ivec3 voxel = ivec3(s.x&31u,(s.x>>5)&31u,(s.x>>10)&31u);
    uint kind = (s.x>>15)&7u;
    float scale = float(node.w);
    ivec3 block = node.xyz + voxel*node.w;
    color = vec3(s.y&255u,(s.y>>8)&255u,(s.y>>16)&255u)/255.0;
    info = kind | ((s.x>>18)&15u)<<4 | (s.y>>24)<<8;
    seed = uint(block.x*73856093) ^ uint(block.y*19349663) ^ uint(block.z*83492791);
    normal = vec3(0,1,0);
    uv = corner[gl_VertexID%6];
    vec3 p = vec3(block) - eye;
    // Chunks that Hytale draws in this frame, 64x64 around the camera and 32 high.
    ivec3 chunk = block>>5;
    ivec2 from = abs(chunk.xz-ivec2(floor(eye.xz/32.0)));
    bool hidden = max(from.x,from.y) < 32 && chunk.y >= 0 && chunk.y < 32
        && (native[((chunk.z+wrap.y)&63)*64+((chunk.x+wrap.x)&63)] & (1u<<chunk.y)) != 0u;
    if (kind == 6u) {
        vec2 o = vec2((s.x>>22)&31u,(s.x>>27)&31u)/15.5-1.0;
        normal = vec3(o.x,1.0-abs(o.x)-abs(o.y),o.y);
        if (normal.y < 0.0) normal.xz = (1.0-abs(normal.zx))*vec2(normal.x < 0.0 ? -1.0 : 1.0,normal.z < 0.0 ? -1.0 : 1.0);
        normal = normalize(normal);
        // Turned to the camera, a little off the grid.
        vec3 shift = vec3((seed>>3)&31u,(seed>>9)&31u,(seed>>15)&31u)/31.0-0.5;
        p += scale*(0.5+0.4*shift);
        vec3 ahead = normalize(p);
        vec3 side = normalize(vec3(-ahead.z,0.0,ahead.x)+vec3(1e-5,0,0)), up = cross(side,ahead);
        vec2 at = (uv*2.0-1.0)*0.8*scale*sqrt(max(float(s.y>>24)/255.0,0.3));
        p += side*at.x + up*at.y;
    } else {
        uint face = kind == 7u ? 3u : kind;
        uint axis = face>>1;
        vec3 local = axis == 0u ? vec3(0,uv.y,uv.x) : axis == 1u ? vec3(uv.x,0,uv.y) : vec3(uv.x,uv.y,0);
        local[axis] = float(face&1u);
        if (kind == 7u) local.y -= 0.1/scale;
        hidden = hidden || (kind != 7u && ((face&1u) == 1u ? p[axis]+scale > 0.0 : p[axis] < 0.0));
        p += local*scale;
    }
    vec4 clip = vp*vec4(p,1);
    // A separate depth target, logarithmic, extends past Hytale's far clip. The quads are too
    // small for its curve to matter inside one.
    viewDepth = clip.w;
    float depth = log2(max(clip.w,0.0)+1.0)/14.0; // 16,384 blocks
    gl_Position = hidden ? vec4(0,0,-2,1) : vec4(clip.xy,(depth*2.0-1.0)*clip.w,clip.w);
}
