#pragma once

#include <d3d11_1.h>
#include <d3d11.h>
#include <DirectXMath.h>
#include <wrl/client.h>
#include <vector>
#include <chrono>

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
    void ToggleAutoRotate();

    // Переключение яркости отдельного источника: 1 → 10 → 100 → 1
    void CycleLightBrightness(int lightIndex);

private:
    HRESULT InitDeviceAndSwapChain(HWND hWnd);
    HRESULT CreateBackBufferRTV();
    HRESULT CreateDepthBuffer(UINT width, UINT height);
    HRESULT CreateHDRResources(UINT width, UINT height);
    HRESULT CreateLuminanceChain(UINT width, UINT height);
    HRESULT InitQuadResources();
    HRESULT InitPostProcessShaders();
    HRESULT InitGeometryBuffers();
    HRESULT CompileAndCreateShaders();
    void UpdateMatrices();
    void DrawGeometry();
    void ComputeAverageLuminance();
    void ApplyToneMapping();
    void LabelD3DResources();

    bool m_autoRotate;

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

    // Геометрия сцены (куб)
    ComPtr<ID3D11Buffer> m_cubeVB;
    ComPtr<ID3D11Buffer> m_cubeIB;

    // Шейдеры сцены
    ComPtr<ID3D11VertexShader> m_sceneVS;
    ComPtr<ID3D11PixelShader>  m_scenePS;
    ComPtr<ID3D11InputLayout>  m_sceneLayout;

    // Константные буферы
    ComPtr<ID3D11Buffer> m_cbWorld;
    ComPtr<ID3D11Buffer> m_cbViewProj;
    ComPtr<ID3D11Buffer> m_cbLights;

    // Камера (first-person)
    XMFLOAT3 m_camPosition;
    float    m_camYaw;
    float    m_camPitch;
    float    m_cubeAngle;

    // Источники света
    struct PointLight
    {
        XMFLOAT4 position;   // позиция (xyz, w=1)
        XMFLOAT4 color;      // цвет (rgb) + яркость (a)
    };
    std::vector<PointLight> m_lights;

    // HDR render target
    ComPtr<ID3D11Texture2D>          m_hdrTex;
    ComPtr<ID3D11RenderTargetView>   m_hdrRTV;
    ComPtr<ID3D11ShaderResourceView> m_hdrSRV;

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

    // Staging-текстура для чтения яркости на CPU (1x1)
    ComPtr<ID3D11Texture2D> m_lumStaging;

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

    // Шейдеры пост-обработки
    ComPtr<ID3D11PixelShader>  m_lumCalcPS;
    ComPtr<ID3D11PixelShader>  m_lumDownPS;
    ComPtr<ID3D11PixelShader>  m_tonemapPS;

    // Сэмплер и константный буфер для tone mapping
    ComPtr<ID3D11SamplerState> m_linearSampler;
    ComPtr<ID3D11Buffer>       m_cbTonemap;

    struct CBTonemap
    {
        float exposure;
        float pad[3];
    };

    // Eye Adaptation (на CPU)
    float m_adaptedLuminance;
    float m_currentExposure;
    float m_adaptationSpeed;
    std::chrono::steady_clock::time_point m_prevFrameTime;

    HWND m_hWnd;
    bool m_imguiReady = false;
};
