#include "GltfLoader.h"

#include <filesystem>
#include <windows.h>

#define TINYGLTF_NO_STB_IMAGE_WRITE
#define TINYGLTF_IMPLEMENTATION
#define STB_IMAGE_IMPLEMENTATION
#include "src/tiny_gltf.h"

using namespace DirectX;
namespace fs = std::filesystem;

static bool ReadFloat3(const tinygltf::Model& model,
                       const tinygltf::Primitive& prim,
                       const char* attrName,
                       std::vector<XMFLOAT3>& outData)
{
    auto it = prim.attributes.find(attrName);
    if (it == prim.attributes.end())
        return false;

    const tinygltf::Accessor& acc = model.accessors[it->second];
    if (acc.bufferView < 0 ||
        acc.componentType != TINYGLTF_COMPONENT_TYPE_FLOAT ||
        acc.type != TINYGLTF_TYPE_VEC3)
        return false;

    const tinygltf::BufferView& view = model.bufferViews[acc.bufferView];
    const tinygltf::Buffer& buffer   = model.buffers[view.buffer];
    const size_t stride = acc.ByteStride(view);
    const unsigned char* base = buffer.data.data() + view.byteOffset + acc.byteOffset;

    outData.resize(acc.count);
    for (size_t i = 0; i < acc.count; ++i)
    {
        const float* src = reinterpret_cast<const float*>(base + i * stride);
        outData[i] = XMFLOAT3(src[0], src[1], src[2]);
    }
    return true;
}

static bool ReadFloat2(const tinygltf::Model& model,
                       const tinygltf::Primitive& prim,
                       const char* attrName,
                       std::vector<XMFLOAT2>& outData)
{
    auto it = prim.attributes.find(attrName);
    if (it == prim.attributes.end())
        return false;

    const tinygltf::Accessor& acc = model.accessors[it->second];
    if (acc.bufferView < 0 ||
        acc.componentType != TINYGLTF_COMPONENT_TYPE_FLOAT ||
        acc.type != TINYGLTF_TYPE_VEC2)
        return false;

    const tinygltf::BufferView& view = model.bufferViews[acc.bufferView];
    const tinygltf::Buffer& buffer   = model.buffers[view.buffer];
    const size_t stride = acc.ByteStride(view);
    const unsigned char* base = buffer.data.data() + view.byteOffset + acc.byteOffset;

    outData.resize(acc.count);
    for (size_t i = 0; i < acc.count; ++i)
    {
        const float* src = reinterpret_cast<const float*>(base + i * stride);
        outData[i] = XMFLOAT2(src[0], src[1]);
    }
    return true;
}

static bool ReadIndices(const tinygltf::Model& model,
                        const tinygltf::Primitive& prim,
                        std::vector<uint32_t>& outIndices)
{
    if (prim.indices < 0)
        return false;

    const tinygltf::Accessor& acc    = model.accessors[prim.indices];
    const tinygltf::BufferView& view = model.bufferViews[acc.bufferView];
    const tinygltf::Buffer& buffer   = model.buffers[view.buffer];
    const unsigned char* base = buffer.data.data() + view.byteOffset + acc.byteOffset;

    outIndices.resize(acc.count);

    switch (acc.componentType)
    {
    case TINYGLTF_COMPONENT_TYPE_UNSIGNED_BYTE:
        for (size_t i = 0; i < acc.count; ++i)
            outIndices[i] = reinterpret_cast<const uint8_t*>(base)[i];
        return true;

    case TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT:
        for (size_t i = 0; i < acc.count; ++i)
            outIndices[i] = reinterpret_cast<const uint16_t*>(base)[i];
        return true;

    case TINYGLTF_COMPONENT_TYPE_UNSIGNED_INT:
        memcpy(outIndices.data(), base, acc.count * sizeof(uint32_t));
        return true;
    }

    return false;
}

