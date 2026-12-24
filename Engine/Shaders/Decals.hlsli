// Projected box decals.
#ifndef FOX_DECALS_HLSLI
#define FOX_DECALS_HLSLI

static uint2 g_decalMask; // the instance's DecalMask, set before ApplyDecals runs

struct DecalData
{
    row_major float4x4 WorldToDecal;
    float3 AxisX;  float AngleFadeScale; // receiver fade = saturate(dot(n, AxisY) * scale + bias)
    float3 AxisY;  float AngleFadeBias;
    float3 AxisZ;  float Opacity;
    float3 Color;  float Roughness;
    float  Metallic; float NormalStrength; int AlbedoSlice; int NormalSlice; // slice -1 = none
    uint   Flags;  float3 _decalPad;     // 1 affect albedo, 2 affect roughness/metallic
};
StructuredBuffer<DecalData>    g_decals             : register(t30);
Texture2DArray                 g_decalAlbedo        : register(t31);
Texture2DArray                 g_decalNormal        : register(t32);
SamplerState                   g_decalSampler       : register(s3);

// Blends this draw's projected decals (DecalMask, lowest index first) into the
// surface before lighting: albedo and roughness/metallic by coverage, the normal
// toward the decal's normal map in the decal's own tangent frame. gN is the
// geometric normal the angle fade compares with the decal's +Y. specGloss: F0
// comes from the material texture and blends toward the decal's here (the
// metal/roughness caller recomputes it from albedo and metallic). Returns true
// when any decal covered the pixel. dPdx and dPdy, the derivatives of worldPos, are the caller's:
// which decals cover a pixel varies across a quad.
bool ApplyDecals(float3 worldPos, float3 dPdx, float3 dPdy, float3 gN, bool specGloss, inout float3 albedo, inout float3 N,
                 inout float roughness, inout float metallic, inout float3 F0)
{
    bool applied = false;
    [loop] for (uint word = 0; word < 2; ++word)
    {
        uint bits = word == 0 ? g_decalMask.x : g_decalMask.y;
        [loop] while (bits != 0)
        {
            const uint index = word * 32 + firstbitlow(bits);
            bits &= bits - 1;
            const DecalData d = g_decals[index];
            const float3 p = mul(float4(worldPos, 1.0f), d.WorldToDecal).xyz;
            if (any(abs(p) > 0.5f))
                continue;
            // Receivers facing away from the projection fade out, and so does the
            // box's top and bottom eighth, so a thin box ends softly.
            const float fade = saturate(dot(gN, d.AxisY) * d.AngleFadeScale + d.AngleFadeBias)
                             * saturate((0.5f - abs(p.y)) * 8.0f);
            if (fade <= 0.0f)
                continue;
            const float3x3 toDecal = (float3x3)d.WorldToDecal;
            const float2 uv = float2(p.x + 0.5f, 0.5f - p.z);
            const float2 gx = mul(dPdx, toDecal).xz * float2(1.0f, -1.0f);
            const float2 gy = mul(dPdy, toDecal).xz * float2(1.0f, -1.0f);
            float4 color = float4(1.0f, 1.0f, 1.0f, 1.0f);
            if (d.AlbedoSlice >= 0)
                color = g_decalAlbedo.SampleGrad(g_decalSampler, float3(uv, d.AlbedoSlice), gx, gy);
            const float a = color.a * d.Opacity * fade;
            if (a <= 0.0f)
                continue;
            const float3 decalAlbedo = color.rgb * d.Color;
            if ((d.Flags & 1u) != 0u)
                albedo = lerp(albedo, decalAlbedo, a);
            if ((d.Flags & 2u) != 0u)
            {
                roughness = lerp(roughness, d.Roughness, a);
                metallic  = lerp(metallic, d.Metallic, a);
                if (specGloss)
                    F0 = lerp(F0, lerp(float3(0.04f, 0.04f, 0.04f), decalAlbedo, d.Metallic), a);
            }
            if (d.NormalSlice >= 0 && d.NormalStrength > 0.0f)
            {
                float2 rg = g_decalNormal.SampleGrad(g_decalSampler, float3(uv, d.NormalSlice), gx, gy).rg
                          * 2.0f - 1.0f;
                const float3 nt = float3(rg, sqrt(saturate(1.0f - dot(rg, rg))));
                // +u along AxisX, +v along -AxisZ, both laid onto the surface.
                float3 T = d.AxisX - N * dot(N, d.AxisX);
                float3 B = -d.AxisZ - N * dot(N, -d.AxisZ);
                if (dot(T, T) > 1e-6f && dot(B, B) > 1e-6f)
                {
                    T = normalize(T);
                    B = B - T * dot(T, B);
                    if (dot(B, B) > 1e-6f)
                    {
                        const float3 decalN = normalize(T * nt.x + normalize(B) * nt.y + N * nt.z);
                        N = normalize(lerp(N, decalN, a * d.NormalStrength));
                    }
                }
            }
            applied = true;
        }
    }
    return applied;
}

#endif
