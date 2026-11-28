// =============================== //
//    OBSIDIAN - FROXEL FOG        //
// =============================== //
// TODO: Implement Frostbite-style Froxel 3D Volumetric Fog:
// 1. Compute pass (inject): write local fog density + directional/point/spot/area light
//    in-scattering (with shadow map / RT shadow visibility) into a 160x90x64 RGBA16F 3D texture.
// 2. Compute pass (scatter): march front-to-back along Z slices to accumulate transmittance
//    and in-scattered radiance per froxel.
// 3. Fullscreen fragment pass (this entry): sample the 3D froxel volume at (uv, logDepth)
//    and composite over the swapchain via transparent blending.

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
    // TODO: Sample 3D froxel volume texture and return float4(inScatter / alpha, alpha)
    return float4(0.0, 0.0, 0.0, 0.0);
}
