// Вершинный шейдер для environment-сферы (cubemap skybox)
cbuffer WorldMatrix : register(b0)
{
    matrix world;
};

cbuffer ViewProjMatrix : register(b1)
{
    matrix viewProj;
};

struct VSIn
{
    float3 position : POSITION;
    float3 normal   : NORMAL;
    float4 color    : COLOR;
};

struct VSOut
{
    float4 position : SV_Position;
    float3 texDir   : TEXCOORD0;
};

VSOut main(VSIn input)
{
    VSOut output;
    float4 wp = mul(float4(input.position, 1.0f), world);
    output.position = mul(wp, viewProj);
    // Object-space позиция уже является направлением для cubemap (сфера центрирована в 0)
    output.texDir = input.position;
    return output;
}
