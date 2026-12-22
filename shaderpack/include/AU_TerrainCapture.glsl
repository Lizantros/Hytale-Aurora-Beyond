layout(r32ui) uniform uimageBuffer auTerrainCapture;
uniform ivec2 uHookCacheOrigin;
uniform int uHookCapture;

void AU_RecordColumn(ivec3 block, vec2 uv, float page, vec3 tint)
{
    ivec2 cell = (block.xz - uHookCacheOrigin) >> 2;
    if (any(lessThan(cell, ivec2(0))) || any(greaterThanEqual(cell, ivec2(2048)))) return;
    vec2 atlas = vec2(textureSize(uTexture, 0).xy);
    vec2 center = (floor(uv * atlas / 32.0) + 0.5) * 32.0 / atlas;
    vec3 rgb = textureLod(uTexture, vec3(center, page), 5.0).rgb * tint;
    uvec3 c = uvec3(round(clamp(rgb, 0.0, 1.0) * 31.0));
    uint value = (uint(clamp(block.y + 1025, 1, 4095)) << 16) | (c.r << 10) | (c.g << 5) | c.b;
    imageAtomicMax(auTerrainCapture, cell.y * 2048 + cell.x, value);
}