static bool LoadPrimitive(const tinygltf::Model& model,
                          const tinygltf::Primitive& srcPrim,
                          GltfPrimitive& outPrim)
{
    std::vector<XMFLOAT3> positions;
    std::vector<XMFLOAT3> normals;
    std::vector<XMFLOAT2> uvs;

    if (!ReadFloat3(model, srcPrim, "POSITION", positions))
        return false;

    ReadFloat3(model, srcPrim, "NORMAL", normals);
    ReadFloat2(model, srcPrim, "TEXCOORD_0", uvs);
    ReadIndices(model, srcPrim, outPrim.indices);

    outPrim.vertices.resize(positions.size());
    for (size_t i = 0; i < positions.size(); ++i)
    {
        outPrim.vertices[i].position = positions[i];
        outPrim.vertices[i].normal   = (i < normals.size()) ? normals[i] : XMFLOAT3(0.0f, 1.0f, 0.0f);
        outPrim.vertices[i].texCoord = (i < uvs.size())     ? uvs[i]     : XMFLOAT2(0.0f, 0.0f);
    }

    outPrim.materialIndex = srcPrim.material;
    return true;
}

static void LoadMaterials(const tinygltf::Model& model, LoadedGltfScene& scene)
{
    scene.materials.reserve(model.materials.size());
    for (const tinygltf::Material& src : model.materials)
    {
        GltfMaterial dst;

        const auto& pbr = src.pbrMetallicRoughness;
        dst.baseColorFactor = XMFLOAT4(
            static_cast<float>(pbr.baseColorFactor[0]),
            static_cast<float>(pbr.baseColorFactor[1]),
            static_cast<float>(pbr.baseColorFactor[2]),
            static_cast<float>(pbr.baseColorFactor[3]));
        dst.metallicFactor  = static_cast<float>(pbr.metallicFactor);
        dst.roughnessFactor = static_cast<float>(pbr.roughnessFactor);
        dst.baseColorTexture         = pbr.baseColorTexture.index;
        dst.metallicRoughnessTexture = pbr.metallicRoughnessTexture.index;

        if (src.emissiveFactor.size() == 3)
        {
            dst.emissiveFactor = XMFLOAT3(
                static_cast<float>(src.emissiveFactor[0]),
                static_cast<float>(src.emissiveFactor[1]),
                static_cast<float>(src.emissiveFactor[2]));
        }
        dst.emissiveTexture = src.emissiveTexture.index;

        scene.materials.push_back(dst);
    }
}

static void LoadTextures(const tinygltf::Model& model,
                         const std::wstring& gltfPath,
                         LoadedGltfScene& scene)
{
    fs::path baseDir = fs::path(gltfPath).parent_path();

    scene.textures.reserve(model.textures.size());
    for (const tinygltf::Texture& tex : model.textures)
    {
        GltfTextureFile info;
        if (tex.source >= 0 && tex.source < static_cast<int>(model.images.size()))
        {
            const tinygltf::Image& img = model.images[tex.source];
            if (!img.uri.empty())
                info.uri = (baseDir / img.uri).wstring();
        }
        scene.textures.push_back(info);
    }
}

static XMFLOAT4X4 ComputeLocalMatrix(const tinygltf::Node& node)
{
    XMMATRIX M;

    if (node.matrix.size() == 16)
    {
        // glTF column-major данные, разложенные через row-major конструктор XMMATRIX,
        // сразу дают row-vector форму — то, что ожидает наш VS (`pos * world`).
        M = XMMATRIX(
            (float)node.matrix[0],  (float)node.matrix[1],  (float)node.matrix[2],  (float)node.matrix[3],
            (float)node.matrix[4],  (float)node.matrix[5],  (float)node.matrix[6],  (float)node.matrix[7],
            (float)node.matrix[8],  (float)node.matrix[9],  (float)node.matrix[10], (float)node.matrix[11],
            (float)node.matrix[12], (float)node.matrix[13], (float)node.matrix[14], (float)node.matrix[15]);
    }
    else
    {
        XMVECTOR T = XMVectorZero();
        XMVECTOR R = XMQuaternionIdentity();
        XMVECTOR S = XMVectorSet(1, 1, 1, 0);

        if (node.translation.size() == 3)
            T = XMVectorSet((float)node.translation[0], (float)node.translation[1], (float)node.translation[2], 1.0f);
        if (node.rotation.size() == 4)
            R = XMVectorSet((float)node.rotation[0], (float)node.rotation[1], (float)node.rotation[2], (float)node.rotation[3]);
        if (node.scale.size() == 3)
            S = XMVectorSet((float)node.scale[0], (float)node.scale[1], (float)node.scale[2], 0.0f);

        M = XMMatrixScalingFromVector(S) *
            XMMatrixRotationQuaternion(R) *
            XMMatrixTranslationFromVector(T);
    }

    XMFLOAT4X4 result;
    XMStoreFloat4x4(&result, M);
    return result;
}

