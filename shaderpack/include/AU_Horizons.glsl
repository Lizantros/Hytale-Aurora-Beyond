#ifndef AU_HORIZONS_INCLUDED
#define AU_HORIZONS_INCLUDED
#if AU_HORIZONS
uniform sampler2D uHookHorizon;
uniform int uHookHorizonValid;
// Alpha is positive camera-space depth, independent of the native far plane.
vec4 AU_DistantSurface(vec2 uv)
{
    if (uHookHorizonValid == 0) return vec4(0.0);
    ivec2 size = textureSize(uHookHorizon, 0);
    return texelFetch(uHookHorizon, clamp(ivec2(uv * vec2(size)), ivec2(0), size-1), 0);
}
#endif
#endif
