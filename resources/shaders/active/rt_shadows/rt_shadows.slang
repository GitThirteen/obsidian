// =============================== //
//  OBSIDIAN - RT SHADOWS SHADER   //
// =============================== //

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

struct Triangle
{
    float4 v0;
    float4 v1;
    float4 v2;
};

// Flat 32-byte BVH2 node matching SceneManager::GPUBVHNode
struct GPUBVHNode
{
    float3 bboxMin;
    uint leftOrFirst; // Internal: left child idx in u_blasNodes; Leaf: local first tri offset
    float3 bboxMax;
    uint count;       // 0 = internal (right = left + 1), >0 = leaf triangle count
};

// Flat 32-byte Scene TLAS node matching SceneManager::GPUTLASNode
struct GPUTLASNode
{
    float3 bboxMin;
    uint leftOrInst;  // Internal: left child idx; Leaf: GPUInstance index
    float3 bboxMax;
    uint rightOrFlag; // 0xFFFFFFFF = leaf, otherwise right child idx
};

// Per-object instance record matching SceneManager::GPUInstance
struct GPUInstance
{
    float4x4 invModel;
    uint blasRoot;
    uint triOffset;
    uint _pad0;
    uint _pad1;
};

struct PushConstants
{
    float4x4 invViewProj;
    float4 params;      // x = bias (0.01), y = maxDist (10000.0)
    uint depthTex;
    uint triangleCount;
    uint tlasNodeCount;
    uint instanceCount;
};

[[vk::binding(0, 0)]] ConstantBuffer<CameraData> u_camera;
[[vk::binding(1, 0)]] ConstantBuffer<GPULightBlock> u_lights;
[[vk::binding(0, 1)]] Sampler2D u_textures[];
[[vk::binding(0, 2)]] StructuredBuffer<Triangle> u_triangles;
[[vk::binding(1, 2)]] RWTexture2D<float4> u_shadowMask;
[[vk::binding(2, 2)]] StructuredBuffer<GPUBVHNode> u_blasNodes;
[[vk::binding(3, 2)]] StructuredBuffer<GPUTLASNode> u_tlasNodes;
[[vk::binding(4, 2)]] StructuredBuffer<GPUInstance> u_instances;
[[vk::push_constant]] PushConstants u_pc;

static const float EPSILON = 1e-4;
static const uint INVALID_TEX = 0xFFFFFFFF;
static const uint TLAS_LEAF_FLAG = 0xFFFFFFFF;

float3 safeInvDir(float3 d)
{
    return float3(
        abs(d.x) < 1e-8 ? (d.x >= 0.0 ? 1e15 : -1e15) : (1.0 / d.x),
        abs(d.y) < 1e-8 ? (d.y >= 0.0 ? 1e15 : -1e15) : (1.0 / d.y),
        abs(d.z) < 1e-8 ? (d.z >= 0.0 ? 1e15 : -1e15) : (1.0 / d.z)
    );
}

bool intersectAABB(float3 ro, float3 invDir, float3 bmin, float3 bmax, float maxDist, out float tHit)
{
    float3 t0 = (bmin - ro) * invDir;
    float3 t1 = (bmax - ro) * invDir;
    float3 tsmaller = min(t0, t1);
    float3 tbigger  = max(t0, t1);
    float tmin = max(max(tsmaller.x, tsmaller.y), max(tsmaller.z, EPSILON));
    float tmax = min(min(tbigger.x, tbigger.y), min(tbigger.z, maxDist));
    tHit = tmin;
    return tmin <= tmax;
}

// Moller-Trumbore ray-triangle intersection (any-hit shadow test)
bool intersectTriangle(float3 ro, float3 rd, Triangle tri, float maxDist)
{
    float3 v0 = tri.v0.xyz;
    float3 e1 = tri.v1.xyz - v0;
    float3 e2 = tri.v2.xyz - v0;
    float3 h = cross(rd, e2);
    float a = dot(e1, h);

    if (abs(a) < EPSILON) return false;

    float f = 1.0 / a;
    float3 s = ro - v0;
    float u = f * dot(s, h);
    if (u < 0.0 || u > 1.0) return false;

    float3 q = cross(s, e1);
    float v = f * dot(rd, q);
    if (v < 0.0 || u + v > 1.0) return false;

    float t = f * dot(e2, q);
    return (t > EPSILON && t < maxDist);
}

