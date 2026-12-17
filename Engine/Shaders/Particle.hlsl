// GPU Particle billboard render shader.
// Reads instance data from a StructuredBuffer populated by compute shaders.

Texture2D    g_particleTex : register(t0);
Texture2D    g_depthTex    : register(t1);
SamplerState g_sampler     : register(s0);

struct InstanceData
{
    float4 posAndSize;
    float4 color;
    float  normalizedAge;
    float  seed;
    float3 velocity;
    float _pad;
};

StructuredBuffer<InstanceData> g_instances : register(t2);

cbuffer ParticleCameraCB : register(b0)
{
    row_major float4x4 ViewProj;
    float3 CamRight;
    float  AspectRatio;
    float3 CamUp;
    float  RotationRadians;
    float AtlasColumns;
    float AtlasRows;
    float AtlasFrameCount;
    float AtlasSpeed;
    float TextureRotationRadians;
    float NearZ;
    float FarZ;
    float SoftDistance;
    float ShaderMode; // 0 = textured billboard, 1 = ember glow
    float RandomRotation; // 0 = fixed angle, 1 = add per-particle random
    float TracerStretch; // velocity-aligned stretch factor
    float _pad2;
    float3 LightDirection;
    float LightingInfluence;
    float3 LightColor;
    float AmbientIntensity;
    float PreExposure;  // lit colour -> pre-exposed HDR
    float SelfLitScale; // unlit (self-lit) colour -> pre-exposed HDR (ToneMap::SelfLitScale)
    float2 _pad3;
};

struct VSInput
{
    float2 cornerPos : POSITION;
    float2 uv        : TEXCOORD0;
    uint   instanceID : SV_InstanceID;
};

struct PSInput
{
    float4 pos       : SV_POSITION;
    float2 uv        : TEXCOORD0;
    float2 uvNext    : TEXCOORD1;
    float  blend     : TEXCOORD2;
    float  linearZ   : TEXCOORD3;
    float4 color     : COLOR0;
    float  age       : TEXCOORD4;
    float  seed      : TEXCOORD5;
    float3 normal    : TEXCOORD6;
    float2 localUV   : TEXCOORD7;
    float  radius    : TEXCOORD8;
};

static const float INV_PI = 0.318309886f;

float hash21(float2 p)
{
    p = frac(p * float2(123.34f, 456.21f));
    p += dot(p, p + 45.32f);
    return frac(p.x * p.y);
}

float valueNoise(float2 p)
{
    float2 i = floor(p);
    float2 f = frac(p);
    f = f * f * (3.0f - 2.0f * f);
    float a = hash21(i);
    float b = hash21(i + float2(1.0f, 0.0f));
    float c = hash21(i + float2(0.0f, 1.0f));
    float d = hash21(i + float2(1.0f, 1.0f));
    return lerp(lerp(a, b, f.x), lerp(c, d, f.x), f.y);
}

float fbm4(float2 p)
{
    float v = 0.0f;
    float a = 0.5f;
    float2x2 rot = float2x2(0.8f, -0.6f, 0.6f, 0.8f);
    [unroll]
    for (int i = 0; i < 4; ++i)
    {
        v += a * valueNoise(p);
        p = mul(p, rot) * 2.05f + float2(13.7f, 7.3f);
        a *= 0.5f;
    }
    return v;
}

