// Вершинный шейдер сцены: трансформация позиции и передача нормали для освещения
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
    float4 worldPos : TEXCOORD0;
    float3 normal   : TEXCOORD1;
    float4 color    : COLOR;
};

VSOut main(VSIn input)
{
    VSOut output;
    float4 wPos = mul(float4(input.position, 1.0f), world);
    output.position = mul(wPos, viewProj);
    output.worldPos = wPos;
    output.normal   = mul(input.normal, (float3x3)world);
    output.color    = input.color;
    return output;
}
