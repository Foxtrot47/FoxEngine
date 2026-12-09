// Physically-based procedural sky (Rayleigh + Mie + Ozone) with multiple scattering
// from a 32x32 LUT (Hillaire 2020, "A Scalable and Production Ready Sky and
// Atmosphere Rendering Technique", section 5.5) and night airglow. Renders into an
// equirectangular HDR target consumed by SkyboxRenderer, EnvironmentLighting,
// VolumetricFog and ReflectionProbes. Sun/moon discs and the starfield / Milky Way
// are not baked in here (this texture is far too low-resolution for crisp discs or
// pinpoint stars); SkyboxRenderer composites them directly in Skybox.hlsl.
// Compiled with FOX_SKY_MS_LUT=1, PS_Main fills the multiple-scattering LUT instead:
// u = cos(sun zenith) * 0.5 + 0.5, v = sqrt(altitude / atmosphere height).

cbuffer ProceduralSkyCB : register(b0)
{
    float3 SunDir;      // unit direction toward sun
    float  Turbidity;   // aerosol/haze multiplier (default 1.0)

    float3 MoonDir;     // unit direction toward moon
    float  StarStrength;

    float3 GroundAlbedo;
    float  SunPower;    // sun irradiance at the top of the atmosphere (sun intensity)

    float  MoonIrradiance; // directional moonlight (ProceduralSky::k_moonIrradiance, storage-scaled)
    float3 _pad;
};

Texture2D    g_msLut  : register(t0); // multiple-scattering transfer (not bound while building it)
SamplerState g_linear : register(s1); // s0 is FullscreenQuad's point sampler

struct VSOutput
{
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
};

VSOutput VS_Main(float2 pos : POSITION, float2 uv : TEXCOORD0)
{
    VSOutput o;
    o.pos = float4(pos, 0.0f, 1.0f);
    o.uv  = uv;
    return o;
}

static const float PI = 3.14159265359f;

// Earth atmosphere parameters (km), Hillaire 2020.
static const float R_PLANET = 6360.0f;
static const float R_ATMO   = 6460.0f;
static const float H_RAYLEIGH = 8.0f;
static const float H_MIE      = 1.2f;

static const float3 BETA_RAYLEIGH = float3(5.802e-3f, 13.558e-3f, 33.100e-3f);
static const float3 BETA_MIE_SCAT = float3(3.996e-3f,  3.996e-3f,  3.996e-3f);
static const float3 BETA_MIE_EXT  = float3(4.440e-3f,  4.440e-3f,  4.440e-3f);
static const float3 BETA_OZONE    = float3(0.650e-3f,  1.881e-3f,  0.085e-3f);

float3 UVToDirection(float2 uv)
{
    float longitude = (uv.x - 0.5f) * 2.0f * PI;
    float latitude  = (0.5f - uv.y) * PI;
    float cosLat    = cos(latitude);
    return float3(cosLat * cos(longitude), sin(latitude), cosLat * sin(longitude));
}

// Ray-sphere intersection from origin ro along unit rd; returns (tNear, tFar).
float2 IntersectSphere(float3 ro, float3 rd, float radius)
{
    float b = dot(ro, rd);
    float c = dot(ro, ro) - radius * radius;
    float d = b * b - c;
    if (d < 0.0f)
        return float2(-1.0f, -1.0f);
    float s = sqrt(d);
    return float2(-b - s, -b + s);
}

float PhaseRayleigh(float cosTheta)
{
    return (3.0f / (16.0f * PI)) * (1.0f + cosTheta * cosTheta);
}

float PhaseMie(float cosTheta, float g)
{
    float g2 = g * g;
    float denom = max(1.0f + g2 - 2.0f * g * cosTheta, 1e-4f);
    return (1.0f / (4.0f * PI)) * ((1.0f - g2) / pow(denom, 1.5f));
}

// Atmosphere density at altitude h (km): x = Rayleigh, y = Mie, z = Ozone.
float3 AtmosphereDensity(float h)
{
    float hClamped = max(h, 0.0f);
    float dR = exp(-hClamped / H_RAYLEIGH);
    float dM = exp(-hClamped / H_MIE);
    float dO = max(0.0f, 1.0f - abs(hClamped - 25.0f) / 15.0f);
    return float3(dR, dM, dO);
}

// Optical depth from point p toward lightDir to top of atmosphere. Samples are
// spaced quadratically (t = tMax * (i / N)^2): near-horizontal paths cross the dense
// lower air in their first few kilometres and the rest in thin air.
float3 OpticalDepthToSpace(float3 p, float3 lightDir, float mieScale)
{
    float2 atmo = IntersectSphere(p, lightDir, R_ATMO);
    float tMax = atmo.y;
    if (tMax <= 0.0f)
        return float3(0.0f, 0.0f, 0.0f);

    // Check if the planet shadows this sample point.
    float2 ground = IntersectSphere(p, lightDir, R_PLANET);
    if (ground.x > 0.0f)
        return float3(1e4f, 1e4f, 1e4f);

    const int k_steps = 6;
    float3 od = 0.0f;
    float tPrev = 0.0f;
    [unroll] for (int i = 0; i < k_steps; ++i)
    {
        float s0 = (i + 0.5f) / k_steps, s1 = (i + 1.0f) / k_steps;
        float tNext = tMax * s1 * s1;
        float3 sp = p + lightDir * (tMax * s0 * s0);
        od += AtmosphereDensity(length(sp) - R_PLANET) * (tNext - tPrev);
        tPrev = tNext;
    }
    return BETA_RAYLEIGH * od.x + (BETA_MIE_EXT * mieScale) * od.y + BETA_OZONE * od.z;
}

