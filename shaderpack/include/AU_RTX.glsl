// Aurora Shaders for Hytale - "RTX" preset extras.
// Screen-space global illumination and reflections. The radiance source is the previous
// frame's opaque scene (Hytale's mipmapped refraction copy, shared by the hook as
// uHookPrevScene), reprojected with Hytale's ReprojectionMatrix.

#ifndef AU_RTX
#define AU_RTX

#include "AU_Sky.glsl"

uniform sampler2D uHookPrevScene;

vec2 AU_ProjectToScreen(vec3 positionFromCameraWS)
{
    vec4 clip = ViewProjectionMatrix * vec4(positionFromCameraWS, 1.0);
    return clip.xy / clip.w * 0.5 + 0.5;
}

// View depth (blocks) of the opaque scene at uv; -1 for sky. DeferredFS gets Hytale's linear Z
// buffer (view depth / far) when USE_LINEAR_Z is set - comparing that against hardware depth
// made every ray "hit" on its first step, so GI and reflections never found anything.
float AU_SceneLinAt(sampler2D depthTex, vec2 uv)
{
    float d = textureLod(depthTex, uv, 0.0).r;
    if (d >= 1.0) return -1.0;
#if USE_LINEAR_Z
    return d * FarClip;
#else
    return GetLinearDepthFromDepthHW(d, ProjectionMatrix);
#endif
}

// View depth (blocks) of a camera-relative world position.
float AU_LinOf(vec3 positionFromCameraWS)
{
    return -(ViewMatrix * vec4(positionFromCameraWS, 1.0)).z;
}

vec3 AU_PrevSceneAt(vec3 positionFromCameraWS, float lod)
{
    vec3 posVS = (ViewMatrix * vec4(positionFromCameraWS, 1.0)).xyz;
    vec4 prev = ReprojectionMatrix * vec4(posVS, 1.0);
    vec2 uv = prev.xy / prev.w * 0.5 + 0.5;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) return vec3(-1.0);
    return textureLod(uHookPrevScene, uv, lod).rgb;
}

// Cosine-weighted hemisphere direction around n.
vec3 AU_HemisphereDir(vec3 n, float u1, float u2)
{
    float r = sqrt(u1);
    float a = 6.2831853 * u2;
    vec3 t = normalize(abs(n.y) < 0.99 ? cross(n, vec3(0.0, 1.0, 0.0)) : cross(n, vec3(1.0, 0.0, 0.0)));
    vec3 b = cross(n, t);
    return normalize(t * (r * cos(a)) + b * (r * sin(a)) + n * sqrt(max(1.0 - u1, 0.0)));
}

// Light leaving the surface at a screen position this frame, for one GI bounce. Defined by
// the including program (it needs that program's G-buffer samplers).
vec3 AU_GIHitLight(vec2 uv);

