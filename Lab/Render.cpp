#include "AppFramework.h"
#include "Render.h"
#include <d3dcompiler.h>
#include <string>
#include <cmath>
#include <algorithm>

#pragma comment(lib, "d3dcompiler.lib")
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "dxguid.lib")

// Формат вершины сцены: позиция + нормаль + цвет (float4)
struct SceneVertex
{
    float pos[3];
    float normal[3];
    float color[4];
};

// Содержимое CB для мировой матрицы
struct CBWorld
{
    XMMATRIX worldMatrix;
};

// Содержимое CB для матрицы камеры
struct CBViewProjection
{
    XMMATRIX vpMatrix;
};

// Данные об источниках света (соответствует layout в PixelShader.ps, register b2)
struct CBLightData
{
    XMINT4   lightCount;        // x = количество активных
    XMFLOAT4 lightPositions[10];
    XMFLOAT4 lightColors[10];   // rgb + яркость в w
    XMFLOAT4 ambient;
};

// Утилита: присваивает D3D-объекту отладочное имя (видно в RenderDoc)
template<typename T>
inline void SetObjectLabel(ComPtr<T>& obj, const char* label)
{
    if (obj)
        obj->SetPrivateData(WKPDID_D3DDebugObjectName, static_cast<UINT>(strlen(label)), label);
}

Render::Render()
    : m_camPosition(0.5f, 0.3f, -5.5f)
    , m_camYaw(0.0f)
    , m_camPitch(0.0f)
    , m_cubeAngle(0.0f)
    , m_autoRotate(true)
    , m_adaptedLuminance(0.0f)
    , m_currentExposure(1.0f)
    , m_adaptationSpeed(0.35f)
    , m_prevFrameTime(std::chrono::steady_clock::now())
    , m_hWnd(nullptr)
{
}

Render::~Render()
{
    Shutdown();
}

HRESULT Render::Initialize(HWND hWnd)
{
    m_hWnd = hWnd;

    HRESULT hr = InitDeviceAndSwapChain(hWnd);
    if (FAILED(hr))
    {
        OutputDebugString(L"[ERROR] Не удалось инициализировать устройство D3D11\n");
        return hr;
    }

    RECT clientArea;
    GetClientRect(hWnd, &clientArea);
    UINT w = clientArea.right - clientArea.left;
    UINT h = clientArea.bottom - clientArea.top;

    hr = CreateDepthBuffer(w, h);
    if (FAILED(hr))
    {
        OutputDebugString(L"[ERROR] Не удалось создать буфер глубины\n");
        return hr;
    }

    hr = InitGeometryBuffers();
    if (FAILED(hr))
    {
        OutputDebugString(L"[ERROR] Не удалось создать геометрические буферы\n");
        return hr;
    }

    // Три точечных источника: красный, зелёный, синий
    m_lights.resize(3);
    m_lights[0].position = XMFLOAT4( 1.2f, 1.8f,  0.5f, 1.0f);
    m_lights[0].color    = XMFLOAT4(1.0f, 0.15f, 0.1f, 1.0f);
    m_lights[1].position = XMFLOAT4(-0.6f, 1.6f,  1.0f, 1.0f);
    m_lights[1].color    = XMFLOAT4(0.1f, 0.9f, 0.15f, 1.0f);
    m_lights[2].position = XMFLOAT4(-0.4f, 1.4f, -1.1f, 1.0f);
    m_lights[2].color    = XMFLOAT4(0.1f, 0.15f, 1.0f, 1.0f);

    hr = CompileAndCreateShaders();
    if (FAILED(hr))
    {
        OutputDebugString(L"[ERROR] Не удалось скомпилировать шейдеры\n");
        return hr;
    }

    // Инициализация ImGui
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::StyleColorsDark();

    if (!ImGui_ImplWin32_Init(hWnd))
    {
        OutputDebugString(L"[ERROR] ImGui Win32 init не удался\n");
        ImGui::DestroyContext();
        return E_FAIL;
    }
    if (!ImGui_ImplDX11_Init(m_d3dDevice.Get(), m_deviceCtx.Get()))
    {
        OutputDebugString(L"[ERROR] ImGui DX11 init не удался\n");
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
        return E_FAIL;
    }
    m_imguiReady = true;

    LabelD3DResources();

    hr = InitQuadResources();
    if (FAILED(hr))
    {
        OutputDebugString(L"[ERROR] Не удалось создать ресурсы quad\n");
        return hr;
    }

    hr = InitPostProcessShaders();
    if (FAILED(hr))
    {
        OutputDebugString(L"[ERROR] Не удалось создать шейдеры пост-обработки\n");
        return hr;
    }

    hr = CreateHDRResources(w, h);
    if (FAILED(hr))
    {
        OutputDebugString(L"[ERROR] Не удалось создать HDR ресурсы\n");
        return hr;
    }

    hr = CreateLuminanceChain(w, h);
    if (FAILED(hr))
    {
        OutputDebugString(L"[ERROR] Не удалось создать цепочку яркости\n");
        return hr;
    }

    return S_OK;
}

void Render::Shutdown()
{
    if (m_imguiReady)
    {
        ImGui_ImplDX11_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
        m_imguiReady = false;
    }

    m_hdrTex.Reset();
    m_hdrRTV.Reset();
    m_hdrSRV.Reset();
    m_lumChain.clear();
    m_lumStaging.Reset();
    m_quadVB.Reset();
    m_quadIB.Reset();
    m_quadVS.Reset();
    m_quadLayout.Reset();
    m_lumCalcPS.Reset();
    m_lumDownPS.Reset();
    m_tonemapPS.Reset();
    m_linearSampler.Reset();
    m_cbTonemap.Reset();

    if (m_deviceCtx)
        m_deviceCtx->ClearState();
}

// ========== Инициализация устройства ==========