// Multiple-scattering radiance per unit sun irradiance and unit scattering
// coefficient at altitude h (km) for a sun at cos zenith mu.
float3 MultiScatter(float h, float mu)
{
    float2 uv = float2(mu * 0.5f + 0.5f, sqrt(saturate(h / (R_ATMO - R_PLANET))));
    return g_msLut.SampleLevel(g_linear, uv, 0).rgb;
}

// Sky radiance + transmittance along view ray rd for a light source of irradiance
// lightPower: single scattering with the real phase functions plus the isotropic
// multiple-scattering term (already including its own light transmittance).
void ScatterSky(float3 rd, float3 lightDir, float lightPower, float mieScale,
                out float3 inScatter, out float3 transmittance)
{
    float3 ro = float3(0.0f, R_PLANET + 0.2f, 0.0f);
    float2 atmo = IntersectSphere(ro, rd, R_ATMO);
    float tMax = atmo.y;

    float2 ground = IntersectSphere(ro, rd, R_PLANET);
    if (ground.x > 0.0f)
        tMax = min(tMax, ground.x);

    // Quadratic spacing: a horizon ray is ~1100 km long but its dense part is the
    // first ~100 km; uniform steps put one sample there and turned the horizon yellow.
    const int k_steps = 20;
    float tPrev = 0.0f;

    float cosTheta = dot(rd, lightDir);
    float pR = PhaseRayleigh(cosTheta);
    float pM = PhaseMie(cosTheta, 0.78f);

    float3 sumScatter = 0.0f;
    float3 viewOD     = 0.0f;

    [loop] for (int i = 0; i < k_steps; ++i)
    {
        float s0 = (i + 0.5f) / k_steps, s1 = (i + 1.0f) / k_steps;
        float tNext = tMax * s1 * s1;
        float dt = tNext - tPrev;
        tPrev = tNext;
        float3 p = ro + rd * (tMax * s0 * s0);
        float r = length(p);
        float h = r - R_PLANET;
        float3 dens = AtmosphereDensity(h);

        // Transmittance to the start of the step; integ below integrates within it.
        float3 stepExt = BETA_RAYLEIGH * dens.x + (BETA_MIE_EXT * mieScale) * dens.y + BETA_OZONE * dens.z;
        float3 stepOD  = stepExt * dt;
        float3 viewT   = exp(-viewOD);
        viewOD += stepOD;

        float3 lightT = exp(-OpticalDepthToSpace(p, lightDir, mieScale));

        float3 scatR = BETA_RAYLEIGH * dens.x;
        float3 scatM = (BETA_MIE_SCAT * mieScale) * dens.y;
        float3 single = scatR * pR + scatM * pM;
        float3 multi  = (scatR + scatM) * MultiScatter(h, dot(p / r, lightDir));

        // Analytic integration across the step for energy stability (integ has units of km).
        float3 stepT = exp(-stepOD);
        float3 integ = (1.0f - stepT) / max(stepExt, 1e-6f);
        sumScatter += viewT * (lightT * single + multi) * integ;
    }

    inScatter     = sumScatter * lightPower;
    transmittance = exp(-viewOD);
}