PSInput VS_Main(VSInput input)
{
    PSInput o;

    InstanceData inst = g_instances[input.instanceID];
    float3 center = inst.posAndSize.xyz;
    float  size   = inst.posAndSize.w;

    // Billboard rotation: user angle + optional per-particle random variation
    float angle = RotationRadians + (inst.seed * 6.28318f * RandomRotation);
    if (ShaderMode > 1.5f)
        angle += inst.normalizedAge * ((inst.seed - 0.5f) * 2.2f);
    float cosA = cos(angle);
    float sinA = sin(angle);
    // Apply aspect ratio before rotation (stretch X)
    float2 corner = float2(input.cornerPos.x * AspectRatio, input.cornerPos.y);
    float2 rotated = float2(
        corner.x * cosA - corner.y * sinA,
        corner.x * sinA + corner.y * cosA
    );

    // Tracer mode: align billboard in camera-plane with particle velocity and stretch by speed.
    if (TracerStretch > 0.0f)
    {
        float vx = dot(inst.velocity, CamRight);
        float vy = dot(inst.velocity, CamUp);
        float2 v2 = float2(vx, vy);
        float speed2 = dot(v2, v2);
        if (speed2 > 1e-6f)
        {
            float2 dir = normalize(v2);
            float2 perp = float2(-dir.y, dir.x);
            float speed = sqrt(speed2);
            float stretch = 1.0f + speed * TracerStretch;
            float2 baseCorner = float2(input.cornerPos.x * AspectRatio * stretch, input.cornerPos.y);
            rotated = dir * baseCorner.x + perp * baseCorner.y;
        }
    }

    float3 worldPos = center
                    + CamRight * (rotated.x * size)
                    + CamUp    * (rotated.y * size);

    o.pos     = mul(float4(worldPos, 1.0f), ViewProj);
    o.linearZ = o.pos.w;
    o.color   = inst.color;
    o.age     = inst.normalizedAge;
    o.seed    = inst.seed;
    float2 local = input.uv * 2.0f - 1.0f;
    float localZ = sqrt(saturate(1.0f - dot(local, local)));
    float3 camForward = normalize(cross(CamRight, CamUp));
    o.normal = normalize(CamRight * local.x - CamUp * local.y - camForward * localZ);

    // Atlas UV calculation
    float cols = max(AtlasColumns, 1.0f);
    float rows = max(AtlasRows, 1.0f);
    float frameCount = AtlasFrameCount;
    if (frameCount < 1.0f) frameCount = cols * rows;
    float speed = AtlasSpeed;

    float frameFloat = inst.normalizedAge * speed * (frameCount - 1.0f);
    frameFloat = clamp(frameFloat, 0.0f, frameCount - 1.0f);
    float frame0 = floor(frameFloat);
    float frame1 = min(frame0 + 1.0f, frameCount - 1.0f);
    o.blend = frameFloat - frame0;

    float invCols = 1.0f / cols;
    float invRows = 1.0f / rows;

    float texCos = cos(TextureRotationRadians);
    float texSin = sin(TextureRotationRadians);
    float2 uvLocal = input.uv - 0.5;
    float2 uvRot = float2(
        uvLocal.x * texCos - uvLocal.y * texSin,
        uvLocal.x * texSin + uvLocal.y * texCos
    ) + 0.5;

    float col0 = fmod(frame0, cols);
    float row0 = floor(frame0 / cols);
    o.uv = float2((col0 + uvRot.x) * invCols,
                  (row0 + uvRot.y) * invRows);

    float col1 = fmod(frame1, cols);
    float row1 = floor(frame1 / cols);
    o.uvNext = float2((col1 + uvRot.x) * invCols,
                      (row1 + uvRot.y) * invRows);
    o.localUV = input.uv;
    o.radius  = size * 0.5f;

    return o;
}

