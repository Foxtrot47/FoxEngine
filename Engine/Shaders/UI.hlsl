// Game UI (UiRenderer): every primitive is one instanced quad. The pixel shader
// evaluates its shape as a signed distance field, so rounded boxes, borders,
// shadows, gauges and lines are antialiased at any size and share draw calls
// with text. Output is premultiplied alpha in display space.
cbuffer UiCB : register(b0)
{
    float2 InvHalfSize; // 2 / target size
    float2 InvAtlas;    // 1 / glyph atlas size
};

Texture2D<float>  g_atlas   : register(t0);
Texture2D<float4> g_image   : register(t1);
SamplerState      g_sampler : register(s0);

#define SHAPE_RECT     0
#define SHAPE_GLYPH    1
#define SHAPE_IMAGE    2
#define SHAPE_LINE     3
#define SHAPE_ARC      4
#define SHAPE_TRIANGLE 5

struct VSIn
{
    float4 rect    : RECT;
    float4 clip    : CLIP;
    float4 shape   : SHAPE;
    float4 uv      : UV;
    uint   fill    : COLORS0;
    uint   fillEnd : COLORS1;
    uint   border  : COLORS2;
    uint   kind    : COLORS3;
    float4 params  : PARAMS;
    uint   vertex  : SV_VertexID;
};

struct VSOut
{
    float4 clipPos : SV_POSITION;
    float2 pixel   : TEXCOORD0;
    nointerpolation float4 rect   : TEXCOORD1;
    nointerpolation float4 clip   : TEXCOORD2;
    nointerpolation float4 shape  : TEXCOORD3;
    nointerpolation float4 uv     : TEXCOORD4;
    nointerpolation uint4  colors : TEXCOORD5; // fill, gradient end, border, kind
    nointerpolation float4 params : TEXCOORD6;
};

VSOut VS_Main(VSIn v)
{
    VSOut o;
    const float2 corner = float2(v.vertex & 1, v.vertex >> 1);
    float2 grow = 1.0f; // room for the antialiased edge
    if (v.kind == SHAPE_GLYPH)
        grow = 0.0f;
    else if (v.kind == SHAPE_RECT)
        grow += float2(v.params.y + abs(v.params.z) * v.rect.w * 0.5f, v.params.y);
    o.pixel   = v.rect.xy - grow + corner * (v.rect.zw + 2.0f * grow);
    o.clipPos = float4(o.pixel.x * InvHalfSize.x - 1.0f, 1.0f - o.pixel.y * InvHalfSize.y, 0.0f, 1.0f);
    o.rect   = v.rect;
    o.clip   = v.clip;
    o.shape  = v.shape;
    o.uv     = v.uv;
    o.colors = uint4(v.fill, v.fillEnd, v.border, v.kind);
    o.params = v.params;
    return o;
}

float4 Unpack(uint c)
{
    return float4(c & 255, (c >> 8) & 255, (c >> 16) & 255, c >> 24) / 255.0f;
}

float4 Premultiply(float4 c) { return float4(c.rgb * c.a, c.a); }

// radii: top-left, top-right, bottom-right, bottom-left.
float RoundedBox(float2 p, float2 halfSize, float4 radii)
{
    const float r = p.x > 0.0f ? (p.y > 0.0f ? radii.z : radii.y) : (p.y > 0.0f ? radii.w : radii.x);
    const float2 q = abs(p) - halfSize + r;
    return min(max(q.x, q.y), 0.0f) + length(max(q, 0.0f)) - r;
}

float Coverage(float distance) { return saturate(0.5f - distance); }

