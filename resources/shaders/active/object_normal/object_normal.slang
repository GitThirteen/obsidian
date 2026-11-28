// =========================================== //
//    OBSIDIAN - OBJECT-SPACE NORMAL MAPPING   //
// =========================================== //

struct VertexInput
{
    [[vk::location(0)]] float3 pos     : POSITION;
    [[vk::location(1)]] float3 normal  : NORMAL;
    [[vk::location(2)]] float2 uv      : TEXCOORD0;
    [[vk::location(3)]] float4 tangent : TANGENT;
};

struct VertexOutput
{
    float4 position : SV_Position;
    [[vk::location(0)]] float2 uv     : TEXCOORD0;
    [[vk::location(1)]] float3 normal : NORMAL;
};

[shader("vertex")]
VertexOutput vertexMain(VertexInput input)
{
    VertexOutput output;
    output.position = float4(input.pos, 1.0);
    output.uv = input.uv;
    output.normal = input.normal;
    return output;
}

[shader("fragment")]
float4 fragmentMain(VertexOutput input) : SV_Target
{
    // TODO: Sample object-space normal map and transform to world space
    return float4(normalize(input.normal) * 0.5 + 0.5, 1.0);
}
