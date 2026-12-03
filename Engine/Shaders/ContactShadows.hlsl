// ContactShadows.hlsl — near-field screen-space contact shadows along the sun direction.
// Outputs a multiplicative visibility factor (composited with DestColor * SrcColor) to
// ground fine contact details (tires, curbs, bolts, foliage) below CSM texel resolution.

Texture2D    g_depth  : register(t0);
Texture2D    g_normal : register(t1);
SamplerState g_point  : register(s0);

cbuffer ContactShadowCB : register(b0)
{
    row_major matrix Proj;
    row_major matrix InvProj;
    float3 LightDirView;   float RayLength;
    float2 ScreenSize;     float Thickness;     float Strength;
    float  FadeStart;      float FadeEnd;       float StepCount; float FrameIndex;
};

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

float InterleavedGradientNoise(float2 p)
{
    return frac(52.9829189f * frac(dot(p, float2(0.06711056f, 0.00583715f))));
}

float3 ViewPosFromDepth(float2 uv, float depth)
{
    float4 ndc = float4(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f, depth, 1.0f);
    float4 vp  = mul(ndc, InvProj);
    return vp.xyz / vp.w;
}

float4 PS_Main(VSOutput input) : SV_TARGET
{
    float rawDepth = g_depth.SampleLevel(g_point, input.uv, 0).r;
    if (rawDepth >= 0.99999f)
        return float4(1.0f, 1.0f, 1.0f, 1.0f);

    float3 viewPos = ViewPosFromDepth(input.uv, rawDepth);
    float  viewZ   = viewPos.z;
    if (viewZ >= FadeEnd)
        return float4(1.0f, 1.0f, 1.0f, 1.0f);

    // Mirror/unlit/wireframe pixels write encoded (0,0,0) normals; pixels without direct sun
    // (in CSM shadow, sky, emissive-only, point/spot-only) have sunFrac == 0.
    float4 encData = g_normal.SampleLevel(g_point, input.uv, 0);
    float  sunFrac = saturate(encData.w);
    if (sunFrac <= 0.001f || dot(encData.xyz, encData.xyz) < 0.01f)
        return float4(1.0f, 1.0f, 1.0f, 1.0f);

    float3 viewN = encData.xyz * 2.0f - 1.0f;
    float  nLen2 = dot(viewN, viewN);
    if (nLen2 < 0.01f)
        return float4(1.0f, 1.0f, 1.0f, 1.0f);
    viewN *= rsqrt(nLen2);

    float NdotL = dot(viewN, LightDirView);
    if (NdotL <= 0.02f)
        return float4(1.0f, 1.0f, 1.0f, 1.0f);

    // Scale ray length gently with distance so screen-space coverage stays well-sampled.
    float rayLen = RayLength * (1.0f + viewZ * 0.015f);
    int   steps  = max((int)StepCount, 4);
    float jitter = InterleavedGradientNoise(input.pos.xy + FrameIndex * 5.588238f);

    // Push origin slightly along surface normal to avoid self-intersection on flat slopes.
    float3 startPos = viewPos + viewN * (0.008f + viewZ * 0.0012f);
    float3 rayStep  = LightDirView * (rayLen / (float)steps);
    float3 curPos   = startPos + rayStep * (0.5f + jitter);

    float thickness = Thickness * (1.0f + viewZ * 0.02f);
    float occluded  = 0.0f;

    [loop]
    for (int i = 0; i < steps; ++i)
    {
        float4 clipPos = mul(float4(curPos, 1.0f), Proj);
        if (clipPos.w <= 1e-4f)
            break;
        float3 ndc = clipPos.xyz / clipPos.w;
        float2 uv  = float2(ndc.x * 0.5f + 0.5f, -ndc.y * 0.5f + 0.5f);
        if (saturate(uv.x) != uv.x || saturate(uv.y) != uv.y)
            break;

        float sampleDepth = g_depth.SampleLevel(g_point, uv, 0).r;
        if (sampleDepth < 0.99999f)
        {
            float sampleZ = ViewPosFromDepth(uv, sampleDepth).z;
            float deltaZ  = curPos.z - sampleZ;
            // Occluder lies in front of the ray sample within thickness bounds.
            if (deltaZ > 0.004f && deltaZ < thickness)
            {
                // Soften hits near the edges of the screen and the end of the march.
                float2 edge = smoothstep(0.0f, 0.05f, uv) * (1.0f - smoothstep(0.95f, 1.0f, uv));
                float  stepFade = 1.0f - ((float)i / (float)steps);
                occluded = max(occluded, edge.x * edge.y * smoothstep(0.0f, 0.25f, stepFade));
                if (occluded >= 0.99f)
                    break;
            }
        }
        curPos += rayStep;
    }

    float distFade  = 1.0f - smoothstep(FadeStart, FadeEnd, viewZ);
    float angleFade = smoothstep(0.02f, 0.18f, NdotL);
    float factor    = 1.0f - occluded * Strength * distFade * angleFade * sunFrac;
    return float4(factor, factor, factor, 1.0f);
}
