// Surface reflection: Cook-Torrance with GGX, Smith-Schlick and Schlick, and the clearcoat lobe.
#ifndef FOX_BRDF_HLSLI
#define FOX_BRDF_HLSLI

static const float PI = 3.14159265359f;

float NDF_GGX(float NdotH, float roughness)
{
    float a  = roughness * roughness;
    float a2 = a * a;
    float d  = NdotH * NdotH * (a2 - 1.0f) + 1.0f;
    return a2 / max(PI * d * d, 1e-5f);
}

float G_SchlickGGX(float NdotX, float roughness)
{
    float r = roughness + 1.0f;
    float k = (r * r) / 8.0f;
    return NdotX / max(NdotX * (1.0f - k) + k, 1e-5f);
}

float3 F_Schlick(float cosTheta, float3 F0)
{
    return F0 + (1.0f - F0) * pow(saturate(1.0f - cosTheta), 5.0f);
}

float3 F_SchlickRoughness(float cosTheta, float3 F0, float roughness)
{
    float3 r = max(float3(1.0f - roughness, 1.0f - roughness, 1.0f - roughness), F0);
    return F0 + (r - F0) * pow(saturate(1.0f - cosTheta), 5.0f);
}

// Cook-Torrance BRDF times NdotL (ready to multiply by lightColor).
float3 CookTorrance(float3 N, float3 V, float3 L,
                    float3 albedo, float roughness, float metallic, float3 F0)
{
    float3 H    = normalize(L + V);
    float NdotV = max(dot(N, V), 1e-4f);
    float NdotL = max(dot(N, L), 0.0f);
    float NdotH = max(dot(N, H), 0.0f);
    float VdotH = max(dot(V, H), 0.0f);

    float  D = NDF_GGX(NdotH, roughness);
    float  G = G_SchlickGGX(NdotV, roughness) * G_SchlickGGX(NdotL, roughness);
    float3 F = F_Schlick(VdotH, F0);

    float3 spec = D * G * F / max(4.0f * NdotV * NdotL, 1e-5f);
    float3 kD   = (1.0f - F) * (1.0f - metallic);
    return (kD * albedo / PI + spec) * NdotL;
}

// Clearcoat dielectric specular lobe (F0 = 0.04) times NdotL.
float ClearcoatSpecular(float3 Nv, float3 V, float3 L, float coatRough)
{
    float NdotL = dot(Nv, L);
    if (NdotL <= 0.0f)
        return 0.0f;
    float3 Hsum  = L + V;
    float  Hlen2 = dot(Hsum, Hsum);
    float3 H     = Hlen2 > 1e-8f ? Hsum * rsqrt(Hlen2) : Nv;
    float NdotV  = max(dot(Nv, V), 1e-4f);
    float NdotH  = saturate(dot(Nv, H));
    float VdotH  = saturate(dot(V, H));

    float a  = coatRough * coatRough;
    float a2 = a * a;
    float oneMinusNdotH2 = 1.0f - NdotH * NdotH;
    float d  = NdotH * NdotH * a2 + oneMinusNdotH2;
    float D  = a2 / max(PI * d * d, 1e-12f);

    float r  = coatRough + 1.0f;
    float k  = (r * r) / 8.0f;
    float gv = max(NdotV * (1.0f - k) + k, 1e-5f);
    float gl = max(NdotL * (1.0f - k) + k, 1e-5f);
    float Vis = 0.25f / (gv * gl);

    float F  = 0.04f + 0.96f * pow(1.0f - VdotH, 5.0f);
    return D * Vis * F * NdotL;
}

#endif
