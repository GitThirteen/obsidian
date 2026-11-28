// =============================== //
//  OBSIDIAN - VOLUMETRIC FOG      //
// =============================== //
// Screen-Space Raymarched Volumetric Fog (Depth-Based Beer-Lambert + 3D Noise + Height Falloff)

struct VertexOutput
{
    float4 position : SV_Position;
    [[vk::location(0)]] float2 uv : TEXCOORD0;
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
    uint lightType;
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

struct PushConstants
{
    float4x4 invViewProj;
    float4 cameraPos;
    uint envmapTex;
    uint shadowMaskTex;
    uint depthTex;
};

[[vk::binding(0, 0)]] ConstantBuffer<CameraData> u_camera;
[[vk::binding(1, 0)]] ConstantBuffer<GPULightBlock> u_lights;
[[vk::binding(0, 1)]] Sampler2D u_textures[];
[[vk::push_constant]] PushConstants u_pc;

static const uint INVALID_TEX = 0xFFFFFFFF;
static const float PI = 3.14159265359;
static const int MARCH_STEPS = 24;

// Tunable atmosphere parameters
static const float FOG_START_RADIUS = 4.0;    // Clear sphere around the camera
static const float MAX_FOG_DIST     = 110.0;  // Distance cap
static const float BASE_DENSITY     = 0.032;  // Extinction coefficient
static const float HEIGHT_FALLOFF   = 0.045;  // Exponential vertical thinning above sea level
static const float BASE_HEIGHT      = 0.0;    // Sea-level reference height
static const float NOISE_SCALE      = 0.045;  // 3D noise spatial frequency
static const float NOISE_STRENGTH   = 0.45;   // [0..1] amount of wispy density variation

float hash31(float3 p)
{
    p = frac(p * 0.1031);
    p += dot(p, p.yzx + 33.33);
    return frac((p.x + p.y) * p.z);
}

float valueNoise3D(float3 p)
{
    float3 i = floor(p);
    float3 f = frac(p);
    float3 u = f * f * (3.0 - 2.0 * f);

    float n000 = hash31(i + float3(0, 0, 0));
    float n100 = hash31(i + float3(1, 0, 0));
    float n010 = hash31(i + float3(0, 1, 0));
    float n110 = hash31(i + float3(1, 1, 0));
    float n001 = hash31(i + float3(0, 0, 1));
    float n101 = hash31(i + float3(1, 0, 1));
    float n011 = hash31(i + float3(0, 1, 1));
    float n111 = hash31(i + float3(1, 1, 1));

    float nx00 = lerp(n000, n100, u.x);
    float nx10 = lerp(n010, n110, u.x);
    float nx01 = lerp(n001, n101, u.x);
    float nx11 = lerp(n011, n111, u.x);

    float nxy0 = lerp(nx00, nx10, u.y);
    float nxy1 = lerp(nx01, nx11, u.y);
    return lerp(nxy0, nxy1, u.z);
}

float fbmNoise(float3 p)
{
    float val = 0.0;
    float amp = 0.6;
    val += amp * valueNoise3D(p);
    p *= 2.03;
    amp *= 0.5;
    val += amp * valueNoise3D(p);
    return val / 0.9;
}

// Interleaved Gradient Noise (Jimenez 2014) to dither raymarch steps
float interleavedGradientNoise(float2 pixelPos)
{
    float3 magic = float3(0.06711056, 0.00583715, 52.9829189);
    return frac(magic.z * frac(dot(pixelPos, magic.xy)));
}

// Henyey-Greenstein phase function for forward sun scattering
float phaseHG(float cosTheta, float g)
{
    float g2 = g * g;
    float denom = max(1.0 + g2 - 2.0 * g * cosTheta, 1e-4);
    return (1.0 - g2) / (4.0 * PI * pow(denom, 1.5));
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
    if (u_pc.depthTex == INVALID_TEX)
    {
        return float4(0.0, 0.0, 0.0, 0.0);
    }

    float z = u_textures[NonUniformResourceIndex(u_pc.depthTex)].SampleLevel(input.uv, 0.0).r;
    float3 cameraPos = u_camera.globalCameraPos.xyz;

    // Reconstruct world-space ray direction and surface distance (infinite reverse-Z)
    float depthDist = MAX_FOG_DIST;
    float3 rayDir;

    if (z > 1e-5)
    {
        float4 clip = float4(input.uv * 2.0 - 1.0, z, 1.0);
        float4 worldW = mul(u_pc.invViewProj, clip);
        float3 worldPos = worldW.xyz / worldW.w;
        float3 rayVec = worldPos - cameraPos;
        float dist = length(rayVec);
        rayDir = rayVec / max(dist, 1e-6);
        depthDist = min(dist, MAX_FOG_DIST);
    }
    else
    {
        // Skybox / infinite far plane
        float4 clip = float4(input.uv * 2.0 - 1.0, 0.0001, 1.0);
        float4 worldW = mul(u_pc.invViewProj, clip);
        float3 worldPos = worldW.xyz / worldW.w;
        rayDir = normalize(worldPos - cameraPos);
    }

    float tStart = FOG_START_RADIUS;
    float tEnd = depthDist;
    if (tEnd <= tStart)
    {
        return float4(0.0, 0.0, 0.0, 0.0);
    }

    float marchDist = tEnd - tStart;
    float stepSize = marchDist / float(MARCH_STEPS);
    float jitter = interleavedGradientNoise(input.position.xy);

    // Base mist color + directional in-scattering
    float3 mistColor = float3(0.42, 0.48, 0.54);
    float3 sunScatter = float3(0.0);
    if (u_lights.directional.intensity > 0.0)
    {
        float3 sunDir = normalize(u_lights.directional.direction);
        float cosTheta = dot(rayDir, sunDir);
        float phase = phaseHG(cosTheta, 0.55);
        sunScatter = u_lights.directional.color * u_lights.directional.intensity * phase * 0.65;
    }
    float3 scatterColor = mistColor + sunScatter;

    float T = 1.0;
    float3 inScatter = float3(0.0);

    for (int i = 0; i < MARCH_STEPS; ++i)
    {
        float t = tStart + (float(i) + jitter) * stepSize;
        float3 p = cameraPos + rayDir * t;

        float heightFactor = exp(-max(p.y - BASE_HEIGHT, 0.0) * HEIGHT_FALLOFF);
        float noiseVal = fbmNoise(p * NOISE_SCALE);
        float densityMod = lerp(1.0, noiseVal * 1.4, NOISE_STRENGTH);
        float localDensity = BASE_DENSITY * heightFactor * densityMod;

        float stepT = exp(-localDensity * stepSize);
        inScatter += T * scatterColor * (1.0 - stepT);
        T *= stepT;

        if (T < 0.01) break;
    }

    float alpha = saturate(1.0 - T);
    if (alpha < 1e-4)
    {
        return float4(0.0, 0.0, 0.0, 0.0);
    }

    // Hardware transparent blend: out.rgb * out.a + scene * (1 - out.a)
    float3 outColor = inScatter / alpha;
    return float4(outColor, alpha);
}
