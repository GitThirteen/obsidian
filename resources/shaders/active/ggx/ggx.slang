// =============================== //
//      OBSIDIAN - GGX SHADER      //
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
    [[vk::location(0)]] float2 uv       : TEXCOORD0;
    [[vk::location(1)]] float3 normal   : NORMAL;
    [[vk::location(2)]] float3 worldPos : TEXCOORD1;
};

struct CameraData
{
    float4x4 viewProj;
    float4 globalCameraPos;
};

struct AmbientLight
{
    float3 color;
    float intensity;
};

struct DirectionalLight
{
    float3 color;
    float intensity;
    float3 direction;
    float _pad;
};

struct SceneLight
{
    float3 color;
    float intensity;
    float3 position;
    uint lightType; // 0 = Point, 1 = Spot/Cone, 2 = AreaQuad, 3 = AreaTriangle
    float3 direction;
    float radius;
    float3 edge1;
    float _pad1;
    float3 edge2;
    float _pad2;
    float innerCutoff;
    float outerCutoff;
    float falloff;
    float _pad;
};

struct GPULightBlock
{
    AmbientLight ambient;
    DirectionalLight directional;
    SceneLight sceneLights[16];
    uint activeSceneLights;
    float3 _pad;
};

struct MaterialUniforms
{
    float4 baseColor;
    float4 params; // x = metallic, y = roughness
    uint albedoTex;
    uint normalTex;
    uint roughnessTex;
    uint aoTex;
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
[[vk::binding(1, 0)]] ConstantBuffer<GPULightBlock> u_lights;
[[vk::binding(0, 1)]] Sampler2D u_textures[];
[[vk::binding(0, 2)]] ConstantBuffer<MaterialUniforms> u_material;
[[vk::push_constant]] PushConstants u_pc;

static const float PI = 3.14159265359;
static const float EPSILON = 0.0001;
static const uint INVALID_TEX = 0xFFFFFFFF;

[shader("vertex")]
VertexOutput vertexMain(VertexInput input)
{
    VertexOutput output;
    float4 worldPos = mul(u_pc.model, float4(input.pos, 1.0));
    output.worldPos = worldPos.xyz;
    output.uv = input.uv;
    output.normal = normalize(mul((float3x3)u_pc.model, input.normal));
    output.position = mul(u_camera.viewProj, worldPos);
    return output;
}

float DistributionGGX(float3 N, float3 H, float roughness)
{
    float alpha = roughness * roughness;
    float alpha2 = alpha * alpha;
    float NdotH = max(dot(N, H), 0.0);
    float NdotH2 = NdotH * NdotH;

    float denom = (NdotH2 * (alpha2 - 1.0) + 1.0);
    denom = PI * denom * denom;

    return alpha2 / max(denom, EPSILON);
}

float GeometrySchlickGGX(float NdotV, float roughness)
{
    float r = roughness + 1.0;
    float k = (r * r) / 8.0;
    float denom = NdotV * (1.0 - k) + k;
    return NdotV / max(denom, EPSILON);
}

float GeometrySmith(float3 N, float3 V, float3 L, float roughness)
{
    float NdotV = max(dot(N, V), 0.0);
    float NdotL = max(dot(N, L), 0.0);
    return GeometrySchlickGGX(NdotV, roughness) * GeometrySchlickGGX(NdotL, roughness);
}

float3 FresnelSchlick(float3 F0, float3 V, float3 H)
{
    float VdotH = max(dot(V, H), 0.0);
    return F0 + (1.0 - F0) * exp2((-5.55473 * VdotH - 6.98316) * VdotH);
}

float3 EvaluateGGX(float3 V, float3 L, float3 N, float3 radiance, float3 albedo, float roughness, float metallic, float3 F0)
{
    float3 H = normalize(V + L);

    float D = DistributionGGX(N, H, roughness);
    float G = GeometrySmith(N, V, L, roughness);
    float3 F = FresnelSchlick(F0, V, H);

    float3 num = D * G * F;
    float denom = max(4.0 * max(dot(N, V), 0.0) * max(dot(N, L), 0.0), EPSILON);
    float3 specular = num / denom;

    float3 kS = F;
    float3 kD = (1.0 - kS) * (1.0 - metallic);

    float NdotL = max(dot(N, L), 0.0);
    float3 lambDiffuse = albedo / PI;
    return (kD * lambDiffuse + specular) * radiance * NdotL;
}

float2 SampleSphericalMap(float3 v)
{
    const float2 invAtan = float2(0.15915494, 0.31830988);
    float2 uv = float2(atan2(v.z, v.x), asin(clamp(v.y, -1.0, 1.0)));
    uv *= invAtan;
    uv += 0.5;
    uv.y = 1.0 - uv.y;
    return uv;
}

[shader("fragment")]
float4 fragmentMain(VertexOutput input) : SV_Target
{
    float4 rawAlbedo = u_material.baseColor;
    // Interleaved Gradient Noise (Jimenez, SIGGRAPH 2014) for dithered LoD cross-fading.
    // lodFade > 0: outgoing LOD; lodFade < 0: incoming LOD.
    if (u_pc.lodFade != 0.0)
    {
        float ign = frac(52.9829189 * frac(dot(input.position.xy, float2(0.06711056, 0.00583715))));
        if (u_pc.lodFade > 0.0) { if (ign < u_pc.lodFade) discard; }
        else                    { if (ign >= -u_pc.lodFade) discard; }
    }

    if (u_material.albedoTex != INVALID_TEX)
    {
        rawAlbedo *= u_textures[NonUniformResourceIndex(u_material.albedoTex)].Sample(input.uv);
    }
    if (rawAlbedo.a < 0.5) discard;
    float3 albedo = rawAlbedo.rgb;

    float roughness = u_material.params.y;
    if (u_material.roughnessTex != INVALID_TEX)
    {
        roughness *= u_textures[NonUniformResourceIndex(u_material.roughnessTex)].Sample(input.uv).r;
    }
    roughness = clamp(roughness, 0.05, 1.0);

    float metallic = u_material.params.x;
    float ao = 1.0;
    if (u_material.aoTex != INVALID_TEX)
    {
        ao = u_textures[NonUniformResourceIndex(u_material.aoTex)].Sample(input.uv).r;
    }

    float3 N = normalize(input.normal);
    float3 V = normalize(u_camera.globalCameraPos.xyz - input.worldPos);
    float3 F0 = lerp(float3(0.04), albedo, metallic);

    float3 Lo = float3(0.0);

    // 1. Directional Light
    if (u_lights.directional.intensity > 0.0)
    {
        float shadow = 1.0;
        if (u_pc.shadowMaskTex != INVALID_TEX)
        {
            uint sw, sh;
            u_textures[NonUniformResourceIndex(u_pc.shadowMaskTex)].GetDimensions(sw, sh);
            float2 screenUV = input.position.xy / max(float2(sw, sh), float2(1.0));
            shadow = u_textures[NonUniformResourceIndex(u_pc.shadowMaskTex)].Sample(screenUV).r;
        }

        float3 L = normalize(u_lights.directional.direction);
        float3 radiance = u_lights.directional.color * u_lights.directional.intensity * shadow;
        Lo += EvaluateGGX(V, L, N, radiance, albedo, roughness, metallic, F0);
    }

    // 2. Scene Lights (Point, Spot/Cone, AreaQuad, AreaTriangle)
    uint count = min(u_lights.activeSceneLights, 16u);
    for (uint i = 0; i < count; ++i)
    {
        SceneLight sl = u_lights.sceneLights[i];
        if (sl.intensity <= 0.0) continue;

        if (sl.lightType == 2 || sl.lightType == 3)
        {
            // Representative-point area light (Karis 2013)
            float3 lightNormal = normalize(cross(sl.edge1, sl.edge2));
            float3 R = reflect(-V, N);
            float denom = dot(R, lightNormal);
            float3 planePoint = input.worldPos - lightNormal * dot(input.worldPos - sl.position, lightNormal);

            if (abs(denom) > EPSILON)
            {
                float t = dot(sl.position - input.worldPos, lightNormal) / denom;
                if (t > 0.0)
                {
                    planePoint = input.worldPos + R * t;
                }
            }

            float3 rel = planePoint - sl.position;
            float e1Len2 = max(dot(sl.edge1, sl.edge1), EPSILON);
            float e2Len2 = max(dot(sl.edge2, sl.edge2), EPSILON);
            float u = dot(rel, sl.edge1) / e1Len2;
            float v = dot(rel, sl.edge2) / e2Len2;

            if (sl.lightType == 2)
            {
                u = clamp(u, 0.0, 1.0);
                v = clamp(v, 0.0, 1.0);
            }
            else
            {
                u = max(u, 0.0);
                v = max(v, 0.0);
                float sum = u + v;
                if (sum > 1.0)
                {
                    u /= sum;
                    v /= sum;
                }
            }

            float3 closest = sl.position + sl.edge1 * u + sl.edge2 * v;
            float3 rawL = closest - input.worldPos;
            float dist = length(rawL);
            float3 L = rawL / max(dist, EPSILON);
            float facing = max(dot(lightNormal, -L), 0.0);
            float area = length(cross(sl.edge1, sl.edge2)) * (sl.lightType == 3 ? 0.5 : 1.0);
            float attenuation = (area * facing) / max(dist * dist, EPSILON);
            float3 radiance = sl.color * sl.intensity * attenuation;
            Lo += EvaluateGGX(V, L, N, radiance, albedo, roughness, metallic, F0);
            continue;
        }

        float3 rawL = sl.position - input.worldPos;
        float dist = length(rawL);
        float3 L = rawL / max(dist, EPSILON);
        float attenuation = 1.0 / max(dist * dist, EPSILON);
        float3 radiance = sl.color * sl.intensity * attenuation;

        if (sl.lightType == 1)
        {
            float3 spotDir = normalize(sl.direction);
            float theta = dot(L, -spotDir);
            float delta = max(sl.innerCutoff - sl.outerCutoff, EPSILON);
            radiance *= clamp((theta - sl.outerCutoff) / delta, 0.0, 1.0);
        }

        Lo += EvaluateGGX(V, L, N, radiance, albedo, roughness, metallic, F0);
    }

    // 3. Ambient / IBL (Diffuse + Specular)
    float3 ambient = u_lights.ambient.color * u_lights.ambient.intensity * albedo * ao;
    if (u_pc.envmapTex != INVALID_TEX)
    {
        float2 uvN = SampleSphericalMap(N);
        float3 irradiance = u_textures[NonUniformResourceIndex(u_pc.envmapTex)].Sample(uvN).rgb;

        float3 R = reflect(-V, N);
        float2 uvR = SampleSphericalMap(normalize(R));
        float3 prefiltered = u_textures[NonUniformResourceIndex(u_pc.envmapTex)].Sample(uvR).rgb;

        float3 F_ibl = FresnelSchlick(F0, V, normalize(V + R));
        float3 kD_ibl = (1.0 - F_ibl) * (1.0 - metallic);
        ambient += (kD_ibl * irradiance * albedo * 0.25 + F_ibl * prefiltered * (1.0 - roughness * 0.7)) * ao;
    }

    float3 color = ambient + Lo;
    color = color / (color + float3(1.0));
    color = pow(color, float3(1.0 / 2.2));

    return float4(color, rawAlbedo.a);
}
