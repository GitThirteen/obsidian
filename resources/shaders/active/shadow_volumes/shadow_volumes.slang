// =============================== //
//  OBSIDIAN - SHADOW VOLUMES      //
// =============================== //

struct VertexInput
{
    [[vk::location(0)]] float3 pos    : POSITION;
    [[vk::location(1)]] float3 normal : NORMAL;
    [[vk::location(2)]] float2 uv     : TEXCOORD0;
};

struct VertexOutput
{
    float4 position : SV_Position;
};

[shader("vertex")]
VertexOutput vertexMain(VertexInput input)
{
    VertexOutput output;
    // TODO: Extrude silhouette edges away from light
    output.position = float4(input.pos, 1.0);
    return output;
}

[shader("fragment")]
float4 fragmentMain(VertexOutput input) : SV_Target
{
    // TODO: Stencil shadow volume pass
    return float4(0.0, 0.0, 0.0, 0.0);
}
