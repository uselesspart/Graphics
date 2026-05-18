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
    float2 texCoord : TEXCOORD0;
};

struct VSOut
{
    float4 position : SV_Position;
    float4 worldPos : TEXCOORD0;
    float3 normal   : TEXCOORD1;
    float2 texCoord : TEXCOORD2;
};

VSOut main(VSIn input)
{
    VSOut output;
    float4 wPos = mul(float4(input.position, 1.0f), world);
    output.position = mul(wPos, viewProj);
    output.worldPos = wPos;
    output.normal   = mul(input.normal, (float3x3)world);
    output.texCoord = input.texCoord;
    return output;
}
