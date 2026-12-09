// Environment prefiltering (EnvironmentLighting). Source is an equirectangular HDR
// panorama with a mip chain; output texels are equirect directions.
//   Mode 0: GGX specular prefilter. Filtered importance sampling (GPU Gems 3, ch. 20):
//           each sample reads the source mip whose texel solid angle matches the
//           sample's, so small bright sources (moon, lamps, sun) integrate smoothly
//           instead of turning into fireflies at high roughness.
//   Mode 1: diffuse irradiance / PI, the exact cosine convolution over every texel of
//           a <= 128-wide source mip (no sampling noise, energy exact for HDR night skies).
//   Mode 2: split-sum BRDF LUT.
// Rotation (cos, sin) turns the source about +Y and Intensity scales it, so the
// skybox and every derived map share one environment radiance.
Texture2D Source : register(t0);
SamplerState LinearSampler : register(s0);

cbuffer FilterCB : register(b0)
{
    float Roughness;
    int Mode;
    int SampleCount;
    float SourceMipCount;
    float RotationCos;
    float RotationSin;
    float Intensity;
    float OutputWidth;
};

struct VSOutput { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };

VSOutput VS_Main(float2 pos : POSITION, float2 uv : TEXCOORD0)
{
    VSOutput o;
    o.pos = float4(pos, 0.0, 1.0);
    o.uv = uv;
    return o;
}

static const float PI = 3.14159265359;

float RadicalInverse(uint bits)
{
    bits = (bits << 16u) | (bits >> 16u);
    bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
    bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
    bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
    bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
    return float(bits) * 2.3283064365386963e-10;
}

float2 Hammersley(uint i, uint count) { return float2(float(i) / count, RadicalInverse(i)); }

float3 UVToDirection(float2 uv)
{
    float longitude = (uv.x - 0.5) * 2.0 * PI;
    float latitude = (0.5 - uv.y) * PI;
    float cosLat = cos(latitude);
    return float3(cosLat * cos(longitude), sin(latitude), cosLat * sin(longitude));
}

float2 DirectionToUV(float3 d)
{
    d = normalize(d);
    return float2(atan2(d.z, d.x) * (0.5 / PI) + 0.5,
                  0.5 - asin(clamp(d.y, -1.0, 1.0)) / PI);
}

// World direction -> source panorama direction (SkyboxRenderer uses the same rotation).
float3 ToSource(float3 d)
{
    return float3(RotationCos * d.x + RotationSin * d.z, d.y,
                  -RotationSin * d.x + RotationCos * d.z);
}

float3 SampleSource(float3 worldDir, float lod)
{
    return Source.SampleLevel(LinearSampler, DirectionToUV(ToSource(worldDir)), lod).rgb * Intensity;
}

float3 TangentSampleToWorld(float3 sampleDir, float3 n)
{
    float3 up = abs(n.y) < 0.999 ? float3(0, 1, 0) : float3(1, 0, 0);
    float3 tangent = normalize(cross(up, n));
    float3 bitangent = cross(n, tangent);
    return tangent * sampleDir.x + bitangent * sampleDir.y + n * sampleDir.z;
}

float3 ImportanceGGX(float2 xi, float roughness, float3 n)
{
    float a = max(roughness * roughness, 0.001);
    float phi = 2.0 * PI * xi.x;
    float cosTheta = sqrt((1.0 - xi.y) / (1.0 + (a * a - 1.0) * xi.y));
    float sinTheta = sqrt(saturate(1.0 - cosTheta * cosTheta));
    return normalize(TangentSampleToWorld(float3(cos(phi) * sinTheta, sin(phi) * sinTheta, cosTheta), n));
}

float DistributionGGX(float ndoth, float roughness)
{
    float a = max(roughness * roughness, 0.001);
    float a2 = a * a;
    float d = ndoth * ndoth * (a2 - 1.0) + 1.0;
    return a2 / (PI * d * d);
}

float GeometrySchlick(float ndotv, float roughness)
{
    float k = roughness * roughness * 0.5;
    return ndotv / max(ndotv * (1.0 - k) + k, 1e-5);
}

