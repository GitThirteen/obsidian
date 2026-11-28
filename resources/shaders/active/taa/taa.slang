// =============================== //
//      OBSIDIAN - TAA SHADER      //
// =============================== //

struct VertexOutput
{
    float4 position : SV_Position;
    [[vk::location(0)]] float2 uv : TEXCOORD0;
};

[[vk::binding(0, 1)]] Sampler2D u_textures[];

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
    // TODO: Implement Temporal Anti-Aliasing (reprojection + neighborhood clamping)
    return float4(0.0, 0.0, 0.0, 1.0);
}