HRESULT Render::InitDeviceAndSwapChain(HWND hWnd)
{
    // Получаем DXGI-фабрику для перечисления адаптеров
    ComPtr<IDXGIFactory> dxgiFactory;
    HRESULT hr = CreateDXGIFactory(__uuidof(IDXGIFactory), &dxgiFactory);
    if (FAILED(hr))
    {
        OutputDebugString(L"[ERROR] CreateDXGIFactory не удался\n");
        return hr;
    }

    // Ищем первый аппаратный адаптер (пропускаем программный рендерер)
    ComPtr<IDXGIAdapter> selectedAdapter;
    UINT idx = 0;
    while (SUCCEEDED(dxgiFactory->EnumAdapters(idx, &selectedAdapter)))
    {
        DXGI_ADAPTER_DESC adapterInfo;
        selectedAdapter->GetDesc(&adapterInfo);

        if (wcscmp(adapterInfo.Description, L"Microsoft Basic Render Driver") != 0)
            break;

        selectedAdapter.Reset();
        ++idx;
    }

    // В Debug-конфигурации включаем отладочный слой D3D11
    UINT deviceFlags = 0;
#if defined(_DEBUG)
    deviceFlags |= D3D11_CREATE_DEVICE_DEBUG;
#endif

    D3D_FEATURE_LEVEL requestedLevel[] = { D3D_FEATURE_LEVEL_11_0 };
    D3D_FEATURE_LEVEL obtainedLevel;

    hr = D3D11CreateDevice(
        selectedAdapter.Get(),
        D3D_DRIVER_TYPE_UNKNOWN,
        nullptr,
        deviceFlags,
        requestedLevel,
        1,
        D3D11_SDK_VERSION,
        &m_d3dDevice,
        &obtainedLevel,
        &m_deviceCtx
    );

    if (FAILED(hr))
    {
        OutputDebugString(L"[ERROR] D3D11CreateDevice не удался\n");
        return hr;
    }

    // Описание swap chain
    DXGI_SWAP_CHAIN_DESC swapDesc = {};
    swapDesc.BufferCount = 2;
    swapDesc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    swapDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    swapDesc.OutputWindow = hWnd;
    swapDesc.SampleDesc.Count = 1;
    swapDesc.SampleDesc.Quality = 0;
    swapDesc.Windowed = TRUE;
    swapDesc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    hr = dxgiFactory->CreateSwapChain(m_d3dDevice.Get(), &swapDesc, &m_pSwapChain);
    if (FAILED(hr))
    {
        OutputDebugString(L"[ERROR] CreateSwapChain не удался\n");
        return hr;
    }

    hr = CreateBackBufferRTV();
    if (FAILED(hr))
    {
        OutputDebugString(L"[ERROR] Не удалось создать RTV для back buffer\n");
        return hr;
    }

    // Запрашиваем интерфейс аннотаций для пометок в RenderDoc
    hr = m_deviceCtx->QueryInterface(__uuidof(ID3DUserDefinedAnnotation), &m_debugAnnotation);
    if (FAILED(hr))
    {
        OutputDebugString(L"[WARN] ID3DUserDefinedAnnotation недоступен\n");
        m_debugAnnotation = nullptr;
    }

    return S_OK;
}

HRESULT Render::CreateBackBufferRTV()
{
    ComPtr<ID3D11Texture2D> backBuf;
    HRESULT hr = m_pSwapChain->GetBuffer(0, __uuidof(ID3D11Texture2D), &backBuf);
    if (FAILED(hr))
    {
        OutputDebugString(L"[ERROR] GetBuffer для back buffer не удался\n");
        return hr;
    }

    hr = m_d3dDevice->CreateRenderTargetView(backBuf.Get(), nullptr, &m_backBufferRTV);
    if (FAILED(hr))
    {
        OutputDebugString(L"[ERROR] CreateRenderTargetView не удался\n");
        return hr;
    }

    return S_OK;
}

HRESULT Render::CreateDepthBuffer(UINT width, UINT height)
{
    // Текстура глубины
    D3D11_TEXTURE2D_DESC texDesc = {};
    texDesc.Width = width;
    texDesc.Height = height;
    texDesc.MipLevels = 1;
    texDesc.ArraySize = 1;
    texDesc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    texDesc.SampleDesc.Count = 1;
    texDesc.SampleDesc.Quality = 0;
    texDesc.Usage = D3D11_USAGE_DEFAULT;
    texDesc.BindFlags = D3D11_BIND_DEPTH_STENCIL;

    HRESULT hr = m_d3dDevice->CreateTexture2D(&texDesc, nullptr, &m_depthTex);
    if (FAILED(hr))
    {
        OutputDebugString(L"[ERROR] Не удалось создать текстуру глубины\n");
        return hr;
    }

    // Depth Stencil View
    D3D11_DEPTH_STENCIL_VIEW_DESC dsvDesc = {};
    dsvDesc.Format = texDesc.Format;
    dsvDesc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
    dsvDesc.Texture2D.MipSlice = 0;

    hr = m_d3dDevice->CreateDepthStencilView(m_depthTex.Get(), &dsvDesc, &m_depthDSV);
    if (FAILED(hr))
    {
        OutputDebugString(L"[ERROR] Не удалось создать DSV\n");
        return hr;
    }

    // Привязка render target + depth
    m_deviceCtx->OMSetRenderTargets(1, m_backBufferRTV.GetAddressOf(), m_depthDSV.Get());

    // Настройка области вывода
    D3D11_VIEWPORT viewport = {};
    viewport.Width = static_cast<float>(width);
    viewport.Height = static_cast<float>(height);
    viewport.MinDepth = 0.0f;
    viewport.MaxDepth = 1.0f;
    viewport.TopLeftX = 0;
    viewport.TopLeftY = 0;
    m_deviceCtx->RSSetViewports(1, &viewport);

    return S_OK;
}

// ========== HDR ресурсы ==========

HRESULT Render::CreateHDRResources(UINT width, UINT height)
{
    m_hdrTex.Reset();
    m_hdrRTV.Reset();
    m_hdrSRV.Reset();

    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    desc.SampleDesc.Count = 1;
    desc.SampleDesc.Quality = 0;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

    HRESULT hr = m_d3dDevice->CreateTexture2D(&desc, nullptr, &m_hdrTex);
    if (FAILED(hr)) return hr;

    hr = m_d3dDevice->CreateRenderTargetView(m_hdrTex.Get(), nullptr, &m_hdrRTV);
    if (FAILED(hr)) return hr;

    return m_d3dDevice->CreateShaderResourceView(m_hdrTex.Get(), nullptr, &m_hdrSRV);
}