// Screen-space diffuse GI: short rays in the normal hemisphere; on a hit, gather the light that
// surface receives this frame (AU_GIHitLight). Gathering the previous frame's final image
// instead fed the GI back into itself: dense green canopies amplified frame after frame into
// glowing lime trees. Noise control (the TAA only gets ~10 frames, fewer while
// moving): the rays are stratified over the hemisphere (cosine rings x golden-angle spiral,
// rotated per pixel and frame) instead of a correlated random sequence, occlusion fades with the
// hit distance instead of switching per ray, and the radiance comes from a blurred mip, clamped.
vec3 AU_GetSSGI(sampler2D depthTex, vec3 playerPos, vec3 normal, vec3 geometricNormal, float footprint, out float occlusion)
{
    int rays = AU_RTX_GI_RAYS;
#if AU_FAST_SAMPLING && AU_GI_DENOISE && AU_GI_TEMPORAL_FILTER && AU_TAA
    // Retain the full budget at discontinuities and on newly reset frames.
    if (uHookHistoryValid != 0 && footprint < 0.1 + length(playerPos) * 0.003)
        rays = min(rays, length(playerPos) > 48.0 ? 4 : 8);
#endif
#if AU_DISTANCE_SHADING
    rays = min(rays, max(2, int(ceil(float(AU_RTX_GI_RAYS) * (1.0 - 0.875 * smoothstep(64.0, 256.0, length(playerPos)))))));
#endif
    const int steps = 8;
    float radius = AU_RTX_GI_RADIUS * (1.0 + length(playerPos) * 0.02);
#if AU_SSGI_SELF_HIT_FIX
    vec3 planeNormal = dot(geometricNormal, normal) < 0.0 ? -geometricNormal : geometricNormal;
    vec3 origin = playerPos + planeNormal * 0.05;
#else
    vec3 origin = playerPos + normal * 0.05;
#endif
    // Blue noise (two channels independent of dither) for the stratum jitter and rotation.
    vec2 pn = GetDither2(gl_FragCoord.xy);
    float jitter = pn.x;
    float rot = pn.y;
    vec3 gi = vec3(0.0);
    float occluded = 0.0;
#if AU_FAST_SAMPLING
    vec4 clipOrigin = ViewProjectionMatrix * vec4(origin, 1.0);
    float viewOrigin = AU_LinOf(origin);
#endif
    for (int r = 0; r < rays; r++) {
        float u1 = (float(r) + jitter) / float(rays);
        float u2 = fract(float(r) * 0.618034 + rot);
        vec3 dir = AU_HemisphereDir(normal, u1, u2);
#if AU_SSGI_SELF_HIT_FIX
        float belowSurface = min(dot(dir, planeNormal) - 0.01, 0.0);
        dir = normalize(dir - planeNormal * belowSurface);
#endif
#if AU_FAST_SAMPLING
        vec4 clipDir = ViewProjectionMatrix * vec4(dir, 0.0);
        float viewDir = -(ViewMatrix * vec4(dir, 0.0)).z;
#endif
        for (int s = 1; s <= steps; s++) {
            float t = radius * pow(float(s) / float(steps), 1.6);
            vec3 p = origin + dir * t;
#if AU_FAST_SAMPLING
            vec4 clip = clipOrigin + clipDir * t;
            vec2 uv = clip.xy / clip.w * 0.5 + 0.5;
            float lin2 = viewOrigin + viewDir * t;
#else
            vec2 uv = AU_ProjectToScreen(p);
            float lin2 = AU_LinOf(p);
#endif
            if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) break;
            float lin1 = AU_SceneLinAt(depthTex, uv);
            if (lin1 > 0.0 && lin2 > lin1) {
#if AU_SSGI_SELF_HIT_FIX
                vec3 scenePosition = p * (lin1 / max(lin2, 0.0001));
                if (abs(dot(scenePosition - playerPos, planeNormal)) < 0.03) continue;
#endif
                // Thickness check; ignore the first-person hand / held item (it is in the depth buffer).
                if (lin1 > AU_NEAR_IGNORE && lin2 - lin1 < radius * 0.75) {
                    float near = 1.0 - t / radius;
                    // Occlusion only from close geometry: long rays are for the bounce colour,
                    // and would otherwise darken whole cliff faces.
                    occluded += max(0.0, 1.0 - t / AU_RTX_AO_RADIUS);
                    gi += min(AU_GIHitLight(uv), vec3(1.5)) * (0.5 + 0.5 * near);
                }
                break;
            }
        }
    }
    occlusion = 1.0 - occluded / float(rays);
    return gi / float(rays);
}

// World-space normal of the opaque surface at a screen position (defined by the including
// program, from its G-buffer): lets reflections reject the back of what a ray runs into.
vec3 AU_SSRHitNormal(vec2 uv);

