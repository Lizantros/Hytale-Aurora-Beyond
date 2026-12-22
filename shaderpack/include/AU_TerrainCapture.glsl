layout(r32ui) uniform uimageBuffer auTerrainCapture;
uniform ivec2 uHookCacheOrigin;
uniform int uHookCapture;

// inward: the direction from this vertex into its quad on the texture, each axis -1 or 1.
void AU_RecordColumn(ivec3 block, vec2 uv, vec2 inward, float page, vec3 tint)
{
    ivec2 cell = (block.xz - uHookCacheOrigin) >> 2;
    if (any(lessThan(cell, ivec2(0))) || any(greaterThanEqual(cell, ivec2(2048)))) return;
    vec2 atlas = vec2(textureSize(uTexture, 0).xy);
#if ALPHA_TEST
    // Models such as leaves are not laid out on tiles, and the coarsest level mixes their
    // transparent texels in, which turns them black. Average what is opaque near this corner.
    vec4 sum = vec4(0.0);
    for (int i = 0; i < 16; i++) {
        vec4 texel = textureLod(uTexture, vec3(uv + inward * vec2((i & 3) + 1, (i >> 2) + 1) * 6.0 / atlas, page), 0.0);
        sum += vec4(texel.rgb, 1.0) * (texel.a > 0.0 ? 1.0 : 0.0); // the game's own test
    }
    if (sum.a == 0.0) return;
    vec3 rgb = sum.rgb / sum.a * tint;
#else
    vec2 center = (floor(uv * atlas / 32.0) + 0.5) * 32.0 / atlas;
    vec3 rgb = textureLod(uTexture, vec3(center, page), 5.0).rgb * tint;
#endif
    uvec3 c = uvec3(round(clamp(rgb, 0.0, 1.0) * 31.0));
    uint value = (uint(clamp(block.y + 1025, 1, 4095)) << 16) | (c.r << 10) | (c.g << 5) | c.b;
    imageAtomicMax(auTerrainCapture, cell.y * 2048 + cell.x, value);
}
