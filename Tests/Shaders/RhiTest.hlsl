// Shaders of Tests/RhiTests.cpp.
cbuffer DrawCB : register(b1) { float4 Color; };
Texture2D                  Image    : register(t0);
Texture2D                  Missing  : register(t5);
StructuredBuffer<float4>   Colors   : register(t3);
ByteAddressBuffer          RawInput : register(t4);
Texture2DArray             Layers   : register(t6);
TextureCube                Cube     : register(t7);
SamplerState               Point    : register(s2);
SamplerComparisonState     Shadow   : register(s3);
RWStructuredBuffer<uint>   Output   : register(u0);
RWByteAddressBuffer        Args     : register(u1);
RWTexture2D<float>         Sum      : register(u2);

[[vk::binding(0, 1)]] Texture2D g_textures[] : register(t0, space1);

struct VSOut { float4 position : SV_Position; float2 uv : TEXCOORD0; };

VSOut VS_Main(uint id : SV_VertexID)
{
    VSOut o;
    o.uv = float2((id << 1) & 2, id & 2);
    o.position = float4(o.uv * float2(2, -2) + float2(-1, 1), 0.25, 1);
    return o;
}

struct VSIn { float2 corner : POSITION; float4 tint : COLOR; };
struct VSTinted { float4 position : SV_Position; float4 tint : COLOR; };

VSTinted VS_Mesh(VSIn input)
{
    VSTinted o;
    o.position = float4(input.corner, 0.5, 1);
    o.tint = input.tint;
    return o;
}

float4 PS_Constant(VSOut i) : SV_Target { return Color; }
float4 PS_Tint(VSTinted i) : SV_Target { return i.tint; }
float4 PS_Image(VSOut i) : SV_Target { return Image.SampleLevel(Point, i.uv, 0); }
float4 PS_Bindless(VSOut i) : SV_Target { return g_textures[(uint)Color.x].Load(int3(0, 0, 0)); }
// Red: the bound buffer; green: a texture slot nobody bound, which reads as zero.
float4 PS_Null(VSOut i) : SV_Target { return float4(Colors[1].r, Missing.Load(int3(0, 0, 0)).r, 0, 1); }

float4 PS_ArrayAndCube(VSOut i) : SV_Target
{
    return float4(Layers.SampleLevel(Point, float3(i.uv, 3), 0).r, Cube.SampleLevel(Point, float3(0, 0, 1), 0).r, 0, 1);
}

float4 PS_Depth(VSOut i) : SV_Target
{
    return float4(Image.SampleLevel(Point, i.uv, 0).r, Image.SampleCmpLevelZero(Shadow, float2(0.5, 0.5), 0.5),
                  Image.SampleCmpLevelZero(Shadow, float2(3, 3), 0.5), 1);
}

struct Two { float4 a : SV_Target0; float4 b : SV_Target1; };
Two PS_Two(VSOut i)
{
    Two o;
    o.a = 1;
    o.b = 2;
    return o;
}

[numthreads(1, 1, 1)]
void CS_Sum(uint3 id : SV_DispatchThreadID)
{
    Sum[id.xy] = Image.Load(int3(id.xy, 0)).r + Missing.Load(int3(id.xy, 0)).r;
}

[numthreads(1, 1, 1)]
void CS_Main(uint3 id : SV_DispatchThreadID)
{
    Output[id.x] = RawInput.Load(id.x * 4) * 2 + (uint)Color.x;
    if (id.x == 0)
        Args.Store4(0, uint4(6, 1, 0, 0));
}
