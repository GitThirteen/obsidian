// =============================== //
//   OBSIDIAN - LOD DEBUG SHADER   //
// =============================== //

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
    [[vk::location(0)]] float3 normal : NORMAL;
};

struct CameraData
{
    float4x4 viewProj;
    float4 globalCameraPos;
};

struct PushConstants
{
    float4x4 model;
    float4 localCameraPos; // w = lodIndex
    uint envmapTex;
    uint shadowMaskTex;
    uint depthTex;
    float lodFade;
};

[[vk::binding(0, 0)]] ConstantBuffer<CameraData> u_camera;
[[vk::push_constant]] PushConstants u_pc;

[shader("vertex")]
VertexOutput vertexMain(VertexInput input)
{
    VertexOutput output;
    float4 worldPos = mul(u_pc.model, float4(input.pos, 1.0));
    output.position = mul(u_camera.viewProj, worldPos);
    output.normal = normalize(mul((float3x3)u_pc.model, input.normal));
    return output;
}

float3 lodColor(uint lod)
{
    if (lod == 0) return float3(0.15, 0.85, 0.25); // LOD0 (100%): Green
    if (lod == 1) return float3(0.95, 0.85, 0.15); // LOD1  (50%): Yellow
    if (lod == 2) return float3(0.95, 0.45, 0.10); // LOD2  (25%): Orange
    if (lod == 3) return float3(0.90, 0.15, 0.15); // LOD3  (12%): Red
    return float3(0.85, 0.15, 0.90);               // LOD4+  (5%): Magenta
}

[shader("fragment")]
float4 fragmentMain(VertexOutput input) : SV_Target
{
    // Interleaved Gradient Noise (Jimenez, SIGGRAPH 2014) so dithered LoD transitions are visible
    if (u_pc.lodFade != 0.0)
    {
        float ign = frac(52.9829189 * frac(dot(input.position.xy, float2(0.06711056, 0.00583715))));
        if (u_pc.lodFade > 0.0) { if (ign < u_pc.lodFade) discard; }
        else                    { if (ign >= -u_pc.lodFade) discard; }
    }

    uint lod = (uint)max(0.0, u_pc.localCameraPos.w + 0.5);
    float3 base = lodColor(lod);

    // Subtle directional + hemisphere shading so 3D geometry remains readable
    float3 N = normalize(input.normal);
    float ndl = saturate(dot(N, normalize(float3(0.4, 0.8, 0.4)))) * 0.65 + 0.35;
    return float4(base * ndl, 1.0);
}
