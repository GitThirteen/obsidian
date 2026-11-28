// =============================== //
//    OBSIDIAN - SKYBOX SHADER     //
// =============================== //

struct VertexOutput
{
    float4 position : SV_Position;
    [[vk::location(0)]] float3 worldRay : TEXCOORD0;
};

struct CameraData
{
    float4x4 viewProj;
    float4 globalCameraPos;
};

struct PushConstants
{
    float4x4 invViewProj;
    float4 cameraPos;
    uint envmapTex;
};

[[vk::binding(0, 0)]] ConstantBuffer<CameraData> u_camera;
[[vk::binding(0, 1)]] Sampler2D u_textures[];
[[vk::push_constant]] PushConstants u_pc;

static const uint INVALID_TEX = 0xFFFFFFFF;
static const float2 INV_ATAN = float2(0.15915494, 0.31830988);

[shader("vertex")]
VertexOutput vertexMain(uint vertexId : SV_VertexID)
{
    VertexOutput output;
    int idx = int[3](0, 2, 1)[vertexId];
    float2 uv = float2((idx << 1) & 2, idx & 2);

    // Reverse-Z far plane (0.0)
    float4 screenPos = float4(uv * 2.0 - 1.0, 0.0001, 1.0);
    float4 worldPos = mul(u_pc.invViewProj, screenPos);
    worldPos /= worldPos.w;

    output.worldRay = normalize(worldPos.xyz - u_camera.globalCameraPos.xyz);
    output.position = float4(uv * 2.0 - 1.0, 0.0, 1.0);
    return output;
}

float2 SampleSphericalMap(float3 v)
{
    float2 uv = float2(atan2(v.z, v.x), asin(clamp(v.y, -1.0, 1.0)));
    uv *= INV_ATAN;
    uv += 0.5;
    uv.y = 1.0 - uv.y;
    return uv;
}

[shader("fragment")]
float4 fragmentMain(VertexOutput input) : SV_Target
{
    float3 color = float3(0.05, 0.07, 0.12);
    if (u_pc.envmapTex != INVALID_TEX)
    {
        float2 uv = SampleSphericalMap(normalize(input.worldRay));
        color = u_textures[NonUniformResourceIndex(u_pc.envmapTex)].Sample(uv).rgb;
    }

    color = color / (color + float3(1.0));
    color = pow(color, float3(1.0 / 2.2));
    return float4(color, 1.0);
}
