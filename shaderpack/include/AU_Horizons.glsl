#ifndef AU_HORIZONS_INCLUDED
#define AU_HORIZONS_INCLUDED
#if AU_HORIZONS
uniform sampler2D uHookHorizon;
uniform int uHookHorizonValid;
// Red also carries the face the pixel lies on (horizons/terrain.vert).
vec3 AU_DistantAlbedo(vec4 surface, out vec3 normal)
{
    int face = int(surface.r * 0.5);
    normal = face == 0 ? vec3(0, 1, 0) : face < 3 ? vec3(0, 0, face * 2 - 3) : vec3(face * 2 - 7, 0, 0);
    return vec3(surface.r - 2.0 * float(face), surface.gb);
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
