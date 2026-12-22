#ifndef AU_HORIZONS_INCLUDED
#define AU_HORIZONS_INCLUDED
#if AU_HORIZONS
uniform sampler2D uHookHorizon;
uniform int uHookHorizonValid;
// Red holds the albedo in 24 bits. Green holds the octahedral normal (8 + 8 bits), then water,
// sky light (4 bits) and leaves, as written by horizons/voxel.frag.
vec3 AU_DistantAlbedo(vec4 surface, out vec3 normal, out float skyLight, out bool water, out bool leaves)
{
    uint color = uint(surface.r), info = uint(surface.g);
    vec2 p = vec2(info & 255u, (info >> 8) & 255u) / 127.0 - 1.0;
    normal = vec3(p.x, 1.0 - abs(p.x) - abs(p.y), p.y);
    if (normal.y < 0.0) normal.xz = (1.0 - abs(normal.zx)) * vec2(normal.x < 0.0 ? -1.0 : 1.0, normal.z < 0.0 ? -1.0 : 1.0);
    normal = normalize(normal);
    water = (info & 0x10000u) != 0u;
    skyLight = float((info >> 17) & 15u) / 15.0;
    leaves = (info & 0x200000u) != 0u;
    return vec3(color & 255u, (color >> 8) & 255u, color >> 16) / 255.0;
}
// Alpha is positive camera-space depth, independent of the native far plane.
vec4 AU_DistantSurface(vec2 uv)
{
    if (uHookHorizonValid == 0) return vec4(0.0);
    ivec2 size = textureSize(uHookHorizon, 0);
    return texelFetch(uHookHorizon, clamp(ivec2(uv * vec2(size)), ivec2(0), size-1), 0);
}
#endif
// For what Hytale draws behind the terrain after the lighting: true where distant terrain has
// already filled the sky.
bool AU_BehindDistantTerrain()
{
#if AU_HORIZONS
    return uHookHorizonValid != 0 && texelFetch(uHookHorizon, ivec2(gl_FragCoord.xy), 0).a > 0.0;
#else
    return false;
#endif
}
#endif