// Screen-space reflection with sky fallback. Returns rgb + confidence (a).
// The ray marches in growing steps against the depth buffer; a crossing is refined by bisection
// to the actual surface (no stair-stepped reflections). A hit is trusted less where the guess is
// weak - behind something thick, on the back of a surface, toward the screen edge, near the end
// of the march, or on rays turning back to the camera (the screen holds nothing behind them) -
// and the caller blends to the sky by that confidence. Rough reflections read a blurrier mip of
// the previous frame the further the reflected surface is, like a widening cone.
#if !AU_SSR_REFINED
// The previous march (Reflections: Classic): first crossing, fixed roughness blur, edge fade.
vec4 AU_GetSSR(sampler2D depthTex, vec3 playerPos, vec3 normal, float roughness, float dither)
{
    vec3 nView = normalize(playerPos);
    vec3 dir = reflect(nView, normal);
    float lViewPos = length(playerPos);
#if AU_DISTANCE_SHADING
    int steps = min(AU_RTX_SSR_STEPS, max(6, int(ceil(float(AU_RTX_SSR_STEPS) * (1.0 - 0.8 * smoothstep(64.0, 256.0, length(playerPos)))))));
#else
    const int steps = AU_RTX_SSR_STEPS;
#endif
    float stepLen = 0.6 + lViewPos * 0.05;
    vec3 p = playerPos + normal * 0.05 + dir * stepLen * dither;
    for (int i = 0; i < steps; i++) {
        p += dir * stepLen;
        stepLen *= 1.18;
        vec2 uv = AU_ProjectToScreen(p);
        if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) break;
        float lin1 = AU_SceneLinAt(depthTex, uv);
        float lin2 = AU_LinOf(p);
        if (lin1 > 0.0 && lin2 > lin1) {
            if (lin1 < AU_NEAR_IGNORE) continue;
            if (lin2 - lin1 > stepLen * 2.0 + 0.5) continue;   // passed behind a thin object
            vec3 hitPos = p * (lin1 / lin2);
            vec3 rad = AU_PrevSceneAt(hitPos, roughness * 5.0);
            if (rad.r < 0.0) break;
            vec2 edge = abs(uv - 0.5) * 2.0;
            float fade = 1.0 - pow(max(edge.x, edge.y), 6.0);
            return vec4(rad, fade);
        }
    }
    return vec4(0.0);
}
#else
vec4 AU_GetSSR(sampler2D depthTex, vec3 playerPos, vec3 normal, float roughness, float dither)
{
    vec3 nView = normalize(playerPos);
    vec3 dir = reflect(nView, normal);
    float lViewPos = length(playerPos);
#if AU_DISTANCE_SHADING
    int steps = min(AU_RTX_SSR_STEPS, max(6, int(ceil(float(AU_RTX_SSR_STEPS) * (1.0 - 0.8 * smoothstep(64.0, 256.0, length(playerPos)))))));
#else
    const int steps = AU_RTX_SSR_STEPS;
#endif
    float stepLen = 0.6 + lViewPos * 0.05;
    vec3 start = playerPos + normal * 0.05;
    vec3 p = start + dir * stepLen * dither;
    float towardCamera = 1.0 - smoothstep(0.35, 0.85, dot(dir, -nView));
    if (towardCamera <= 0.0) return vec4(0.0);
    for (int i = 0; i < steps; i++) {
        vec3 previous = p;
        p += dir * stepLen;
        stepLen *= 1.18;
        vec2 uv = AU_ProjectToScreen(p);
        if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) break;
        float lin1 = AU_SceneLinAt(depthTex, uv);
        float lin2 = AU_LinOf(p);
        if (lin1 > 0.0 && lin2 > lin1) {
            if (lin1 < AU_NEAR_IGNORE) continue;
            // Bisect between the last point in front and this one behind the depth buffer.
            vec3 front = previous, behind = p;
            for (int r = 0; r < 5; r++) {
                vec3 middle = (front + behind) * 0.5;
                vec2 middleUV = AU_ProjectToScreen(middle);
                float sceneLin = AU_SceneLinAt(depthTex, middleUV);
                if (sceneLin > 0.0 && AU_LinOf(middle) > sceneLin) behind = middle; else front = middle;
            }
            vec2 hitUV = AU_ProjectToScreen(behind);
            float hitScene = AU_SceneLinAt(depthTex, hitUV);
            float hitRay = AU_LinOf(behind);
            float thicknessLimit = stepLen * 2.0 + 0.5;
            float thickness = hitRay - hitScene;
            if (hitScene <= 0.0 || thickness > thicknessLimit) continue;   // passed behind a thin object
            vec3 hitPos = behind * (hitScene / max(hitRay, 0.0001));
            // The ray met the back of a surface: whatever it really reflects is hidden behind it.
            if (dot(AU_SSRHitNormal(hitUV), dir) > 0.25) break;
            float hitDistance = distance(hitPos, start);
            float pixelsPerBlock = 0.5 * float(textureSize(uHookPrevScene, 0).y) * abs(ProjectionMatrix[1][1]) / max(hitScene, 0.05);
            float lod = log2(max(roughness * roughness * hitDistance * 0.5 * pixelsPerBlock, 1.0));
            vec3 rad = AU_PrevSceneAt(hitPos, clamp(lod, 0.0, 6.0));
            if (rad.r < 0.0) break;
            vec2 edge = abs(hitUV - 0.5) * 2.0;
            float confidence = 1.0 - smoothstep(0.82, 1.0, max(edge.x, edge.y));
            confidence *= 1.0 - smoothstep(0.5, 1.0, thickness / thicknessLimit);
            confidence *= 1.0 - smoothstep(0.75, 1.0, float(i) / float(steps));
            return vec4(rad, confidence * towardCamera);
        }
    }
    return vec4(0.0);
}
#endif

#endif // AU_RTX