HRESULT Render::CreateLuminanceChain(UINT width, UINT height)
{
    m_lumChain.clear();
    m_lumStaging.Reset();

    UINT w = width, h = height;

    // Уровень 0 — полный размер, хранит log(яркость)
    {
        LuminanceLevel level;
        level.width = w;
        level.height = h;

        D3D11_TEXTURE2D_DESC desc = {};
        desc.Width = w;
        desc.Height = h;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R32_FLOAT;
        desc.SampleDesc.Count = 1;
        desc.SampleDesc.Quality = 0;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

        HRESULT hr = m_d3dDevice->CreateTexture2D(&desc, nullptr, &level.texture);
        if (FAILED(hr)) return hr;
        hr = m_d3dDevice->CreateRenderTargetView(level.texture.Get(), nullptr, &level.rtv);
        if (FAILED(hr)) return hr;
        hr = m_d3dDevice->CreateShaderResourceView(level.texture.Get(), nullptr, &level.srv);
        if (FAILED(hr)) return hr;

        m_lumChain.push_back(std::move(level));
    }

    // Последовательное уменьшение до 1x1
    while (w > 1 || h > 1)
    {
        w = (std::max)(1u, w / 2);
        h = (std::max)(1u, h / 2);

        LuminanceLevel level;
        level.width = w;
        level.height = h;

        D3D11_TEXTURE2D_DESC desc = {};
        desc.Width = w;
        desc.Height = h;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R32_FLOAT;
        desc.SampleDesc.Count = 1;
        desc.SampleDesc.Quality = 0;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

        HRESULT hr = m_d3dDevice->CreateTexture2D(&desc, nullptr, &level.texture);
        if (FAILED(hr)) return hr;
        hr = m_d3dDevice->CreateRenderTargetView(level.texture.Get(), nullptr, &level.rtv);
        if (FAILED(hr)) return hr;
        hr = m_d3dDevice->CreateShaderResourceView(level.texture.Get(), nullptr, &level.srv);
        if (FAILED(hr)) return hr;

        m_lumChain.push_back(std::move(level));
    }

    // Staging-текстура для чтения финального 1x1 значения на CPU
    D3D11_TEXTURE2D_DESC stagingDesc = {};
    stagingDesc.Width = 1;
    stagingDesc.Height = 1;
    stagingDesc.MipLevels = 1;
    stagingDesc.ArraySize = 1;
    stagingDesc.Format = DXGI_FORMAT_R32_FLOAT;
    stagingDesc.SampleDesc.Count = 1;
    stagingDesc.SampleDesc.Quality = 0;
    stagingDesc.Usage = D3D11_USAGE_STAGING;
    stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

    return m_d3dDevice->CreateTexture2D(&stagingDesc, nullptr, &m_lumStaging);
}

// ========== Полноэкранный quad ==========

HRESULT Render::InitQuadResources()
{
    // Компиляция VS для полноэкранного прямоугольника
    UINT shaderFlags = D3DCOMPILE_ENABLE_STRICTNESS;
#if defined(_DEBUG)
    shaderFlags |= D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#endif

    ComPtr<ID3DBlob> vsCode;
    ComPtr<ID3DBlob> compileErrors;
    HRESULT hr = D3DCompileFromFile(
        L"PostProcess.vs", nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
        "main", "vs_5_0", shaderFlags, 0, &vsCode, &compileErrors);
    if (FAILED(hr))
    {
        if (compileErrors) OutputDebugStringA(static_cast<const char*>(compileErrors->GetBufferPointer()));
        return hr;
    }

    hr = m_d3dDevice->CreateVertexShader(vsCode->GetBufferPointer(), vsCode->GetBufferSize(), nullptr, &m_quadVS);
    if (FAILED(hr)) return hr;

    // Input layout для quad: позиция + UV
    D3D11_INPUT_ELEMENT_DESC quadDesc[] =
    {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0,  0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,    0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 }
    };
    hr = m_d3dDevice->CreateInputLayout(quadDesc, 2, vsCode->GetBufferPointer(), vsCode->GetBufferSize(), &m_quadLayout);
    if (FAILED(hr)) return hr;

    // Четыре вершины полноэкранного прямоугольника
    QuadVertex quadVerts[4] =
    {
        { -1.0f, -1.0f, 0.0f,   0.0f, 1.0f },
        {  1.0f, -1.0f, 0.0f,   1.0f, 1.0f },
        { -1.0f,  1.0f, 0.0f,   0.0f, 0.0f },
        {  1.0f,  1.0f, 0.0f,   1.0f, 0.0f }
    };

    D3D11_BUFFER_DESC vbDesc = {};
    vbDesc.ByteWidth = sizeof(quadVerts);
    vbDesc.Usage = D3D11_USAGE_DEFAULT;
    vbDesc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    D3D11_SUBRESOURCE_DATA vbInit = {};
    vbInit.pSysMem = quadVerts;
    hr = m_d3dDevice->CreateBuffer(&vbDesc, &vbInit, &m_quadVB);
    if (FAILED(hr)) return hr;

    // Два треугольника
    WORD quadIdx[6] = { 0, 1, 2, 1, 3, 2 };
    D3D11_BUFFER_DESC ibDesc = {};
    ibDesc.ByteWidth = sizeof(quadIdx);
    ibDesc.Usage = D3D11_USAGE_DEFAULT;
    ibDesc.BindFlags = D3D11_BIND_INDEX_BUFFER;
    D3D11_SUBRESOURCE_DATA ibInit = {};
    ibInit.pSysMem = quadIdx;
    hr = m_d3dDevice->CreateBuffer(&ibDesc, &ibInit, &m_quadIB);
    if (FAILED(hr)) return hr;

    return S_OK;
}

HRESULT Render::InitPostProcessShaders()
{
    UINT shaderFlags = D3DCOMPILE_ENABLE_STRICTNESS;
#if defined(_DEBUG)
    shaderFlags |= D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#endif

    ComPtr<ID3DBlob> psCode;

    // Шейдер вычисления яркости
    HRESULT hr = D3DCompileFromFile(L"LuminanceCalc.ps", nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
        "main", "ps_5_0", shaderFlags, 0, &psCode, nullptr);
    if (FAILED(hr)) return hr;
    hr = m_d3dDevice->CreatePixelShader(psCode->GetBufferPointer(), psCode->GetBufferSize(), nullptr, &m_lumCalcPS);
    if (FAILED(hr)) return hr;

    // Шейдер уменьшения
    hr = D3DCompileFromFile(L"LuminanceDown.ps", nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
        "main", "ps_5_0", shaderFlags, 0, &psCode, nullptr);
    if (FAILED(hr)) return hr;
    hr = m_d3dDevice->CreatePixelShader(psCode->GetBufferPointer(), psCode->GetBufferSize(), nullptr, &m_lumDownPS);
    if (FAILED(hr)) return hr;

    // Шейдер tone mapping
    hr = D3DCompileFromFile(L"ToneMapping.ps", nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
        "main", "ps_5_0", shaderFlags, 0, &psCode, nullptr);
    if (FAILED(hr)) return hr;
    hr = m_d3dDevice->CreatePixelShader(psCode->GetBufferPointer(), psCode->GetBufferSize(), nullptr, &m_tonemapPS);
    if (FAILED(hr)) return hr;

    // Линейный сэмплер с зажатием координат
    D3D11_SAMPLER_DESC sampDesc = {};
    sampDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampDesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.ComparisonFunc = D3D11_COMPARISON_ALWAYS;
    sampDesc.MinLOD = 0;
    sampDesc.MaxLOD = D3D11_FLOAT32_MAX;
    hr = m_d3dDevice->CreateSamplerState(&sampDesc, &m_linearSampler);
    if (FAILED(hr)) return hr;

    // Константный буфер для экспозиции
    D3D11_BUFFER_DESC cbDesc = {};
    cbDesc.ByteWidth = sizeof(CBTonemap);
    cbDesc.Usage = D3D11_USAGE_DYNAMIC;
    cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    hr = m_d3dDevice->CreateBuffer(&cbDesc, nullptr, &m_cbTonemap);
    if (FAILED(hr)) return hr;

    return S_OK;
}

