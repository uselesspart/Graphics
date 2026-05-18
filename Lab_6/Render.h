#pragma once

#include <d3d11_1.h>
#include <d3d11.h>
#include <DirectXMath.h>
#include <wrl/client.h>
#include <vector>
#include <chrono>
#include <string>

#include "GltfLoader.h"

// ImGui
#include "imgui/imgui.h"
#include "imgui/imgui_impl_win32.h"
#include "imgui/imgui_impl_dx11.h"

using namespace DirectX;
using Microsoft::WRL::ComPtr;

class Render
{
public:
    Render();
    ~Render();

    HRESULT Initialize(HWND hWnd);
    void Shutdown();
    void RenderFrame();
    void OnWindowResize(HWND hWnd);

    // Камера
    void MoveCamera(float dx, float dy, float dz);
    void RotateCamera(float deltaYaw, float deltaPitch);
    void OrbitAroundTarget(float dx, float dy);
    void ZoomCamera(float delta);

    // Переключение яркости отдельного источника: 1 → 10 → 100 → 1
    void CycleLightBrightness(int lightIndex);

    // Режим отображения: 0 = PBR, 1 = NDF (D), 2 = Geometry (G), 3 = Fresnel (F)
    void SetDisplayMode(int mode);

private:
    HRESULT InitDeviceAndSwapChain(HWND hWnd);
    HRESULT CreateBackBufferRTV();
    HRESULT CreateDepthBuffer(UINT width, UINT height);
    HRESULT CreateHDRResources(UINT width, UINT height);
    HRESULT CreateLuminanceChain(UINT width, UINT height);
    HRESULT CreateBloomResources(UINT width, UINT height);
    void    ApplyBloom();
    HRESULT CreateEnvironmentCubemap();
    HRESULT CreateIrradianceMap();
    HRESULT CreatePrefilteredEnvMap();
    HRESULT CreateBRDFIntegrationLUT();
    bool    LoadHDRIEquirect(const char* path, ComPtr<ID3D11ShaderResourceView>& outSRV);
    HRESULT BakeEquirectToCubemap(ID3D11ShaderResourceView* equirectSRV);
    HRESULT FillCubemapProcedural();
    HRESULT CreateRasterizerStates();
    HRESULT InitQuadResources();
    HRESULT InitPostProcessShaders();
    HRESULT InitGeometryBuffers();
    HRESULT CompileAndCreateShaders();
    void UpdateMatrices();
    void DrawSky();
    void DrawGltfModel();
    void DrawGltfNode(int nodeIndex, const DirectX::XMMATRIX& rootTransform);
    void ComputeAverageLuminance();
    void ApplyToneMapping();
    void LabelD3DResources();

    HRESULT LoadGltfModel(const std::wstring& gltfPath);
    HRESULT BuildGltfGpuResources();
    HRESULT CreateTextureFromImageFile(const std::wstring& path, bool sRGB,
                                       ComPtr<ID3D11ShaderResourceView>& outSRV);

    // Устройство D3D11
    ComPtr<ID3D11Device>              m_d3dDevice;
    ComPtr<ID3D11DeviceContext>       m_deviceCtx;
    ComPtr<IDXGISwapChain>            m_pSwapChain;

    // Back buffer и глубина
    ComPtr<ID3D11RenderTargetView>    m_backBufferRTV;
    ComPtr<ID3D11Texture2D>           m_depthTex;
    ComPtr<ID3D11DepthStencilView>    m_depthDSV;

    // Отладка
    ComPtr<ID3DUserDefinedAnnotation> m_debugAnnotation;

    // Геометрия sky-сферы
    ComPtr<ID3D11Buffer> m_sphereVB;
    ComPtr<ID3D11Buffer> m_sphereIB;
    UINT m_sphereIndexCount;
    ComPtr<ID3D11InputLayout>  m_skyInputLayout;

    // GLTF
    ComPtr<ID3D11VertexShader> m_gltfVS;
    ComPtr<ID3D11PixelShader>  m_gltfPS;
    ComPtr<ID3D11InputLayout>  m_gltfLayout;
    ComPtr<ID3D11Buffer>       m_cbGltfMaterial;

    struct GltfGpuPrimitive
    {
        ComPtr<ID3D11Buffer> vertexBuffer;
        ComPtr<ID3D11Buffer> indexBuffer;
        UINT indexCount = 0;
        int  materialIndex = -1;
    };
    struct GltfGpuMesh
    {
        std::vector<GltfGpuPrimitive> primitives;
    };

    LoadedGltfScene                                m_gltfScene;
    std::vector<GltfGpuMesh>                       m_gltfMeshes;
    std::vector<ComPtr<ID3D11ShaderResourceView>>  m_gltfTextures;
    bool                                           m_gltfLoaded = false;

    float m_gltfScale     = 1.0f;
    XMFLOAT3 m_gltfOffset = XMFLOAT3(0.0f, 0.0f, 0.0f);
    float m_gltfRotationY = 0.0f;
    bool  m_showGltf      = true;

    // Шейдеры environment-сферы
    ComPtr<ID3D11VertexShader> m_skyVS;
    ComPtr<ID3D11PixelShader>  m_skyPS;

    // Шейдеры пост-обработки
    ComPtr<ID3D11VertexShader> m_postProcessVS;
    ComPtr<ID3D11PixelShader>  m_lumCalcPS;
    ComPtr<ID3D11PixelShader>  m_lumDownPS;
    ComPtr<ID3D11PixelShader>  m_tonemapPS;