// Traverse a single mesh's local-space SAH BVH2 BLAS
bool traceBLASShadow(uint blasRoot, uint triOffset, float3 ro, float3 rd, float maxDist)
{
    float3 invDir = safeInvDir(rd);
    uint stack[64];
    int sp = 0;

    float rootT;
    GPUBVHNode root = u_blasNodes[blasRoot];
    if (!intersectAABB(ro, invDir, root.bboxMin, root.bboxMax, maxDist, rootT)) return false;
    stack[sp++] = blasRoot;

    while (sp > 0)
    {
        GPUBVHNode node = u_blasNodes[stack[--sp]];
        if (node.count > 0)
        {
            uint base = triOffset + node.leftOrFirst;
            for (uint i = 0; i < node.count; ++i)
            {
                if (intersectTriangle(ro, rd, u_triangles[base + i], maxDist))
                {
                    return true;
                }
            }
        }
        else
        {
            uint leftIdx = node.leftOrFirst;
            uint rightIdx = leftIdx + 1;
            float tl, tr;
            bool hl = intersectAABB(ro, invDir, u_blasNodes[leftIdx].bboxMin, u_blasNodes[leftIdx].bboxMax, maxDist, tl);
            bool hr = intersectAABB(ro, invDir, u_blasNodes[rightIdx].bboxMin, u_blasNodes[rightIdx].bboxMax, maxDist, tr);

            if (hl && hr)
            {
                // Push far child first so near child is popped first
                if (tl < tr)
                {
                    if (sp < 64) stack[sp++] = rightIdx;
                    if (sp < 64) stack[sp++] = leftIdx;
                }
                else
                {
                    if (sp < 64) stack[sp++] = leftIdx;
                    if (sp < 64) stack[sp++] = rightIdx;
                }
            }
            else if (hl && sp < 64) stack[sp++] = leftIdx;
            else if (hr && sp < 64) stack[sp++] = rightIdx;
        }
    }
    return false;
}

// Two-level GPU TLAS -> BLAS shadow ray traversal
bool traceShadowRay(float3 origin, float3 dir, float maxDist)
{
    if (u_pc.tlasNodeCount == 0 || u_pc.instanceCount == 0) return false;

    float3 invDir = safeInvDir(dir);
    uint stack[32];
    int sp = 0;

    float rootT;
    if (!intersectAABB(origin, invDir, u_tlasNodes[0].bboxMin, u_tlasNodes[0].bboxMax, maxDist, rootT))
    {
        return false;
    }
    stack[sp++] = 0;

    while (sp > 0)
    {
        GPUTLASNode node = u_tlasNodes[stack[--sp]];
        if (node.rightOrFlag == TLAS_LEAF_FLAG)
        {
            GPUInstance inst = u_instances[node.leftOrInst];
            float3 localOrigin = mul(inst.invModel, float4(origin, 1.0)).xyz;
            float3 localDirRaw = mul(inst.invModel, float4(dir, 0.0)).xyz;
            float dirScale = length(localDirRaw);
            if (dirScale > 1e-8)
            {
                if (traceBLASShadow(inst.blasRoot, inst.triOffset, localOrigin, localDirRaw / dirScale, maxDist * dirScale))
                {
                    return true;
                }
            }
        }
        else
        {
            uint leftIdx = node.leftOrInst;
            uint rightIdx = node.rightOrFlag;
            float tl, tr;
            bool hl = intersectAABB(origin, invDir, u_tlasNodes[leftIdx].bboxMin, u_tlasNodes[leftIdx].bboxMax, maxDist, tl);
            bool hr = intersectAABB(origin, invDir, u_tlasNodes[rightIdx].bboxMin, u_tlasNodes[rightIdx].bboxMax, maxDist, tr);

            if (hl && hr)
            {
                if (tl < tr)
                {
                    if (sp < 32) stack[sp++] = rightIdx;
                    if (sp < 32) stack[sp++] = leftIdx;
                }
                else
                {
                    if (sp < 32) stack[sp++] = leftIdx;
                    if (sp < 32) stack[sp++] = rightIdx;
                }
            }
            else if (hl && sp < 32) stack[sp++] = leftIdx;
            else if (hr && sp < 32) stack[sp++] = rightIdx;
        }
    }

    return false;
}

[shader("compute")]
[numthreads(16, 16, 1)]
void computeMain(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    uint width, height;
    u_shadowMask.GetDimensions(width, height);

    uint2 coord = dispatchThreadId.xy;
    if (coord.x >= width || coord.y >= height) return;

    if (u_pc.depthTex == INVALID_TEX || u_lights.directional.intensity <= 0.0)
    {
        u_shadowMask[coord] = float4(1.0, 1.0, 1.0, 1.0);
        return;
    }

    float2 uv = (float2(coord) + 0.5) / float2(width, height);
    float z = u_textures[NonUniformResourceIndex(u_pc.depthTex)].SampleLevel(uv, 0.0).r;

    // Reverse-Z: z == 0.0 is skybox / infinite far plane
    if (z <= EPSILON)
    {
        u_shadowMask[coord] = float4(1.0, 1.0, 1.0, 1.0);
        return;
    }

    float4 clip = float4(uv * 2.0 - 1.0, z, 1.0);
    float4 worldW = mul(u_pc.invViewProj, clip);
    float3 worldPos = worldW.xyz / worldW.w;

    float bias = (u_pc.params.x > 0.0) ? u_pc.params.x : 0.01;
    float maxDist = (u_pc.params.y > 0.0) ? u_pc.params.y : 10000.0;

    float3 rayDir = normalize(u_lights.directional.direction);
    float3 rayOrigin = worldPos + rayDir * bias;

    bool shadowed = traceShadowRay(rayOrigin, rayDir, maxDist);
    float lit = shadowed ? 0.0 : 1.0;
    u_shadowMask[coord] = float4(lit, lit, lit, 1.0);
}