// ========== Геометрия ==========

HRESULT Render::InitGeometryBuffers()
{
    // 24 вершины куба: каждая грань задаётся 4 вершинами с нормалью и цветом.
    // Лёгкий оттенок на каждой паре граней помогает различать стороны даже без света.
    SceneVertex vertices[24] =
    {
        // Передняя грань (+Z)
        { {-1.0f, -1.0f,  1.0f}, { 0.0f,  0.0f,  1.0f}, {0.95f, 0.92f, 0.90f, 1.0f} },
        { { 1.0f, -1.0f,  1.0f}, { 0.0f,  0.0f,  1.0f}, {0.95f, 0.92f, 0.90f, 1.0f} },
        { { 1.0f,  1.0f,  1.0f}, { 0.0f,  0.0f,  1.0f}, {0.95f, 0.92f, 0.90f, 1.0f} },
        { {-1.0f,  1.0f,  1.0f}, { 0.0f,  0.0f,  1.0f}, {0.95f, 0.92f, 0.90f, 1.0f} },

        // Задняя грань (-Z)
        { { 1.0f, -1.0f, -1.0f}, { 0.0f,  0.0f, -1.0f}, {0.90f, 0.95f, 0.92f, 1.0f} },
        { {-1.0f, -1.0f, -1.0f}, { 0.0f,  0.0f, -1.0f}, {0.90f, 0.95f, 0.92f, 1.0f} },
        { {-1.0f,  1.0f, -1.0f}, { 0.0f,  0.0f, -1.0f}, {0.90f, 0.95f, 0.92f, 1.0f} },
        { { 1.0f,  1.0f, -1.0f}, { 0.0f,  0.0f, -1.0f}, {0.90f, 0.95f, 0.92f, 1.0f} },

        // Левая грань (-X)
        { {-1.0f, -1.0f, -1.0f}, {-1.0f,  0.0f,  0.0f}, {0.92f, 0.90f, 0.95f, 1.0f} },
        { {-1.0f, -1.0f,  1.0f}, {-1.0f,  0.0f,  0.0f}, {0.92f, 0.90f, 0.95f, 1.0f} },
        { {-1.0f,  1.0f,  1.0f}, {-1.0f,  0.0f,  0.0f}, {0.92f, 0.90f, 0.95f, 1.0f} },
        { {-1.0f,  1.0f, -1.0f}, {-1.0f,  0.0f,  0.0f}, {0.92f, 0.90f, 0.95f, 1.0f} },

        // Правая грань (+X)
        { { 1.0f, -1.0f,  1.0f}, { 1.0f,  0.0f,  0.0f}, {0.93f, 0.93f, 0.88f, 1.0f} },
        { { 1.0f, -1.0f, -1.0f}, { 1.0f,  0.0f,  0.0f}, {0.93f, 0.93f, 0.88f, 1.0f} },
        { { 1.0f,  1.0f, -1.0f}, { 1.0f,  0.0f,  0.0f}, {0.93f, 0.93f, 0.88f, 1.0f} },
        { { 1.0f,  1.0f,  1.0f}, { 1.0f,  0.0f,  0.0f}, {0.93f, 0.93f, 0.88f, 1.0f} },

        // Верхняя грань (+Y)
        { {-1.0f,  1.0f,  1.0f}, { 0.0f,  1.0f,  0.0f}, {0.98f, 0.98f, 0.96f, 1.0f} },
        { { 1.0f,  1.0f,  1.0f}, { 0.0f,  1.0f,  0.0f}, {0.98f, 0.98f, 0.96f, 1.0f} },
        { { 1.0f,  1.0f, -1.0f}, { 0.0f,  1.0f,  0.0f}, {0.98f, 0.98f, 0.96f, 1.0f} },
        { {-1.0f,  1.0f, -1.0f}, { 0.0f,  1.0f,  0.0f}, {0.98f, 0.98f, 0.96f, 1.0f} },

        // Нижняя грань (-Y)
        { {-1.0f, -1.0f, -1.0f}, { 0.0f, -1.0f,  0.0f}, {0.85f, 0.85f, 0.85f, 1.0f} },
        { { 1.0f, -1.0f, -1.0f}, { 0.0f, -1.0f,  0.0f}, {0.85f, 0.85f, 0.85f, 1.0f} },
        { { 1.0f, -1.0f,  1.0f}, { 0.0f, -1.0f,  0.0f}, {0.85f, 0.85f, 0.85f, 1.0f} },
        { {-1.0f, -1.0f,  1.0f}, { 0.0f, -1.0f,  0.0f}, {0.85f, 0.85f, 0.85f, 1.0f} }
    };

    // 36 индексов (CW при виде снаружи)
    WORD indices[36] =
    {
        0,  2,  1,   0,  3,  2,    // +Z
        4,  6,  5,   4,  7,  6,    // -Z
        8, 10,  9,   8, 11, 10,    // -X
       12, 14, 13,  12, 15, 14,    // +X
       16, 18, 17,  16, 19, 18,    // +Y
       20, 22, 21,  20, 23, 22     // -Y
    };

    // Vertex buffer
    D3D11_BUFFER_DESC vbDesc = {};
    vbDesc.ByteWidth = sizeof(vertices);
    vbDesc.Usage = D3D11_USAGE_DEFAULT;
    vbDesc.BindFlags = D3D11_BIND_VERTEX_BUFFER;

    D3D11_SUBRESOURCE_DATA vbInit = {};
    vbInit.pSysMem = vertices;

    HRESULT hr = m_d3dDevice->CreateBuffer(&vbDesc, &vbInit, &m_cubeVB);
    if (FAILED(hr))
    {
        OutputDebugString(L"[ERROR] Не удалось создать vertex buffer\n");
        return hr;
    }

    // Index buffer
    D3D11_BUFFER_DESC ibDesc = {};
    ibDesc.ByteWidth = sizeof(indices);
    ibDesc.Usage = D3D11_USAGE_DEFAULT;
    ibDesc.BindFlags = D3D11_BIND_INDEX_BUFFER;

    D3D11_SUBRESOURCE_DATA ibInit = {};
    ibInit.pSysMem = indices;

    hr = m_d3dDevice->CreateBuffer(&ibDesc, &ibInit, &m_cubeIB);
    if (FAILED(hr))
    {
        OutputDebugString(L"[ERROR] Не удалось создать index buffer\n");
        return hr;
    }

    // CB для мировой матрицы (обновляется через UpdateSubresource)
    D3D11_BUFFER_DESC cbDesc = {};
    cbDesc.ByteWidth = sizeof(CBWorld);
    cbDesc.Usage = D3D11_USAGE_DEFAULT;
    cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;

    hr = m_d3dDevice->CreateBuffer(&cbDesc, nullptr, &m_cbWorld);
    if (FAILED(hr))
    {
        OutputDebugString(L"[ERROR] Не удалось создать CB world\n");
        return hr;
    }

    // CB для view-projection (обновляется через Map/Unmap)
    cbDesc.ByteWidth = sizeof(CBViewProjection);
    cbDesc.Usage = D3D11_USAGE_DYNAMIC;
    cbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

    hr = m_d3dDevice->CreateBuffer(&cbDesc, nullptr, &m_cbViewProj);
    if (FAILED(hr))
    {
        OutputDebugString(L"[ERROR] Не удалось создать CB view-projection\n");
        return hr;
    }

    // CB для источников света
    cbDesc.ByteWidth = sizeof(CBLightData);
    cbDesc.Usage = D3D11_USAGE_DYNAMIC;
    cbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

    hr = m_d3dDevice->CreateBuffer(&cbDesc, nullptr, &m_cbLights);
    if (FAILED(hr))
    {
        OutputDebugString(L"[ERROR] Не удалось создать CB lights\n");
        return hr;
    }

    return S_OK;
}