float2 IntegrateBRDF(float ndotv, float roughness)
{
    float3 v = float3(sqrt(saturate(1.0 - ndotv * ndotv)), 0, ndotv);
    float a = 0, b = 0;
    [loop] for (uint i = 0; i < (uint)SampleCount; ++i)
    {
        float3 h = ImportanceGGX(Hammersley(i, SampleCount), roughness, float3(0, 0, 1));
        float3 l = normalize(2.0 * dot(v, h) * h - v);
        float ndotl = saturate(l.z);
        float ndoth = saturate(h.z);
        float vdoth = saturate(dot(v, h));
        if (ndotl > 0)
        {
            float g = GeometrySchlick(ndotv, roughness) * GeometrySchlick(ndotl, roughness);
            float visibility = g * vdoth / max(ndoth * ndotv, 1e-5);
            float fc = pow(1.0 - vdoth, 5.0);
            a += (1.0 - fc) * visibility;
            b += fc * visibility;
        }
    }
    return float2(a, b) / SampleCount;
}

// Exact cosine-weighted average radiance over the hemisphere around n (irradiance / PI),
// summed over every texel of the first source mip at most 128 texels wide.
float3 ConvolveIrradiance(float3 n)
{
    float w0, h0, mips;
    Source.GetDimensions(0, w0, h0, mips);
    uint mip = 0;
    float w = w0, h = h0;
    [loop] while (w > 128.0 && mip + 1 < (uint)mips)
    {
        ++mip;
        w = max(1.0, floor(w * 0.5));
        h = max(1.0, floor(h * 0.5));
    }

    float3 sum = 0;
    float weight = 0;
    [loop] for (uint y = 0; y < (uint)h; ++y)
    {
        float latitude = (0.5 - (y + 0.5) / h) * PI;
        float cosLat = cos(latitude), sinLat = sin(latitude);
        // Equirect texel solid angle is proportional to cos(latitude).
        [loop] for (uint x = 0; x < (uint)w; ++x)
        {
            float longitude = ((x + 0.5) / w - 0.5) * 2.0 * PI;
            float3 srcDir = float3(cosLat * cos(longitude), sinLat, cosLat * sin(longitude));
            // Source direction -> world direction (inverse of ToSource).
            float3 worldDir = float3(RotationCos * srcDir.x - RotationSin * srcDir.z, srcDir.y,
                                     RotationSin * srcDir.x + RotationCos * srcDir.z);
            float cosTheta = dot(worldDir, n);
            if (cosTheta > 0.0)
            {
                float wgt = cosTheta * cosLat;
                sum += Source.Load(int3(x, y, mip)).rgb * wgt;
                weight += wgt;
            }
        }
    }
    return sum / max(weight, 1e-6) * Intensity;
}

float4 PS_Main(VSOutput input) : SV_TARGET
{
    if (Mode == 2)
        return float4(IntegrateBRDF(saturate(input.uv.x), saturate(1.0 - input.uv.y)), 0, 1);

    float3 n = UVToDirection(input.uv);
    if (Mode == 1)
        return float4(ConvolveIrradiance(n), 1);

    float srcW, srcH;
    Source.GetDimensions(srcW, srcH);
    float maxLod = SourceMipCount - 1.0;
    if (SampleCount <= 1)
    {
        // Mirror mip: box-downsample the source to the output resolution (no aliasing
        // of stars or lamp pixels when a 4K panorama feeds a 512-wide map).
        float lod = clamp(log2(max(srcW / max(OutputWidth, 1.0), 1.0)), 0.0, maxLod);
        return float4(SampleSource(n, lod), 1);
    }

    // Average solid angle of a mip-0 source texel; scaled by cos(latitude) per sample.
    float texelSolidAngle = (2.0 * PI / srcW) * (PI / srcH);
    float3 sum = 0;
    float weight = 0;
    float3 v = n;
    [loop] for (uint j = 0; j < (uint)SampleCount; ++j)
    {
        float3 h = ImportanceGGX(Hammersley(j, SampleCount), Roughness, n);
        float3 l = normalize(2.0 * dot(v, h) * h - v);
        float ndotl = saturate(dot(n, l));
        if (ndotl > 0)
        {
            // n = v, so pdf(l) = D * NdotH / (4 VdotH) = D / 4.
            float ndoth = saturate(dot(n, h));
            float pdf = DistributionGGX(ndoth, Roughness) * 0.25;
            float sampleSolidAngle = 1.0 / (SampleCount * pdf + 1e-6);
            float cosLat = max(sqrt(saturate(1.0 - l.y * l.y)), 1e-3);
            float lod = 0.5 * log2(sampleSolidAngle / (texelSolidAngle * cosLat)) + 1.0;
            sum += SampleSource(l, clamp(lod, 0.0, maxLod)) * ndotl;
            weight += ndotl;
        }
    }
    return float4(sum / max(weight, 1e-4), 1);
}
