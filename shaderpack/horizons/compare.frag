#version 420 core
#extension GL_ARB_explicit_uniform_location : require
#extension GL_ARB_shader_storage_buffer_object : require
#extension GL_ARB_shading_language_420pack : require
// Ctrl+F9: the game's picture, the same view from the Horizons cache alone, and a map of it.
layout(std430,binding=1) readonly buffer Atlas { uint cells[]; };
layout(binding=0) uniform sampler2D game;
layout(binding=1) uniform sampler2D horizon;
layout(location=0) uniform ivec2 screen;
layout(location=1) uniform ivec4 info; // cache in use, native radius, far radius, window moving
layout(location=2) uniform vec3 eye;   // relative to atlas origin
layout(location=3) uniform vec2 facing;
layout(location=0) out vec4 result;

const vec3 back = vec3(0.04,0.05,0.07), ink = vec3(0.92), accent = vec3(1.0,0.72,0.2);
const float blocks = 4.0; // map scale, in blocks for one pixel of a 1080 line screen

// 3x5 letters, top row first: A E G H I L M N O P R S T Y Z
const int glyphs[16] = int[16](0,0x2bed,0x79a7,0x796f,0x5bed,0x7497,0x4927,0x5fed,0x6b6d,0x7b6f,0x7be4,0x6bad,0x79cf,0x7492,0x5a92,0x72a7);
const int words[20] = int[20](4,14,13,1,6,2,0,0,  4,9,11,5,15,9,8,12,  7,1,10,0);
bool text(vec2 p, int first, int count) {
    ivec2 q = ivec2(floor(p));
    if (any(lessThan(q,ivec2(0))) || q.y >= 5 || q.x >= count*4 || q.x%4 == 3) return false;
    return ((glyphs[words[first+q.x/4]] >> (14-q.y*3-q.x%4)) & 1) != 0;
}
uint cell(ivec2 c) {
    return any(lessThan(c,ivec2(0))) || any(greaterThanEqual(c,ivec2(2048))) ? 0u : cells[c.y*2048+c.x];
}
vec3 map(vec2 p, float unit) { // p in pixels from the centre, y down
    vec2 world = eye.xz + p*blocks/unit;
    ivec2 c = ivec2(floor(world/4.0));
    uint v = cell(c), north = cell(c-ivec2(1));
    vec3 color = back*2.0*(((c.x>>4)+(c.y>>4)&1) == 0 ? 1.0 : 1.3);
    if (v != 0u) {
        float slope = north == 0u ? 0.0 : float(int(v>>16)-int(north>>16));
        color = vec3((v>>10)&31u,(v>>5)&31u,v&31u)/31.0 * clamp(1.0+slope*0.08,0.45,1.5);
    }
    float r = length(p)*blocks/unit, line = blocks*0.8/unit;
    if (abs(r-float(info.y)) < line) color = ink;
    if (abs(r-float(info.z)) < line) color = accent;
    vec2 ahead = normalize(facing+vec2(1e-6,0));
    float along = dot(p,ahead)/unit, side = abs(dot(p,vec2(-ahead.y,ahead.x)))/unit;
    if (along > -6.0 && along < 12.0 && side < (12.0-along)*0.45) color = accent;
    return color;
}
void main() {
    float unit = max(float(screen.y)/1080.0,0.25);
    vec2 p = vec2(gl_FragCoord.x, float(screen.y)-gl_FragCoord.y);
    float gap = 8.0*unit, w = (float(screen.x)-3.0*gap)*0.5, h = w*float(screen.y)/float(screen.x);
    vec3 color = back;
    if (p.y < gap+h) {
        int side = p.x < 1.5*gap+w ? 0 : 1;
        vec2 q = (p - vec2(gap+float(side)*(w+gap),gap))/vec2(w,h);
        if (all(greaterThanEqual(q,vec2(0))) && all(lessThan(q,vec2(1)))) {
            q.y = 1.0-q.y;
            if (side == 0) color = textureLod(game,q,0.0).rgb;
            else if (info.x != 0) {
                ivec2 size = textureSize(horizon,0);
                vec4 seen = texelFetch(horizon,min(ivec2(q*vec2(size)),size-1),0);
                uint c = uint(seen.r), i = uint(seen.g);
                vec2 o = vec2(i&255u,(i>>8)&255u)/127.0-1.0;
                float light = 0.8+0.2*(1.0-abs(o.x)-abs(o.y))+0.08*o.x;
                color = seen.a > 0.0 ? vec3(c&255u,(c>>8)&255u,c>>16)/255.0*light : vec3(0.35,0.5,0.7);
            }
        }
        vec2 t = (p - vec2(gap*2.5+float(side)*(w+gap),gap*2.5))/(4.0*unit);
        if (all(greaterThan(t,vec2(-2))) && t.x < (side == 0 ? 24.0 : 32.0) && t.y < 7.0) color = back;
        if (text(t,side*8,side == 0 ? 6 : 8)) color = ink;
    } else {
        vec2 lo = vec2(gap,h+2.0*gap), hi = vec2(screen)-gap;
        if (all(greaterThanEqual(p,lo)) && all(lessThan(p,hi))) {
            color = info.x != 0 ? map(p-(lo+hi)*0.5,unit) : back*2.0;
            vec2 t = (p-lo-gap*1.5)/(4.0*unit);
            if (all(greaterThan(t,vec2(-2))) && t.x < 12.0 && t.y < 7.0) color = back;
            if (text(t,16,3)) color = info.w != 0 ? accent : ink;
        }
    }
    result = vec4(color,1);
}