// ========== Компиляция шейдеров ==========

HRESULT Render::CompileAndCreateShaders()
{
    // В Debug дополнительно включаем отладочную информацию в шейдерах
    UINT shaderFlags = D3DCOMPILE_ENABLE_STRICTNESS;
#if defined(_DEBUG)
    shaderFlags |= D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#endif

    ComPtr<ID3DBlob> vsCode;
    ComPtr<ID3DBlob> compileErrors;

    // --- Vertex Shader ---
    HRESULT hr = D3DCompileFromFile(
        L"VertexShader.vs",
        nullptr,
        D3D_COMPILE_STANDARD_FILE_INCLUDE,
        "main",
        "vs_5_0",
        shaderFlags,
        0,
        &vsCode,
        &compileErrors
    );
    if (FAILED(hr))
    {
        if (compileErrors)
            OutputDebugStringA(static_cast<const char*>(compileErrors->GetBufferPointer()));
        OutputDebugString(L"[ERROR] Компиляция vertex shader не удалась\n");
        return hr;
    }

    hr = m_d3dDevice->CreateVertexShader(
        vsCode->GetBufferPointer(),
        vsCode->GetBufferSize(),
        nullptr,
        &m_sceneVS
    );

    if (FAILED(hr))
    {
        OutputDebugString(L"[ERROR] CreateVertexShader не удался\n");
        return hr;
    }

    // --- Pixel Shader ---
    ComPtr<ID3DBlob> psCode;
    hr = D3DCompileFromFile(
        L"PixelShader.ps",
        nullptr,
        D3D_COMPILE_STANDARD_FILE_INCLUDE,
        "main",
        "ps_5_0",
        shaderFlags,
        0,
        &psCode,
        &compileErrors
    );
    if (FAILED(hr))
    {
        if (compileErrors)
            OutputDebugStringA(static_cast<const char*>(compileErrors->GetBufferPointer()));
        OutputDebugString(L"[ERROR] Компиляция pixel shader не удалась\n");
        return hr;
    }

    hr = m_d3dDevice->CreatePixelShader(
        psCode->GetBufferPointer(),
        psCode->GetBufferSize(),
        nullptr,
        &m_scenePS
    );

    if (FAILED(hr))
    {
        OutputDebugString(L"[ERROR] CreatePixelShader не удался\n");
        return hr;
    }

    // --- Input Layout (позиция + нормаль + цвет float4) ---
    D3D11_INPUT_ELEMENT_DESC inputDesc[] =
    {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT,    0,  0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "NORMAL",   0, DXGI_FORMAT_R32G32B32_FLOAT,    0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR",    0, DXGI_FORMAT_R32G32B32A32_FLOAT,  0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0 }
    };

    hr = m_d3dDevice->CreateInputLayout(
        inputDesc,
        3,
        vsCode->GetBufferPointer(),
        vsCode->GetBufferSize(),
        &m_sceneLayout
    );

    if (FAILED(hr))
    {
        OutputDebugString(L"[ERROR] CreateInputLayout не удался\n");
        return hr;
    }

    return S_OK;
}

void Render::LabelD3DResources()
{
#if defined(_DEBUG)
    SetObjectLabel(m_d3dDevice, "D3D Device");
    SetObjectLabel(m_deviceCtx, "Immediate Context");
    SetObjectLabel(m_pSwapChain, "Primary SwapChain");
    SetObjectLabel(m_backBufferRTV, "BackBuffer RTV");
    SetObjectLabel(m_depthDSV, "Depth DSV");
    SetObjectLabel(m_cubeVB, "Cube VB");
    SetObjectLabel(m_cubeIB, "Cube IB");
    SetObjectLabel(m_cbWorld, "CB World");
    SetObjectLabel(m_cbViewProj, "CB ViewProj");
    SetObjectLabel(m_sceneVS, "Scene VS");
    SetObjectLabel(m_scenePS, "Scene PS");
#endif
}

// ========== Основной рендер-цикл ==========

