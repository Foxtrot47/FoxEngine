// Visible sky cube: samples the (possibly low-resolution) equirect sky/panorama
// for the background, then composites the night starfield / Milky Way and the
// sun and moon as screen-space discs (Sun.jpg, Moon.jpg, StarsMilkyWay.jpg,
// Solar System Scope, CC BY 4.0; see Engine/Textures/Sky/ATTRIBUTION.md).
// Stars and discs are drawn here, not baked into the 1024x512 equirect sky,
// because that texture has only a few texels per degree — far too coarse for
// crisp stars or sub-degree discs.

cbuffer SkyboxCB : register(b0)
{
    column_major float4x4 ViewProjNoTrans;
    column_major float4x4 CurrViewProjNoJitter;
    column_major float4x4 PrevViewProjNoJitter;
    float    RotationCos;
    float    RotationSin;
    float    Intensity;
    float    ShowDiscs;    // 0/1: procedural sky only (a photo panorama may have its own sun baked in)

    float3   SunDir;       float SunCosRadius;   // cos(sun angular radius)
    float3   MoonDir;      float MoonCosRadius;  // cos(moon angular radius)
    float3   SunColor;     float StarScale;      // rendered disc radiance; starfield linear scale
    float3   MoonColor;    float SkyTurbidity;   // aerosol multiplier for horizon star extinction
    float    PanoramaScale; // pre-exposure / panorama storage scale
    float    SelfLitScale;  // sun and moon discs: ToneMap::SelfLitScale (true radiance -> pre-exposed)
    float    PreExposure;   // stars: physical, so they brighten and fade with the sky as the eye adapts
    float    _pad;
};

Texture2D<float4> g_panorama : register(t0);
Texture2D<float4> g_sunTex   : register(t1);
Texture2D<float4> g_moonTex  : register(t2);
Texture2D<float4> g_starsTex : register(t3);
SamplerState      g_sampler  : register(s0);

struct VSIn  { float3 pos : POSITION; };
struct VSOut
{
    float4 clipPos  : SV_POSITION;
    float3 dir      : TEXCOORD0;
    float4 currClip : TEXCOORD1;
    float4 prevClip : TEXCOORD2;
};

struct PSOut
{
    float4 color    : SV_TARGET0;
    float4 normal   : SV_TARGET1;
    float2 velocity : SV_TARGET2;
};

static const float PI = 3.14159265359f;

VSOut VS_Main(VSIn input)
{
    VSOut o;
    o.dir = input.pos;
    float4 clip = mul(float4(input.pos, 1.0f), ViewProjNoTrans);
    o.clipPos   = clip.xyww;   // force NDC z = 1 so sky sits at the far plane
    o.currClip  = mul(float4(input.pos, 1.0f), CurrViewProjNoJitter);
    o.prevClip  = mul(float4(input.pos, 1.0f), PrevViewProjNoJitter);
    return o;
}

// Orthographic projection of a textured sphere onto the tiny disc around axis n
// (cosRadius = cos of its angular radius): returns (tinted texture colour, coverage
// alpha), alpha 0 outside the disc. Antialiased over ~1 pixel via screen-space
// derivatives. limbDarken applies the sun's visual limb-darkening (Dorch
// coefficient u ~ 0.6); the moon does not limb-darken (it is a dust-rough, not a
// hot gaseous, sphere) but still matches the sphere's own foreshortening.
float4 SampleDisc(float3 d, float3 n, float cosRadius, Texture2D<float4> tex,
                  float3 tint, bool limbDarken)
{
    float cosAngle = dot(d, n);
    float3 up    = abs(n.y) < 0.999f ? float3(0.0f, 1.0f, 0.0f) : float3(1.0f, 0.0f, 0.0f);
    float3 right = normalize(cross(up, n));
    float3 bit   = cross(n, right);

    float sinRadius = max(sqrt(saturate(1.0f - cosRadius * cosRadius)), 1e-6f);
    float3 offset = d - n * cosAngle; // perpendicular component; length = sin(angle to n)
    float x = dot(offset, right) / sinRadius;
    float y = dot(offset, bit)   / sinRadius;
    float r2 = x * x + y * y;
    float r  = sqrt(r2);

    // Compute derivatives before any branch so 2x2 quad lanes never mix with early-outs.
    float aa        = clamp(fwidth(r), 1e-5f, 0.25f);
    float horizonAA = clamp(fwidth(d.y), 1e-5f, 0.01f);
    if (cosAngle <= 0.0f || r >= 1.0f + aa || d.y <= -horizonAA)
        return float4(0.0f, 0.0f, 0.0f, 0.0f);

    float alpha = (1.0f - smoothstep(1.0f - aa, 1.0f + aa, r))
                * smoothstep(-horizonAA, horizonAA, d.y);

    // z = cosine of the angle from disc centre on the orthographic sphere model;
    // reconstructs the front-hemisphere depth so the texture foreshortens at the limb.
    float z = sqrt(saturate(1.0f - r2));
    float lon = atan2(x, z);
    float lat = asin(clamp(y, -1.0f, 1.0f));
    float2 uv = float2(lon * (0.5f / PI) + 0.5f, 0.5f - lat / PI);

    float3 albedo = tex.SampleLevel(g_sampler, uv, 0).rgb;
    float limb = limbDarken ? (0.4f + 0.6f * z) : 1.0f;
    return float4(albedo * tint * limb, alpha);
}

