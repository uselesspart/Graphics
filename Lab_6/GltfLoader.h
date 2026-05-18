#pragma once

#include <string>
#include <vector>
#include <DirectXMath.h>

struct GltfVertex
{
    DirectX::XMFLOAT3 position;
    DirectX::XMFLOAT3 normal;
    DirectX::XMFLOAT2 texCoord;
};

struct GltfTextureFile
{
    std::wstring uri;
};

struct GltfMaterial
{
    DirectX::XMFLOAT4 baseColorFactor = { 1.0f, 1.0f, 1.0f, 1.0f };
    float metallicFactor  = 1.0f;
    float roughnessFactor = 1.0f;
    DirectX::XMFLOAT3 emissiveFactor = { 0.0f, 0.0f, 0.0f };

    int baseColorTexture         = -1;
    int metallicRoughnessTexture = -1;
    int emissiveTexture          = -1;
};

struct GltfPrimitive
{
    std::vector<GltfVertex> vertices;
    std::vector<uint32_t>   indices;
    int materialIndex = -1;
};

struct GltfMesh
{
    std::vector<GltfPrimitive> primitives;
};

struct GltfNode
{
    int meshIndex = -1;
    DirectX::XMFLOAT4X4 localMatrix;
    DirectX::XMFLOAT4X4 worldMatrix;
    std::vector<int> children;
};

struct LoadedGltfScene
{
    std::vector<GltfMesh>        meshes;
    std::vector<GltfMaterial>    materials;
    std::vector<GltfTextureFile> textures;
    std::vector<GltfNode>        nodes;
    std::vector<int>             rootNodes;
};

bool LoadGltfScene(const std::wstring& filePath, LoadedGltfScene& outScene);