void Render::RenderFrame()
{
    if (m_debugAnnotation)
        m_debugAnnotation->BeginEvent(L"Frame Render");

    // Заливка фона и очистка глубины (рисуем в HDR текстуру)
    float bgColor[4] = { 0.1f, 0.05f, 0.2f, 1.0f };
    m_deviceCtx->ClearRenderTargetView(m_hdrRTV.Get(), bgColor);
    m_deviceCtx->ClearDepthStencilView(m_depthDSV.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);

    // Привязка HDR render target + depth
    ID3D11RenderTargetView* rtvs[] = { m_hdrRTV.Get() };
    m_deviceCtx->OMSetRenderTargets(1, rtvs, m_depthDSV.Get());

    RECT rc;
    GetClientRect(m_hWnd, &rc);
    D3D11_VIEWPORT vp = { 0, 0, static_cast<float>(rc.right - rc.left), static_cast<float>(rc.bottom - rc.top), 0, 1 };
    m_deviceCtx->RSSetViewports(1, &vp);

    // Обновление матриц и буферов
    UpdateMatrices();

    // Привязка буферов к шейдерам
    ID3D11Buffer* vsCBs[] = { m_cbWorld.Get(), m_cbViewProj.Get(), m_cbLights.Get() };
    m_deviceCtx->VSSetConstantBuffers(0, 3, vsCBs);
    m_deviceCtx->PSSetConstantBuffers(2, 1, m_cbLights.GetAddressOf());

    // Отрисовка куба
    DrawGeometry();

    // Вычисление средней яркости и eye adaptation
    ComputeAverageLuminance();

    // Переключение на back buffer и tone mapping
    m_deviceCtx->OMSetRenderTargets(1, m_backBufferRTV.GetAddressOf(), nullptr);
    m_deviceCtx->ClearRenderTargetView(m_backBufferRTV.Get(), bgColor);

    ApplyToneMapping();

    if (m_debugAnnotation)
        m_debugAnnotation->EndEvent();

    // ImGui: панель управления сценой
    if (m_imguiReady)
    {
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();

        ImGui::SetNextWindowSize(ImVec2(280, 0), ImGuiCond_FirstUseEver);
        ImGui::Begin("Scene Controls");

        const char* lightNames[] = { "Red", "Green", "Blue" };
        ImVec4 labelColors[] = {
            ImVec4(1.0f, 0.3f, 0.3f, 1.0f),
            ImVec4(0.3f, 1.0f, 0.3f, 1.0f),
            ImVec4(0.4f, 0.4f, 1.0f, 1.0f)
        };
        static const float presets[] = { 1.0f, 10.0f, 100.0f };

        if (ImGui::CollapsingHeader("Point Lights", ImGuiTreeNodeFlags_DefaultOpen))
        {
            for (int i = 0; i < static_cast<int>(m_lights.size()); ++i)
            {
                ImGui::PushID(i);
                ImGui::TextColored(labelColors[i], "%s", lightNames[i]);
                ImGui::SameLine(70);

                for (int p = 0; p < 3; ++p)
                {
                    if (p > 0) ImGui::SameLine();
                    bool selected = (m_lights[i].color.w == presets[p]);
                    if (selected) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.3f, 0.6f, 0.3f, 1.0f));

                    char label[16];
                    sprintf_s(label, "%g", presets[p]);
                    if (ImGui::SmallButton(label))
                        m_lights[i].color.w = presets[p];

                    if (selected) ImGui::PopStyleColor();
                }
                ImGui::PopID();
            }
        }

        if (ImGui::CollapsingHeader("Tone Mapping Info", ImGuiTreeNodeFlags_DefaultOpen))
        {
            ImGui::Text("Avg luminance: %.4f", m_adaptedLuminance);
            ImGui::Text("Exposure:      %.4f", m_currentExposure);
        }

        ImGui::End();

        ImGui::Render();
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    }

    m_pSwapChain->Present(1, 0);
}

void Render::DrawGeometry()
{
    // Сборка графического конвейера
    UINT vertexStride = sizeof(SceneVertex);
    UINT vertexOffset = 0;
    m_deviceCtx->IASetVertexBuffers(0, 1, m_cubeVB.GetAddressOf(), &vertexStride, &vertexOffset);
    m_deviceCtx->IASetIndexBuffer(m_cubeIB.Get(), DXGI_FORMAT_R16_UINT, 0);
    m_deviceCtx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    m_deviceCtx->IASetInputLayout(m_sceneLayout.Get());

    m_deviceCtx->VSSetShader(m_sceneVS.Get(), nullptr, 0);
    m_deviceCtx->PSSetShader(m_scenePS.Get(), nullptr, 0);

    // Отрисовка куба с меткой
    if (m_debugAnnotation)
        m_debugAnnotation->BeginEvent(L"Draw Cube");

    m_deviceCtx->DrawIndexed(36, 0, 0);

    if (m_debugAnnotation)
        m_debugAnnotation->EndEvent();
}

// ========== Обновление матриц и источников света ==========

void Render::UpdateMatrices()
{
    // Вращение куба вокруг оси Y (если включено автовращение)
    if (m_autoRotate)
    {
        m_cubeAngle += 0.005f;
        if (m_cubeAngle > XM_2PI)
            m_cubeAngle -= XM_2PI;
    }

    XMMATRIX worldMtx = XMMatrixRotationY(m_cubeAngle);
    XMMATRIX worldT = XMMatrixTranspose(worldMtx);
    m_deviceCtx->UpdateSubresource(m_cbWorld.Get(), 0, nullptr, &worldT, 0, 0);

    // Направление взгляда камеры из углов yaw/pitch
    XMVECTOR lookDir = XMVectorSet(
        cosf(m_camPitch) * sinf(m_camYaw),
        sinf(m_camPitch),
        cosf(m_camPitch) * cosf(m_camYaw),
        0.0f
    );

    XMVECTOR eyePos = XMLoadFloat3(&m_camPosition);
    XMVECTOR target = XMVectorAdd(eyePos, lookDir);
    XMVECTOR upDir = XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f);

    XMMATRIX viewMtx = XMMatrixLookAtLH(eyePos, target, upDir);

    // Перспективная проекция
    RECT rc;
    GetClientRect(m_hWnd, &rc);
    float aspectRatio = static_cast<float>(rc.right - rc.left) / static_cast<float>(rc.bottom - rc.top);
    XMMATRIX projMtx = XMMatrixPerspectiveFovLH(XM_PIDIV4, aspectRatio, 0.1f, 100.0f);

    XMMATRIX vpMtx = viewMtx * projMtx;
    XMMATRIX vpT = XMMatrixTranspose(vpMtx);

    // Запись view-projection через Map/Unmap
    D3D11_MAPPED_SUBRESOURCE mapData;
    HRESULT hr = m_deviceCtx->Map(m_cbViewProj.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapData);
    if (SUCCEEDED(hr))
    {
        memcpy(mapData.pData, &vpT, sizeof(XMMATRIX));
        m_deviceCtx->Unmap(m_cbViewProj.Get(), 0);
    }

    m_deviceCtx->VSSetConstantBuffers(0, 1, m_cbWorld.GetAddressOf());
    m_deviceCtx->VSSetConstantBuffers(1, 1, m_cbViewProj.GetAddressOf());

    // Заполнение буфера источников света
    CBLightData lightData;
    lightData.lightCount = XMINT4(static_cast<int>(m_lights.size()), 0, 0, 0);
    for (size_t i = 0; i < m_lights.size(); ++i)
    {
        lightData.lightPositions[i] = m_lights[i].position;
        lightData.lightColors[i]    = m_lights[i].color;
    }
    lightData.ambient = XMFLOAT4(0.08f, 0.08f, 0.08f, 1.0f);

    if (SUCCEEDED(m_deviceCtx->Map(m_cbLights.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapData)))
    {
        memcpy(mapData.pData, &lightData, sizeof(lightData));
        m_deviceCtx->Unmap(m_cbLights.Get(), 0);
    }
}

