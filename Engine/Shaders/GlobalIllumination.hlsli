// Reads the light probes of Renderer/GlobalIllumination.h: indirect light from nested grids around the camera.
#ifndef FOX_GLOBAL_ILLUMINATION_HLSLI
#define FOX_GLOBAL_ILLUMINATION_HLSLI

static const int  GI_CASCADES = 4;
static const int3 GI_PROBES = int3(16, 8, 16); // per cascade
static const int  GI_IRRADIANCE_TEXELS = 6;    // octahedral, without the border around them
static const int  GI_DEPTH_TEXELS = 10;

cbuffer GlobalIlluminationCB : register(b10)
{
    int4   GIBase[4];  // grid coordinate of a cascade's first probe; w = 0: never updated
    float4 GISpacing;  // metres between probes, by cascade
    float4 GIDecode;   // 1 / pre-exposure the irradiance is stored with, by cascade
    int    GIEnabled;
    int3   _giPad;
};

// Atlases of tiles, one per probe.
Texture2D<float4> g_giIrradiance : register(t17); // light that arrives, cosine-weighted; a = luminance of the sky in it
Texture2D<float2> g_giDepth      : register(t18); // distance to the surroundings and its square
Texture2D<float4> g_giProbes     : register(t19); // offset from the grid (in spacings); w = updates so far, 0 or less: do not use
SamplerState      g_clampSampler : register(s5);  // also the BRDF LUT and planar reflection

float2 OctEncode(float3 n)
{
    n /= max(abs(n.x) + abs(n.y) + abs(n.z), 1e-6f);
    return n.z >= 0.0f ? n.xy : (1.0f - abs(n.yx)) * float2(n.x >= 0.0f ? 1.0f : -1.0f, n.y >= 0.0f ? 1.0f : -1.0f);
}

float3 OctDecode(float2 e)
{
    float3 n = float3(e, 1.0f - abs(e.x) - abs(e.y));
    if (n.z < 0.0f)
        n.xy = (1.0f - abs(n.yx)) * float2(n.x >= 0.0f ? 1.0f : -1.0f, n.y >= 0.0f ? 1.0f : -1.0f);
    return normalize(n);
}

// A probe keeps its place in the atlas while the grid moves with the camera.
int2 GIProbeTile(int3 grid, int cascade)
{
    const int3 slot = ((grid % GI_PROBES) + GI_PROBES) % GI_PROBES;
    return int2(slot.x + slot.z * GI_PROBES.x, slot.y + cascade * GI_PROBES.y);
}

float2 GIAtlasUV(int2 tile, float3 direction, int texels)
{
    const float2 inside = (OctEncode(direction) * 0.5f + 0.5f) * texels + 1.0f;
    return (float2(tile * (texels + 2)) + inside) /
           float2(GI_PROBES.x * GI_PROBES.z * (texels + 2), GI_PROBES.y * GI_CASCADES * (texels + 2));
}

// Light at a surface, in units of the irradiance maps times IBLIntensity.
struct ProbeLight
{
    float4 Diffuse;  // around the normal; a = luminance of the sky in it, which DiffuseIBLSaturation greyed
    float4 Specular; // around another direction
    float  Cover;    // how much of the light the probes know
};

// One cascade's light; false when none of the probes around the surface can be used.
bool SampleGICascade(int cascade, float3 position, float3 normal, float3 direction, bool specular, out ProbeLight light)
{
    const float  spacing = GISpacing[cascade];
    const float3 biased = position + normal * (0.25f * spacing);
    const float3 local = biased / spacing - float3(GIBase[cascade].xyz);
    const int3   first = clamp(int3(floor(local)), 0, GI_PROBES - 2);
    const float3 t = saturate(local - float3(first));
    light.Diffuse = light.Specular = 0.0f;
    float  weights = 0.0f;
    [loop] for (int i = 0; i < 8; ++i)
    {
        const int3   corner = int3(i & 1, (i >> 1) & 1, (i >> 2) & 1);
        const int3   grid = GIBase[cascade].xyz + first + corner;
        const int2   tile = GIProbeTile(grid, cascade);
        const float4 probe = g_giProbes.Load(int3(tile, 0));
        if (probe.w <= 0.0f)
            continue;
        const float3 probePosition = (float3(grid) + probe.xyz) * spacing;
        const float3 linear3 = lerp(1.0f - t, t, float3(corner));
        // Probes behind the surface count less.
        const float3 toProbe = probePosition - position;
        const float  facing = dot(toProbe / max(length(toProbe), 1e-4f), normal) * 0.5f + 0.5f;
        float weight = facing * facing + 0.2f;
        // Chebyshev's bound on how likely the probe sees this point.
        const float3 fromProbe = biased - probePosition;
        const float  distance = length(fromProbe);
        const float2 moments = g_giDepth.SampleLevel(g_clampSampler, GIAtlasUV(tile, fromProbe / max(distance, 1e-4f), GI_DEPTH_TEXELS), 0);
        if (distance > moments.x)
        {
            const float variance = abs(moments.y - moments.x * moments.x) + 1e-4f;
            const float beyond = distance - moments.x;
            const float seen = variance / (variance + beyond * beyond);
            weight *= max(seen * seen * seen, 0.05f);
        }
        weight = max(weight, 1e-6f);
        if (weight < 0.2f) // fade small ones out faster
            weight *= weight * weight / 0.04f;
        weight *= max(linear3.x * linear3.y * linear3.z, 1e-4f);
        light.Diffuse += weight * g_giIrradiance.SampleLevel(g_clampSampler, GIAtlasUV(tile, normal, GI_IRRADIANCE_TEXELS), 0);
        if (specular)
            light.Specular += weight * g_giIrradiance.SampleLevel(g_clampSampler, GIAtlasUV(tile, direction, GI_IRRADIANCE_TEXELS), 0);
        weights += weight;
    }
    const float scale = GIDecode[cascade] / max(weights, 1e-12f);
    light.Diffuse *= scale;
    light.Specular *= scale;
    light.Cover = 1.0f;
    return weights > 1e-9f;
}

// `direction`: for the specular light, which stays 0 unless `specular`.
ProbeLight SampleGlobalIllumination(float3 position, float3 normal, float3 direction, bool specular)
{
    ProbeLight sum;
    sum.Diffuse = sum.Specular = 0.0f;
    float left = 1.0f;
    if (GIEnabled != 0)
        [loop] for (int cascade = 0; cascade < GI_CASCADES && left > 0.01f; ++cascade)
        {
            if (GIBase[cascade].w == 0)
                continue;
            const float3 local = position / GISpacing[cascade] - float3(GIBase[cascade].xyz);
            const float3 margin = min(local, float3(GI_PROBES - 1) - local);
            const float  weight = saturate(min(margin.x, min(margin.y, margin.z)));
            ProbeLight light;
            if (weight <= 0.0f || !SampleGICascade(cascade, position, normal, direction, specular, light))
                continue;
            sum.Diffuse  += left * weight * light.Diffuse;
            sum.Specular += left * weight * light.Specular;
            left *= 1.0f - weight;
        }
    sum.Cover = 1.0f - left;
    if (left < 1.0f)
    {
        sum.Diffuse /= sum.Cover;
        sum.Specular /= sum.Cover;
    }
    return sum;
}

#endif
