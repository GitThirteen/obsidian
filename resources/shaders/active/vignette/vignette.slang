// =============================== //
//   OBSIDIAN - VIGNETTE SHADER    //
// =============================== //

struct VertexOutput
{
    float4 position : SV_Position;
    [[vk::location(0)]] float2 uv : TEXCOORD0;
};

struct PushConstants
{
    float4x4 _reserved0;
    float4 params;     // x = intensity (0.45), y = smoothness (0.45), z = radius (0.75), w = roundness (1.0)
    uint sourceTex;
};

[[vk::binding(0, 1)]] Sampler2D u_textures[];
[[vk::push_constant]] PushConstants u_pc;

static const uint INVALID_TEX = 0xFFFFFFFF;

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
    float intensity  = (u_pc.params.x > 0.0) ? u_pc.params.x : 0.45;
    float smoothness = (u_pc.params.y > 0.0) ? u_pc.params.y : 0.45;
    float radius     = (u_pc.params.z > 0.0) ? u_pc.params.z : 0.75;
    float roundness  = (u_pc.params.w > 0.0) ? u_pc.params.w : 1.0;

    float2 centered = input.uv * 2.0 - 1.0;
    centered.x *= roundness;

    float dist = length(centered);
    float mask = smoothstep(radius, radius - smoothness, dist);
    float factor = lerp(1.0 - intensity, 1.0, mask);

    if (u_pc.sourceTex != INVALID_TEX)
    {
        float4 color = u_textures[NonUniformResourceIndex(u_pc.sourceTex)].Sample(input.uv);
        return float4(color.rgb * factor, color.a);
    }

    // Alpha-blend overlay fallback when rendering directly over the swapchain
    return float4(0.0, 0.0, 0.0, 1.0 - factor);
}