// ========== Вычисление средней яркости (через уменьшение текстур) ==========

void Render::ComputeAverageLuminance()
{
    if (m_lumChain.empty()) return;

    // Запоминаем текущие render targets
    ComPtr<ID3D11RenderTargetView> prevRTV;
    ComPtr<ID3D11DepthStencilView> prevDSV;
    m_deviceCtx->OMGetRenderTargets(1, &prevRTV, &prevDSV);

    D3D11_VIEWPORT vp = {};
    vp.MinDepth = 0;
    vp.MaxDepth = 1;

    // Шаг 1: HDR текстура → лог-яркость (уровень 0)
    {
        auto& dst = m_lumChain[0];
        vp.Width = static_cast<float>(dst.width);
        vp.Height = static_cast<float>(dst.height);
        m_deviceCtx->RSSetViewports(1, &vp);
        m_deviceCtx->OMSetRenderTargets(1, dst.rtv.GetAddressOf(), nullptr);

        float black[4] = { 0, 0, 0, 0 };
        m_deviceCtx->ClearRenderTargetView(dst.rtv.Get(), black);

        m_deviceCtx->VSSetShader(m_quadVS.Get(), nullptr, 0);
        m_deviceCtx->PSSetShader(m_lumCalcPS.Get(), nullptr, 0);
        m_deviceCtx->PSSetShaderResources(0, 1, m_hdrSRV.GetAddressOf());
        m_deviceCtx->PSSetSamplers(0, 1, m_linearSampler.GetAddressOf());

        UINT stride = sizeof(QuadVertex);
        UINT offset = 0;
        m_deviceCtx->IASetVertexBuffers(0, 1, m_quadVB.GetAddressOf(), &stride, &offset);
        m_deviceCtx->IASetIndexBuffer(m_quadIB.Get(), DXGI_FORMAT_R16_UINT, 0);
        m_deviceCtx->IASetInputLayout(m_quadLayout.Get());
        m_deviceCtx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        m_deviceCtx->DrawIndexed(6, 0, 0);

        // Отвязать SRV
        ID3D11ShaderResourceView* nullSRV = nullptr;
        m_deviceCtx->PSSetShaderResources(0, 1, &nullSRV);
    }

    // Шаг 2: последовательное уменьшение до 1x1 (с линейной фильтрацией)
    for (size_t i = 1; i < m_lumChain.size(); ++i)
    {
        auto& src = m_lumChain[i - 1];
        auto& dst = m_lumChain[i];

        vp.Width = static_cast<float>(dst.width);
        vp.Height = static_cast<float>(dst.height);
        m_deviceCtx->RSSetViewports(1, &vp);
        m_deviceCtx->OMSetRenderTargets(1, dst.rtv.GetAddressOf(), nullptr);

        float black[4] = { 0, 0, 0, 0 };
        m_deviceCtx->ClearRenderTargetView(dst.rtv.Get(), black);

        m_deviceCtx->PSSetShader(m_lumDownPS.Get(), nullptr, 0);
        m_deviceCtx->PSSetShaderResources(0, 1, src.srv.GetAddressOf());
        m_deviceCtx->PSSetSamplers(0, 1, m_linearSampler.GetAddressOf());

        m_deviceCtx->DrawIndexed(6, 0, 0);

        ID3D11ShaderResourceView* nullSRV = nullptr;
        m_deviceCtx->PSSetShaderResources(0, 1, &nullSRV);
    }

    // Копирование финального 1x1 уровня в staging-текстуру для чтения на CPU
    auto& lastLevel = m_lumChain.back();
    m_deviceCtx->CopyResource(m_lumStaging.Get(), lastLevel.texture.Get());

    D3D11_MAPPED_SUBRESOURCE mapped;
    if (SUCCEEDED(m_deviceCtx->Map(m_lumStaging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
    {
        float meanLogL = *static_cast<float*>(mapped.pData);
        m_deviceCtx->Unmap(m_lumStaging.Get(), 0);

        // Обратное преобразование из лог-пространства
        float sceneLum = expf(meanLogL) - 1.0f;
        if (sceneLum < 0.001f) sceneLum = 0.001f;

        // Дельта времени
        auto now = std::chrono::steady_clock::now();
        float frameDt = std::chrono::duration<float>(now - m_prevFrameTime).count();
        m_prevFrameTime = now;

        // Плавная адаптация (экспоненциальное сглаживание)
        float smoothing = 1.0f - expf(-frameDt / m_adaptationSpeed);
        m_adaptedLuminance += (sceneLum - m_adaptedLuminance) * smoothing;
        if (m_adaptedLuminance < 0.001f) m_adaptedLuminance = 0.001f;

        // Автоматическая экспозиция (Reinhard key value)
        float key = 1.03f - 2.0f / (2.0f + log10f(m_adaptedLuminance + 1.0f));
        m_currentExposure = key / m_adaptedLuminance;

        // Запись экспозиции в CB для tone mapping
        D3D11_MAPPED_SUBRESOURCE cbMap;
        if (SUCCEEDED(m_deviceCtx->Map(m_cbTonemap.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &cbMap)))
        {
            CBTonemap* cb = static_cast<CBTonemap*>(cbMap.pData);
            cb->exposure = m_currentExposure;
            cb->pad[0] = cb->pad[1] = cb->pad[2] = 0.0f;
            m_deviceCtx->Unmap(m_cbTonemap.Get(), 0);
        }
    }

    // Восстановление предыдущих render targets и viewport
    m_deviceCtx->OMSetRenderTargets(1, prevRTV.GetAddressOf(), prevDSV.Get());
    RECT rc;
    GetClientRect(m_hWnd, &rc);
    vp.Width = static_cast<float>(rc.right - rc.left);
    vp.Height = static_cast<float>(rc.bottom - rc.top);
    vp.TopLeftX = 0;
    vp.TopLeftY = 0;
    m_deviceCtx->RSSetViewports(1, &vp);
}

// ========== Tone Mapping ==========

void Render::ApplyToneMapping()
{
    // Back buffer уже установлен как render target
    m_deviceCtx->VSSetShader(m_quadVS.Get(), nullptr, 0);
    m_deviceCtx->PSSetShader(m_tonemapPS.Get(), nullptr, 0);
    m_deviceCtx->PSSetShaderResources(0, 1, m_hdrSRV.GetAddressOf());
    m_deviceCtx->PSSetSamplers(0, 1, m_linearSampler.GetAddressOf());
    m_deviceCtx->PSSetConstantBuffers(0, 1, m_cbTonemap.GetAddressOf());

    // Растеризатор без отсечения граней для полноэкранного quad
    D3D11_RASTERIZER_DESC rsDesc = {};
    rsDesc.FillMode = D3D11_FILL_SOLID;
    rsDesc.CullMode = D3D11_CULL_NONE;
    rsDesc.FrontCounterClockwise = FALSE;
    ComPtr<ID3D11RasterizerState> rsNoCull;
    m_d3dDevice->CreateRasterizerState(&rsDesc, &rsNoCull);
    m_deviceCtx->RSSetState(rsNoCull.Get());

    UINT stride = sizeof(QuadVertex);
    UINT offset = 0;
    m_deviceCtx->IASetVertexBuffers(0, 1, m_quadVB.GetAddressOf(), &stride, &offset);
    m_deviceCtx->IASetIndexBuffer(m_quadIB.Get(), DXGI_FORMAT_R16_UINT, 0);
    m_deviceCtx->IASetInputLayout(m_quadLayout.Get());
    m_deviceCtx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    m_deviceCtx->DrawIndexed(6, 0, 0);

    // Отвязать SRV
    ID3D11ShaderResourceView* nullSRV = nullptr;
    m_deviceCtx->PSSetShaderResources(0, 1, &nullSRV);
}

// ========== Управление камерой ==========

void Render::MoveCamera(float dx, float dy, float dz)
{
    m_camPosition.x += dx;
    m_camPosition.y += dy;
    m_camPosition.z += dz;
}

void Render::RotateCamera(float deltaYaw, float deltaPitch)
{
    m_camYaw += deltaYaw;
    m_camPitch += deltaPitch;

    if (m_camYaw > XM_2PI)   m_camYaw -= XM_2PI;
    if (m_camYaw < -XM_2PI)  m_camYaw += XM_2PI;

    if (m_camPitch > XM_PIDIV2)  m_camPitch = XM_PIDIV2;
    if (m_camPitch < -XM_PIDIV2) m_camPitch = -XM_PIDIV2;
}

void Render::OrbitAroundTarget(float dx, float dy)
{
    XMVECTOR pivot = XMVectorZero();
    XMVECTOR camPos = XMLoadFloat3(&m_camPosition);
    XMVECTOR offset = camPos - pivot;

    float dist = XMVectorGetX(XMVector3Length(offset));
    if (dist < 0.001f) dist = 0.001f;

    XMVECTOR n = offset / dist;

    // Перевод в сферические координаты (azimuth, elevation)
    float ny = (std::max)(-1.0f, (std::min)(1.0f, XMVectorGetY(n)));
    float elevation = asinf(ny);
    float azimuth = atan2f(XMVectorGetZ(n), XMVectorGetX(n));

    azimuth += dx;
    elevation += dy;

    const float elevLimit = XM_PIDIV2 - 0.01f;
    elevation = (std::max)(-elevLimit, (std::min)(elevLimit, elevation));

    float ce = cosf(elevation);
    XMVECTOR updated = pivot + dist * XMVectorSet(
        ce * cosf(azimuth), sinf(elevation), ce * sinf(azimuth), 0.0f);
    XMStoreFloat3(&m_camPosition, updated);
}

void Render::ZoomCamera(float delta)
{
    XMVECTOR pivot = XMVectorZero();
    XMVECTOR camPos = XMLoadFloat3(&m_camPosition);
    XMVECTOR offset = camPos - pivot;
    float dist = XMVectorGetX(XMVector3Length(offset));

    dist += delta;
    if (dist < 0.5f) dist = 0.5f;

    XMVECTOR n = offset / XMVector3Length(offset);
    XMStoreFloat3(&m_camPosition, pivot + dist * n);
}

void Render::ToggleAutoRotate()
{
    m_autoRotate = !m_autoRotate;
}

// ========== Переключение яркости источников ==========

void Render::CycleLightBrightness(int lightIndex)
{
    if (lightIndex < 0 || lightIndex >= static_cast<int>(m_lights.size()))
        return;

    float current = m_lights[lightIndex].color.w;

    // Циклическое переключение: 1 → 10 → 100 → 1
    if (current < 5.0f)
        m_lights[lightIndex].color.w = 10.0f;
    else if (current < 50.0f)
        m_lights[lightIndex].color.w = 100.0f;
    else
        m_lights[lightIndex].color.w = 1.0f;
}

// ========== Обработка изменения размера окна ==========

void Render::OnWindowResize(HWND hWnd)
{
    if (!m_pSwapChain)
        return;

    // Отвязываем текущие render targets перед пересозданием
    m_deviceCtx->OMSetRenderTargets(0, nullptr, nullptr);
    m_backBufferRTV.Reset();
    m_depthDSV.Reset();
    m_depthTex.Reset();

    m_hdrTex.Reset();
    m_hdrRTV.Reset();
    m_hdrSRV.Reset();
    m_lumChain.clear();
    m_lumStaging.Reset();

    RECT rc;
    GetClientRect(hWnd, &rc);
    UINT newW = rc.right - rc.left;
    UINT newH = rc.bottom - rc.top;

    // Перестраиваем буферы swap chain под новый размер окна
    HRESULT hr = m_pSwapChain->ResizeBuffers(0, newW, newH, DXGI_FORMAT_UNKNOWN, 0);
    if (FAILED(hr))
    {
        OutputDebugString(L"[ERROR] ResizeBuffers не удался\n");
        return;
    }

    hr = CreateBackBufferRTV();
    if (FAILED(hr))
    {
        OutputDebugString(L"[ERROR] Пересоздание RTV не удалось\n");
        return;
    }

    hr = CreateDepthBuffer(newW, newH);
    if (FAILED(hr))
    {
        OutputDebugString(L"[ERROR] Пересоздание буфера глубины не удалось\n");
        return;
    }

    hr = CreateHDRResources(newW, newH);
    if (FAILED(hr))
    {
        OutputDebugString(L"[ERROR] Пересоздание HDR ресурсов не удалось\n");
        return;
    }

    hr = CreateLuminanceChain(newW, newH);
    if (FAILED(hr))
    {
        OutputDebugString(L"[ERROR] Пересоздание цепочки яркости не удалось\n");
        return;
    }
}
