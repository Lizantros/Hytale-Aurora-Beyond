
// Aurora Horizons with the shaderpack off: the hook adds this to a few of the game's own shaders.
uniform sampler2D uHookHorizon;
uniform int uHookHorizonValid;
uniform float uHookHorizonReach[32];

#ifndef AU_HORIZON_VERTEX
bool auHorizonCovers()
{
    return uHookHorizonValid != 0 && texelFetch(uHookHorizon, ivec2(gl_FragCoord.xy), 0).a > 0.0;
}
#endif
#ifdef AU_HORIZON_FOG
#if USE_FOG // without it, as for the blocks shown in menus, the game has no FogParams
// The game's fog hides the end of its terrain. Move it to where the known terrain ends.
vec4 auFogParams(vec3 ray)
{
    float sector = atan(ray.z, ray.x) * (32.0 / 6.28318531) + 31.5;
    int first = int(floor(sector));
    float end = mix(uHookHorizonReach[first & 31], uHookHorizonReach[(first + 1) & 31], fract(sector));
    float scale = max(end / max(FogParams.y, 1.0), 1.0);
    return vec4(FogParams.xyz * scale, FogParams.w);
}
#endif
#endif
#ifdef AU_HORIZON_SURFACE
// See horizons/voxel.frag for the format, and the game's MapChunkVS.glsl for the light.
bool auHorizon(vec2 uv, out vec4 result)
{
    if (!auHorizonCovers()) return false;
    vec4 surface = texelFetch(uHookHorizon, ivec2(gl_FragCoord.xy), 0);
    uint color = uint(surface.r), info = uint(surface.g);
    vec3 albedo = vec3(color & 255u, (color >> 8) & 255u, color >> 16) / 255.0;
    vec2 p = vec2(info & 255u, (info >> 8) & 255u) / 127.0 - 1.0;
    vec3 normal = vec3(p.x, 1.0 - abs(p.x) - abs(p.y), p.y);
    if (normal.y < 0.0) normal.xz = (1.0 - abs(normal.zx)) * vec2(normal.x < 0.0 ? -1.0 : 1.0, normal.z < 0.0 ? -1.0 : 1.0);
    normal = normalize(normal);
    float sky = float((info >> 17) & 15u) / 15.0;
    vec4 point = InvViewProjectionMatrix * vec4(uv * 2.0 - 1.0, 0.5, 1.0);
    vec3 ray = point.xyz / point.w;
    ray *= surface.a / max(dot(ray, normalize(CameraDirection.xyz)), 0.0001);
    vec3 light = SunLightColor.rgb * SunLightColor.a * sky * (0.6 + max(0.4 * clamp(normal.y, 0.0, 1.0), 0.2 * abs(normal.z)));
#if USE_SKY_AMBIENT
    light += computeSkyAmbient(normal, SunPositionWS, AmbientBackColor, AmbientFrontColor, AmbientIntensity, sky);
#endif
    result.rgb = albedo * light;
#if USE_FOG
    vec4 fog = computeFog(ray, CameraPosition, SunPositionWS, FogTopColor.rgb, FogFrontColor.rgb, FogBackColor.rgb,
                          auFogParams(ray), FogMoodParamsA, FogHeightDensityAtViewer, uFogNoiseTexture, SceneBrightness.r);
    result.rgb = mix(result.rgb, fog.rgb, fog.a);
#endif
    result.a = packGBufferMeta(false, false);
    return true;
}
#endif