#if FOX_SKY_MS_LUT
// Hillaire 2020 eq. 5-10: second-order isotropic scattering L2 gathered over 64
// directions from a point at altitude h (sun at cos zenith mu, ground bounce
// included), and the transfer f_ms; the infinite series sums to L2 / (1 - f_ms).
float4 PS_Main(VSOutput input) : SV_TARGET
{
    float mu = input.uv.x * 2.0f - 1.0f;
    float v  = input.uv.y;
    float h  = max(v * v * (R_ATMO - R_PLANET), 0.01f);
    float3 p = float3(0.0f, R_PLANET + h, 0.0f);
    float3 sunDir = float3(sqrt(saturate(1.0f - mu * mu)), mu, 0.0f);
    float mieScale = Turbidity;

    const int k_dirs = 64;
    const int k_steps = 20;
    float3 l2 = 0.0f;
    float3 fms = 0.0f;
    [loop] for (int d = 0; d < k_dirs; ++d)
    {
        // Fibonacci sphere.
        float k = d + 0.5f;
        float cosPhi = 1.0f - 2.0f * k / k_dirs;
        float sinPhi = sqrt(saturate(1.0f - cosPhi * cosPhi));
        float theta = PI * (1.0f + sqrt(5.0f)) * k;
        float3 dir = float3(cos(theta) * sinPhi, cosPhi, sin(theta) * sinPhi);

        float tMax = IntersectSphere(p, dir, R_ATMO).y;
        float tGround = IntersectSphere(p, dir, R_PLANET).x;
        bool hitsGround = tGround > 0.0f;
        if (hitsGround)
            tMax = tGround;
        float tPrev = 0.0f;

        float3 viewT = 1.0f;
        [loop] for (int s = 0; s < k_steps; ++s)
        {
            float s0 = (s + 0.5f) / k_steps, s1 = (s + 1.0f) / k_steps;
            float tNext = max(tMax, 0.0f) * s1 * s1;
            float dt = tNext - tPrev;
            tPrev = tNext;
            float3 x = p + dir * (max(tMax, 0.0f) * s0 * s0);
            float3 dens = AtmosphereDensity(length(x) - R_PLANET);
            float3 ext = BETA_RAYLEIGH * dens.x + (BETA_MIE_EXT * mieScale) * dens.y + BETA_OZONE * dens.z;
            float3 scat = BETA_RAYLEIGH * dens.x + (BETA_MIE_SCAT * mieScale) * dens.y;
            float3 sunT = exp(-OpticalDepthToSpace(x, sunDir, mieScale));
            float3 stepT = exp(-ext * dt);
            float3 integ = (1.0f - stepT) / max(ext, 1e-9f);
            l2  += viewT * scat * sunT * (1.0f / (4.0f * PI)) * integ;
            fms += viewT * scat * integ;
            viewT *= stepT;
        }
        if (hitsGround)
        {
            float3 g = p + dir * tMax;
            float3 n = normalize(g);
            float3 sunT = exp(-OpticalDepthToSpace(g, sunDir, mieScale));
            l2 += viewT * sunT * saturate(dot(n, sunDir)) * GroundAlbedo / PI;
        }
    }
    // Uniform sphere average = integral * isotropic phase 1/(4 PI).
    l2  /= k_dirs;
    fms /= k_dirs;
    return float4(l2 / max(1.0f - fms, 1e-3f), 1.0f);
}
#else

float4 PS_Main(VSOutput input) : SV_TARGET
{
    float3 dir = UVToDirection(input.uv);
    float mieScale = Turbidity;

    float3 sunDir  = SunDir;
    float3 moonDir = MoonDir;

    // Clamp view direction slightly above horizon for upper-hemisphere scatter,
    // and evaluate grounded bounce for dir.y < 0.
    bool belowHorizon = (dir.y < 0.0f);
    float3 skyDir = belowHorizon ? normalize(float3(dir.x, 0.005f, dir.z)) : dir;

    // Solar sky scattering coupled to SunPower.
    float3 sunScatter, sunViewT;
    ScatterSky(skyDir, sunDir, SunPower, mieScale, sunScatter, sunViewT);

    // Lunar sky scattering: dimmer and less saturated than daytime Rayleigh so
    // the night sky reads dark midnight rather than bright blue (especially after
    // ToneMap's scotopic Purkinje shift). Also damp the ~1100 km horizon path
    // pile-up so the night horizon doesn't glow pale grey.
    float3 moonScatter = 0.0f;
    float3 moonViewT   = 1.0f;
    float moonUp = smoothstep(-0.08f, 0.08f, moonDir.y);
    if (moonUp > 0.0f)
    {
        ScatterSky(skyDir, moonDir, MoonIrradiance * moonUp, mieScale, moonScatter, moonViewT);
        float moonLum = dot(moonScatter, float3(0.2126f, 0.7152f, 0.0722f));
        moonScatter = lerp(moonScatter, moonLum.xxx, 0.50f);
        float horizonDamp = lerp(0.22f, 1.0f, smoothstep(0.0f, 0.35f, skyDir.y));
        moonScatter *= horizonDamp;
    }

    // Airglow and starlight background: subtle dark neutral-cool floor on a
    // moonless night.
    float horizonGlow = pow(1.0f - saturate(skyDir.y), 3.0f);
    float3 airglow = float3(0.75f, 0.85f, 1.05f) * (0.00055f * MoonIrradiance) * (1.0f + 0.15f * horizonGlow);

    float3 sky = sunScatter + moonScatter + airglow;

    if (belowHorizon)
    {
        // Lower hemisphere: Lambertian ground lit by the direct sun/moon (through the
        // atmosphere) and roughly by the sky, blended at the horizon.
        float3 sunT = exp(-OpticalDepthToSpace(float3(0.0f, R_PLANET + 0.2f, 0.0f), sunDir, mieScale));
        float3 directIrrad = sunT * (saturate(sunDir.y) * SunPower);
        float3 moonIrrad   = float3(1.0f, 0.96f, 0.90f) * (saturate(moonDir.y) * MoonIrradiance);
        float3 groundColor = GroundAlbedo * ((directIrrad + moonIrrad) / PI + sky * 0.6f);
        float blend = smoothstep(0.0f, -0.08f, dir.y);
        sky = lerp(sky, groundColor, blend);
    }

    return float4(max(sky, 0.0f), 1.0f);
}
#endif