static void LoadMeshesAndNodes(const tinygltf::Model& model, LoadedGltfScene& scene)
{
    scene.meshes.reserve(model.meshes.size());
    for (const tinygltf::Mesh& srcMesh : model.meshes)
    {
        GltfMesh dstMesh;
        for (const tinygltf::Primitive& srcPrim : srcMesh.primitives)
        {
            GltfPrimitive dstPrim;
            if (LoadPrimitive(model, srcPrim, dstPrim))
                dstMesh.primitives.push_back(std::move(dstPrim));
        }
        scene.meshes.push_back(std::move(dstMesh));
    }

    scene.nodes.reserve(model.nodes.size());
    for (const tinygltf::Node& srcNode : model.nodes)
    {
        GltfNode dst;
        dst.meshIndex   = srcNode.mesh;
        dst.localMatrix = ComputeLocalMatrix(srcNode);
        dst.worldMatrix = dst.localMatrix;
        dst.children.assign(srcNode.children.begin(), srcNode.children.end());
        scene.nodes.push_back(dst);
    }
}

static void PropagateWorldTransforms(LoadedGltfScene& scene, int nodeIndex, XMMATRIX parent)
{
    GltfNode& node = scene.nodes[nodeIndex];
    XMMATRIX local = XMLoadFloat4x4(&node.localMatrix);
    XMMATRIX world = local * parent;
    XMStoreFloat4x4(&node.worldMatrix, world);

    for (int child : node.children)
        PropagateWorldTransforms(scene, child, world);
}

bool LoadGltfScene(const std::wstring& filePath, LoadedGltfScene& outScene)
{
    outScene = {};

    fs::path path(filePath);
    if (!fs::exists(path) || !fs::is_regular_file(path))
    {
        OutputDebugString(L"[GLTF] Файл не найден или не является обычным файлом\n");
        return false;
    }

    tinygltf::TinyGLTF loader;
    tinygltf::Model    model;
    std::string err;
    std::string warn;
    std::string utf8Path = path.string();

    bool ok = (path.extension() == L".glb")
        ? loader.LoadBinaryFromFile(&model, &err, &warn, utf8Path)
        : loader.LoadASCIIFromFile(&model, &err, &warn, utf8Path);

    if (!warn.empty()) OutputDebugStringA(("[GLTF] WARN: " + warn + "\n").c_str());
    if (!err.empty())  OutputDebugStringA(("[GLTF] ERROR: " + err + "\n").c_str());
    if (!ok)           return false;

    LoadTextures(model, filePath, outScene);
    LoadMaterials(model, outScene);
    LoadMeshesAndNodes(model, outScene);

    if (model.defaultScene >= 0 && model.defaultScene < static_cast<int>(model.scenes.size()))
    {
        for (int rootIdx : model.scenes[model.defaultScene].nodes)
        {
            outScene.rootNodes.push_back(rootIdx);
            PropagateWorldTransforms(outScene, rootIdx, XMMatrixIdentity());
        }
    }
    else
    {
        for (int i = 0; i < static_cast<int>(outScene.nodes.size()); ++i)
        {
            outScene.rootNodes.push_back(i);
            PropagateWorldTransforms(outScene, i, XMMatrixIdentity());
        }
    }

    return true;
}