// Samples the 16K equirectangular Stars + Milky Way map tilted into a galactic
// arch across the sky, with seam-free mip selection and atmospheric extinction
// near the horizon.
float3 SampleStars(float3 d, float starScale, float turbidity)
{
    const float3 galUp     = normalize(float3(0.35f, 0.62f, -0.70f));
    const float3 galCenter = normalize(float3(0.0f, 1.0f, 0.0f) - galUp * galUp.y);
    const float3 galSide   = cross(galUp, galCenter);

    float3 g = float3(dot(d, galCenter), dot(d, galUp), dot(d, galSide));
    float2 uv = float2(atan2(g.z, g.x) * (0.5f / PI) + 0.5f,
                       0.5f - asin(clamp(g.y, -1.0f, 1.0f)) / PI);

    // Compute wrapped UV derivatives before any branch so 2x2 quad lanes stay
    // valid and the U = 0/1 wrap seam never triggers coarse mip selection.
    float2 gradX = ddx(uv);
    float2 gradY = ddy(uv);
    gradX.x -= round(gradX.x);
    gradY.x -= round(gradY.x);

    if (starScale <= 0.0f || d.y <= -0.01f)
        return float3(0.0f, 0.0f, 0.0f);

    float3 stars = g_starsTex.SampleGrad(g_sampler, uv, gradX, gradY).rgb;

    float airmass = 1.0f / (max(d.y, 0.0f) + 0.025f);
    float3 zenithOD = float3(0.056f, 0.136f, 0.266f)
                    + float3(0.0053f, 0.0053f, 0.0053f) * turbidity;
    float3 viewT = exp(-zenithOD * airmass);
    float horizonFade = smoothstep(-0.01f, 0.14f, d.y);

    return stars * viewT * (starScale * horizonFade);
}

PSOut PS_Main(VSOut input)
{
    float3 d = normalize(input.dir);
    // Match EnvironmentFilter.hlsl ToSource() so visible sky and IBL stay aligned.
    float3 s = float3(RotationCos * d.x + RotationSin * d.z, d.y,
                      -RotationSin * d.x + RotationCos * d.z);
    float  u = atan2(s.z, s.x) * (0.5f / PI) + 0.5f;
    float  v = 0.5f - asin(clamp(s.y, -1.0f, 1.0f)) / PI;
    float3 color = g_panorama.SampleLevel(g_sampler, float2(u, v), 0).rgb * (Intensity * PanoramaScale);

    if (ShowDiscs > 0.5f)
    {
        color += SampleStars(d, StarScale * Intensity * PreExposure, SkyTurbidity);
        float4 moon = SampleDisc(d, MoonDir, MoonCosRadius, g_moonTex, MoonColor * (Intensity * SelfLitScale), false);
        color = lerp(color, moon.rgb, moon.a);
        float4 sun = SampleDisc(d, SunDir, SunCosRadius, g_sunTex, SunColor * (Intensity * SelfLitScale), true);
        color = lerp(color, sun.rgb, sun.a);
    }

    PSOut o;
    o.color  = float4(color, 1.0f);
    o.normal = float4(0.5f, 0.5f, 0.5f, 1.0f);
    float2 currNDC = input.currClip.xy / max(input.currClip.w, 1e-4f);
    o.velocity = float2(0.0f, 0.0f);
    if (input.prevClip.w > 1e-4f)
    {
        float2 prevNDC = input.prevClip.xy / input.prevClip.w;
        o.velocity = (currNDC - prevNDC) * float2(0.5f, -0.5f);
    }
    return o;
}