float4 ShadeRect(VSOut i)
{
    const float2 halfSize = i.rect.zw * 0.5f;
    float2 p = i.pixel - i.rect.xy - halfSize;
    const float skew = i.params.z;
    p.x += skew * p.y;
    const float distance = RoundedBox(p, halfSize, i.shape) / sqrt(1.0f + skew * skew);

    float s, c;
    sincos(i.params.w, s, c);
    const float extent = abs(c) * halfSize.x + abs(s) * halfSize.y;
    const float t = saturate(dot(p, float2(c, s)) / max(extent, 1e-3f) * 0.5f + 0.5f);
    // Premultiplied first: a "transparent" end has no colour of its own to bleed in.
    const float4 fill = lerp(Premultiply(Unpack(i.colors.x)), Premultiply(Unpack(i.colors.y)), t);

    const float softness = i.params.y;
    if (softness > 0.0f)
        return fill * smoothstep(1.0f, 0.0f, (distance + softness) / (2.0f * softness));

    float4 color = fill;
    if (i.params.x > 0.0f)
    {
        // Over the fill, then both cut by the outer edge once.
        const float4 border = Premultiply(Unpack(i.colors.z)) * (1.0f - Coverage(distance + i.params.x));
        color = border + fill * (1.0f - border.a);
    }
    return color * Coverage(distance);
}

float SegmentDistance(float2 p, float2 a, float2 b)
{
    const float2 ab = b - a;
    const float t = saturate(dot(p - a, ab) / max(dot(ab, ab), 1e-6f));
    return length(p - a - ab * t);
}

float ArcCoverage(float2 p, float4 shape)
{
    const float r = length(p);
    const float ring = max(r - shape.z, shape.z - shape.w - r);
    float coverage = Coverage(ring);
    const float span = shape.y - shape.x;
    if (span < 6.2831f)
    {
        // Angle clockwise from 12 o'clock, relative to the arc's middle.
        const float mid = shape.x + span * 0.5f;
        float a = atan2(p.x, -p.y) - mid;
        a -= 6.2831853f * round(a / 6.2831853f);
        coverage *= saturate(0.5f - (abs(a) - span * 0.5f) * r);
    }
    return coverage;
}

float TriangleCoverage(float2 p, float2 a, float2 b, float2 c)
{
    const float2 ab = b - a, bc = c - b, ca = a - c;
    const float winding = sign(ab.x * bc.y - ab.y * bc.x);
    const float3 d = winding * float3(
        ((p.x - a.x) * ab.y - (p.y - a.y) * ab.x) / max(length(ab), 1e-4f),
        ((p.x - b.x) * bc.y - (p.y - b.y) * bc.x) / max(length(bc), 1e-4f),
        ((p.x - c.x) * ca.y - (p.y - c.y) * ca.x) / max(length(ca), 1e-4f));
    return Coverage(max(d.x, max(d.y, d.z)));
}

float4 PS_Main(VSOut i) : SV_TARGET
{
    const float2 pixel = i.pixel;
    clip(float4(pixel - i.clip.xy, i.clip.zw - pixel));

    const uint kind = i.colors.w;
    const float2 local = (pixel - i.rect.xy) / max(i.rect.zw, 1e-3f);
    if (kind == SHAPE_RECT)
        return ShadeRect(i);
    const float4 color = Premultiply(Unpack(i.colors.x));
    if (kind == SHAPE_GLYPH)
        return color * g_atlas.SampleLevel(g_sampler, (i.uv.xy + local * i.uv.zw) * InvAtlas, 0);
    if (kind == SHAPE_IMAGE)
    {
        const float4 texel = g_image.SampleLevel(g_sampler, i.uv.xy + saturate(local) * i.uv.zw,
                                                 0) * Unpack(i.colors.x);
        const float2 halfSize = i.rect.zw * 0.5f;
        return Premultiply(texel) * Coverage(RoundedBox(pixel - i.rect.xy - halfSize, halfSize, i.shape));
    }
    if (kind == SHAPE_LINE)
        return color * Coverage(SegmentDistance(pixel, i.shape.xy, i.shape.zw) - i.params.x * 0.5f);
    if (kind == SHAPE_ARC)
        return color * ArcCoverage(pixel - i.rect.xy - i.rect.zw * 0.5f, i.shape);
    return color * TriangleCoverage(pixel, i.shape.xy, i.shape.zw, i.uv.xy);
}
