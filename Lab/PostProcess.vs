// Вершинный шейдер для полноэкранного прямоугольника (пост-обработка)
struct VSIn
{
    float3 position : POSITION;
    float2 texCoord : TEXCOORD;
};

struct VSOut
{
    float4 position : SV_Position;
    float2 texCoord : TEXCOORD;
};

VSOut main(VSIn input)
{
    VSOut output;
    output.position = float4(input.position, 1.0f);
    output.texCoord = input.texCoord;
    return output;
}