float4 PS_Main(PSInput input) : SV_TARGET
{
    float4 result;
    float smokeWisp = 0.5f;

    if (ShaderMode > 1.5f)
    {
        // --- Mode 2: Volumetric wispy smoke ---
        float4 tex = g_particleTex.Sample(g_sampler, input.uv);
        float2 centered = (input.localUV - 0.5f) * 2.0f;
        float r2 = dot(centered, centered);
        float edgeMask = saturate(1.0f - r2);

        float2 noiseUV = (input.localUV - 0.5f) * 3.8f +
                         float2(input.seed * 19.3f, input.seed * 37.1f - input.age * 0.75f);
        smokeWisp = fbm4(noiseUV);

        // Erode puffs into lacy filaments as they expand and disperse.
        float erodeLo = input.age * 0.45f;
        float erode = smoothstep(erodeLo, erodeLo + 0.48f, smokeWisp);
        float shape = saturate(tex.a * 1.45f) * edgeMask;
        float density = shape * lerp(0.50f, 1.65f, smokeWisp) * lerp(0.28f, 1.0f, erode);

        // Smooth fade-in at spawn (fade-out already comes from input.color.a lerp to 0).
        float fadeIn  = smoothstep(0.0f, 0.06f, input.age);
        // Near-camera fade, relative to the puff's own radius: a camera inside or beside a
        // big puff would otherwise see a solid white sheet and the car veiled behind it.
        float camFade = smoothstep(max(1.0f, input.radius * 0.8f), max(2.8f, input.radius * 2.2f), input.linearZ);

        float alpha = saturate(density * input.color.a * 1.1f * fadeIn * camFade);
        // Subtle vertical + wispy self-shadow variation inside the cloud volume.
        float heightGrad = saturate(1.0f - input.localUV.y * 0.35f);
        float3 baseCol = tex.rgb * input.color.rgb * 0.82f * lerp(0.70f, 1.15f, smokeWisp * 0.70f + heightGrad * 0.30f);
        result = float4(baseCol, alpha);
    }
    else if (ShaderMode > 0.5f)
    {
        // --- Mode 1: Ember/spark glow ---
        float2 centered = input.uv - 0.5;
        float dist = length(centered) * 2.0;

        float glow = saturate(1.0 - dist);
        glow = glow * glow;

        float flicker = 0.85 + 0.15 * sin(input.seed * 43.7 + input.age * 6.28);

        float3 col = input.color.rgb * glow * flicker;
        float alpha = glow * input.color.a;

        result = float4(col, alpha);
    }
    else
    {
        // --- Mode 0: Textured billboard (flipbook supported) ---
        float4 tex0 = g_particleTex.Sample(g_sampler, input.uv);
        float4 tex1 = g_particleTex.Sample(g_sampler, input.uvNext);
        float4 tex  = lerp(tex0, tex1, input.blend);
        result = tex * input.color;
    }

    // Soft particles
    if (SoftDistance > 0.0f)
    {
        float2 screenUV = input.pos.xy;
        uint2 dims;
        g_depthTex.GetDimensions(dims.x, dims.y);
        screenUV /= float2(dims);

        float sceneDepthNDC = g_depthTex.Sample(g_sampler, screenUV).r;
        float sceneLinear = NearZ * FarZ / (FarZ - sceneDepthNDC * (FarZ - NearZ));
        float particleLinear = input.linearZ;

        float depthDiff = sceneLinear - particleLinear;
        float fade = saturate(depthDiff / SoftDistance);
        result.a *= fade;
    }

    float3 lighting = float3(1.0f, 1.0f, 1.0f);
    if (LightingInfluence > 0.0f)
    {
        if (ShaderMode > 1.5f)
        {
            float3 toLight = normalize(LightDirection);
            float sunWrap = dot(normalize(input.normal), toLight) * 0.5f + 0.5f;
            float shade = lerp(0.45f, 1.15f, sunWrap * 0.55f + smokeWisp * 0.45f);
            // Smoke scatters forward: brighter looking toward the sun (Henyey-Greenstein,
            // g = 0.35, relative to isotropic), dimmer with the sun behind the camera.
            static const float g = 0.35f;
            float cosTheta = dot(normalize(cross(CamRight, CamUp)), toLight);
            float phase = (1.0f - g * g) / pow(abs(1.0f + g * g - 2.0f * g * cosTheta), 1.5f);
            lighting = AmbientIntensity.xxx * float3(0.92f, 0.96f, 1.05f) +
                       (LightColor * INV_PI) * shade * lerp(1.0f, phase, 0.6f);
        }
        else
        {
            float ndotl = saturate(dot(normalize(input.normal), normalize(LightDirection)));
            lighting = AmbientIntensity.xxx + LightColor * ndotl;
        }
    }
    result.rgb *= lerp(SelfLitScale.xxx, lighting * PreExposure, saturate(LightingInfluence));

    return result;
}
