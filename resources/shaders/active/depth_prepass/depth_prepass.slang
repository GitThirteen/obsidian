// =============================== //
//   OBSIDIAN - DEPTH PREPASS      //
// =============================== //

struct VertexInput
{
    [[vk::location(0)]] float3 pos     : POSITION;
    [[vk::location(1)]] float3 normal  : NORMAL;
    [[vk::location(2)]] float2 uv      : TEXCOORD0;
    [[vk::location(3)]] float4 tangent : TANGENT;
};

struct CameraData
{
    float4x4 viewProj;
    float4 globalCameraPos;
};

struct PushConstants
{
    float4x4 model;
    float4 localCameraPos;
    uint envmapTex;
    uint shadowMaskTex;
    uint depthTex;
    float lodFade;
};

[[vk::binding(0, 0)]] ConstantBuffer<CameraData> u_camera;
[[vk::push_constant]] PushConstants u_pc;

[shader("vertex")]
float4 vertexMain(VertexInput input) : SV_Position
{
    float4 worldPos = mul(u_pc.model, float4(input.pos, 1.0));
    return mul(u_camera.viewProj, worldPos);
}

[shader("fragment")]
void fragmentMain(float4 position : SV_Position)
{
    // Interleaved Gradient Noise (Jimenez, SIGGRAPH 2014) matching main-pass LoD cross-fading
    if (u_pc.lodFade != 0.0)
    {
        float ign = frac(52.9829189 * frac(dot(position.xy, float2(0.06711056, 0.00583715))));
        if (u_pc.lodFade > 0.0) { if (ign < u_pc.lodFade) discard; }
        else                    { if (ign >= -u_pc.lodFade) discard; }
    }
}