    // Константные буферы
    ComPtr<ID3D11Buffer> m_cbWorld;
    ComPtr<ID3D11Buffer> m_cbViewProj;
    ComPtr<ID3D11Buffer> m_cbLights;
    ComPtr<ID3D11Buffer> m_cbTonemap;

    struct CBTonemap
    {
        float exposure;
        int   displayMode;
        float bloomIntensity;
        float bloomEnabled;
    };

    // HDR render target
    ComPtr<ID3D11Texture2D>          m_hdrTex;
    ComPtr<ID3D11RenderTargetView>   m_hdrRTV;
    ComPtr<ID3D11ShaderResourceView> m_hdrSRV;

    // Bloom (half-res ping-pong)
    ComPtr<ID3D11Texture2D>          m_bloomTexA;
    ComPtr<ID3D11RenderTargetView>   m_bloomRTVA;
    ComPtr<ID3D11ShaderResourceView> m_bloomSRVA;
    ComPtr<ID3D11Texture2D>          m_bloomTexB;
    ComPtr<ID3D11RenderTargetView>   m_bloomRTVB;
    ComPtr<ID3D11ShaderResourceView> m_bloomSRVB;
    ComPtr<ID3D11PixelShader>        m_bloomExtractPS;
    ComPtr<ID3D11PixelShader>        m_bloomBlurPS;
    ComPtr<ID3D11Buffer>             m_cbBloom;
    UINT                             m_bloomWidth  = 0;
    UINT                             m_bloomHeight = 0;
    bool                             m_bloomEnabled    = true;
    float                            m_bloomThreshold  = 1.0f;
    float                            m_bloomIntensity  = 0.6f;
    float                            m_bloomBlurScale  = 1.0f;

    // Цепочка уменьшения текстур для средней яркости
    struct LuminanceLevel
    {
        ComPtr<ID3D11Texture2D>          texture;
        ComPtr<ID3D11RenderTargetView>   rtv;
        ComPtr<ID3D11ShaderResourceView> srv;
        UINT width  = 0;
        UINT height = 0;
    };
    std::vector<LuminanceLevel> m_lumChain;
    ComPtr<ID3D11Texture2D> m_lumStaging;

    // Environment cubemap (HDR)
    ComPtr<ID3D11Texture2D>          m_envCubeTex;
    ComPtr<ID3D11ShaderResourceView> m_envCubeSRV;

    // Irradiance cubemap (свёртка environment по полусфере)
    ComPtr<ID3D11Texture2D>          m_irradianceTex;
    ComPtr<ID3D11ShaderResourceView> m_irradianceSRV;

    // Prefiltered environment cubemap (mip-цепочка по roughness) — specular IBL
    ComPtr<ID3D11Texture2D>          m_prefilteredEnvTex;
    ComPtr<ID3D11ShaderResourceView> m_prefilteredEnvSRV;

    // BRDF integration LUT (NdotV × roughness → scale, bias) — split-sum specular IBL
    ComPtr<ID3D11Texture2D>          m_brdfLUTTex;
    ComPtr<ID3D11ShaderResourceView> m_brdfLUTSRV;

    // Шейдеры baking-проходов (equirect→cube и cube→irradiance)
    ComPtr<ID3D11PixelShader>        m_equirectToCubePS;
    ComPtr<ID3D11PixelShader>        m_irradiancePS;
    ComPtr<ID3D11PixelShader>        m_prefilterEnvPS;
    ComPtr<ID3D11PixelShader>        m_brdfIntegrationPS;
    ComPtr<ID3D11Buffer>             m_cbFace;
    ComPtr<ID3D11Buffer>             m_cbPrefilter;

    static const UINT ENV_CUBE_SIZE         = 512;
    static const UINT IRRADIANCE_CUBE_SIZE  = 32;
    static const UINT PREFILTER_CUBE_SIZE   = 128;
    static const UINT PREFILTER_MIP_LEVELS  = 5;
    static const UINT BRDF_LUT_SIZE         = 256;

    // Полноэкранный прямоугольник для пост-обработки
    struct QuadVertex
    {
        float x, y, z;
        float u, v;
    };
    ComPtr<ID3D11Buffer>       m_quadVB;
    ComPtr<ID3D11Buffer>       m_quadIB;
    ComPtr<ID3D11VertexShader> m_quadVS;
    ComPtr<ID3D11InputLayout>  m_quadLayout;

    // Сэмплер
    ComPtr<ID3D11SamplerState> m_linearSampler;

    // Растеризаторы
    ComPtr<ID3D11RasterizerState> m_rsDefault;
    ComPtr<ID3D11RasterizerState> m_rsFrontCull; // для sky sphere
    ComPtr<ID3D11RasterizerState> m_rsNoCull;    // для полноэкранных пост-обработок

    // Камера (first-person)
    XMFLOAT3 m_camPosition;
    float    m_camYaw;
    float    m_camPitch;

    // Источники света
    struct PointLight
    {
        XMFLOAT4 position;
        XMFLOAT4 color;
    };
    std::vector<PointLight> m_lights;

    int      m_displayMode;
    bool     m_iblEnabled;

    // Eye Adaptation (на CPU)
    float m_adaptedLuminance;
    float m_currentExposure;
    float m_adaptationSpeed;
    std::chrono::steady_clock::time_point m_prevFrameTime;

    HWND m_hWnd;
    bool m_imguiReady = false;
};
