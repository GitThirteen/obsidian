// =============================== //
//     OBSIDIAN - FXAA SHADER      //
// =============================== //

struct VertexOutput
{
    float4 position : SV_Position;
    [[vk::location(0)]] float2 uv : TEXCOORD0;
};

struct PushConstants
{
    float4x4 _reserved0;
    float4 params;     // x = edgeThreshold (0.125), y = edgeThresholdMin (0.0312), z = subpixelQuality (0.75), w = unused
    uint sourceTex;
};

[[vk::binding(0, 1)]] Sampler2D u_textures[];
[[vk::push_constant]] PushConstants u_pc;

static const uint INVALID_TEX = 0xFFFFFFFF;
static const int SEARCH_STEPS = 12;

float rgbToLuma(float3 rgb)
{
    return dot(rgb, float3(0.299, 0.587, 0.114));
}

[shader("vertex")]
VertexOutput vertexMain(uint vertexId : SV_VertexID)
{
    VertexOutput output;
    int idx = int[3](0, 2, 1)[vertexId];
    float2 uv = float2((idx << 1) & 2, idx & 2);
    output.uv = uv;
    output.position = float4(uv * 2.0 - 1.0, 0.0, 1.0);
    return output;
}

[shader("fragment")]
float4 fragmentMain(VertexOutput input) : SV_Target
{
    if (u_pc.sourceTex == INVALID_TEX)
    {
        return float4(0.0, 0.0, 0.0, 0.0);
    }

    Sampler2D tex = u_textures[NonUniformResourceIndex(u_pc.sourceTex)];

    uint width, height;
    tex.GetDimensions(width, height);
    float2 invScreenSize = 1.0 / max(float2(width, height), float2(1.0));

    float edgeThreshold = (u_pc.params.x > 0.0) ? u_pc.params.x : 0.125;
    float edgeThresholdMin = (u_pc.params.y > 0.0) ? u_pc.params.y : 0.0312;
    float subpixelQuality = (u_pc.params.z > 0.0) ? u_pc.params.z : 0.75;

    float2 uv = input.uv;
    float4 colorCenter = tex.Sample(uv);

    float lumaCenter = rgbToLuma(colorCenter.rgb);
    float lumaDown   = rgbToLuma(tex.Sample(uv + float2( 0.0,  1.0) * invScreenSize).rgb);
    float lumaUp     = rgbToLuma(tex.Sample(uv + float2( 0.0, -1.0) * invScreenSize).rgb);
    float lumaLeft   = rgbToLuma(tex.Sample(uv + float2(-1.0,  0.0) * invScreenSize).rgb);
    float lumaRight  = rgbToLuma(tex.Sample(uv + float2( 1.0,  0.0) * invScreenSize).rgb);

    float lumaMin = min(lumaCenter, min(min(lumaDown, lumaUp), min(lumaLeft, lumaRight)));
    float lumaMax = max(lumaCenter, max(max(lumaDown, lumaUp), max(lumaLeft, lumaRight)));
    float lumaRange = lumaMax - lumaMin;

    // Early out for low-contrast regions
    if (lumaRange < max(edgeThresholdMin, lumaMax * edgeThreshold))
    {
        return colorCenter;
    }

    float lumaDownLeft  = rgbToLuma(tex.Sample(uv + float2(-1.0,  1.0) * invScreenSize).rgb);
    float lumaUpRight   = rgbToLuma(tex.Sample(uv + float2( 1.0, -1.0) * invScreenSize).rgb);
    float lumaUpLeft    = rgbToLuma(tex.Sample(uv + float2(-1.0, -1.0) * invScreenSize).rgb);
    float lumaDownRight = rgbToLuma(tex.Sample(uv + float2( 1.0,  1.0) * invScreenSize).rgb);

    float lumaDownUp = lumaDown + lumaUp;
    float lumaLeftRight = lumaLeft + lumaRight;
    float lumaLeftCorners = lumaDownLeft + lumaUpLeft;
    float lumaDownCorners = lumaDownLeft + lumaDownRight;
    float lumaRightCorners = lumaDownRight + lumaUpRight;
    float lumaUpCorners = lumaUpRight + lumaUpLeft;

    float edgeHorizontal = abs(-2.0 * lumaLeft + lumaLeftCorners)
                         + abs(-2.0 * lumaCenter + lumaDownUp) * 2.0
                         + abs(-2.0 * lumaRight + lumaRightCorners);
    float edgeVertical   = abs(-2.0 * lumaUp + lumaUpCorners)
                         + abs(-2.0 * lumaCenter + lumaLeftRight) * 2.0
                         + abs(-2.0 * lumaDown + lumaDownCorners);

    bool isHorizontal = (edgeHorizontal >= edgeVertical);

    float luma1 = isHorizontal ? lumaDown : lumaLeft;
    float luma2 = isHorizontal ? lumaUp : lumaRight;
    float gradient1 = luma1 - lumaCenter;
    float gradient2 = luma2 - lumaCenter;

    bool is1Steepest = abs(gradient1) >= abs(gradient2);
    float gradientScaled = 0.25 * max(abs(gradient1), abs(gradient2));

    float stepLength = isHorizontal ? invScreenSize.y : invScreenSize.x;
    float lumaLocalAverage = 0.0;

    if (is1Steepest)
    {
        stepLength = -stepLength;
        lumaLocalAverage = 0.5 * (luma1 + lumaCenter);
    }
    else
    {
        lumaLocalAverage = 0.5 * (luma2 + lumaCenter);
    }

    float2 currentUv = uv;
    if (isHorizontal) currentUv.y += stepLength * 0.5;
    else              currentUv.x += stepLength * 0.5;

    float2 offset = isHorizontal ? float2(invScreenSize.x, 0.0) : float2(0.0, invScreenSize.y);
    float2 uv1 = currentUv - offset;
    float2 uv2 = currentUv + offset;

    float lumaEnd1 = rgbToLuma(tex.Sample(uv1).rgb) - lumaLocalAverage;
    float lumaEnd2 = rgbToLuma(tex.Sample(uv2).rgb) - lumaLocalAverage;

    bool reached1 = abs(lumaEnd1) >= gradientScaled;
    bool reached2 = abs(lumaEnd2) >= gradientScaled;
    bool reachedBoth = reached1 && reached2;

    if (!reached1) uv1 -= offset;
    if (!reached2) uv2 += offset;

    if (!reachedBoth)
    {
        for (int i = 2; i < SEARCH_STEPS; ++i)
        {
            if (!reached1) lumaEnd1 = rgbToLuma(tex.Sample(uv1).rgb) - lumaLocalAverage;
            if (!reached2) lumaEnd2 = rgbToLuma(tex.Sample(uv2).rgb) - lumaLocalAverage;

            reached1 = abs(lumaEnd1) >= gradientScaled;
            reached2 = abs(lumaEnd2) >= gradientScaled;
            reachedBoth = reached1 && reached2;

            float stepScale = (i < 5) ? 1.0 : ((i < 9) ? 2.0 : 4.0);
            if (!reached1) uv1 -= offset * stepScale;
            if (!reached2) uv2 += offset * stepScale;
            if (reachedBoth) break;
        }
    }

    float distance1 = isHorizontal ? (uv.x - uv1.x) : (uv.y - uv1.y);
    float distance2 = isHorizontal ? (uv2.x - uv.x) : (uv2.y - uv.y);

    bool isDirection1 = distance1 < distance2;
    float distanceFinal = min(distance1, distance2);
    float edgeThickness = distance1 + distance2;
    float pixelOffset = -distanceFinal / max(edgeThickness, 1e-5) + 0.5;

    bool isLumaCenterSmaller = lumaCenter < lumaLocalAverage;
    bool correctVariation = ((isDirection1 ? lumaEnd1 : lumaEnd2) < 0.0) != isLumaCenterSmaller;
    float finalOffset = correctVariation ? pixelOffset : 0.0;

    // Sub-pixel aliasing offset
    float lumaAverage = (1.0 / 12.0) * (2.0 * (lumaDownUp + lumaLeftRight) + lumaLeftCorners + lumaRightCorners);
    float subPixelOffset1 = clamp(abs(lumaAverage - lumaCenter) / lumaRange, 0.0, 1.0);
    float subPixelOffset2 = (-2.0 * subPixelOffset1 + 3.0) * subPixelOffset1 * subPixelOffset1;
    float subPixelOffsetFinal = subPixelOffset2 * subPixelOffset2 * subpixelQuality;

    finalOffset = max(finalOffset, subPixelOffsetFinal);

    float2 finalUv = uv;
    if (isHorizontal) finalUv.y += finalOffset * stepLength;
    else              finalUv.x += finalOffset * stepLength;

    return float4(tex.Sample(finalUv).rgb, colorCenter.a);
}
