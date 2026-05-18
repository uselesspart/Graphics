#include "AppFramework.h"
#include "Render.h"
#include <d3dcompiler.h>
#include <string>
#include <fstream>
#include <iterator>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <vector>

#include "src/stb_image.h"

#pragma comment(lib, "d3dcompiler.lib")
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "dxguid.lib")

// Формат вершины sky-сферы: позиция + нормаль + цвет
struct SceneVertex
{
    float pos[3];
    float normal[3];
    float color[4];
};

struct CBWorld
{
    XMMATRIX worldMatrix;
};

struct CBViewProjection
{
    XMMATRIX vpMatrix;
};

// Источники света (register b2)
struct CBLightData
{
    XMINT4   lightCount;
    XMFLOAT4 lightPositions[10];
    XMFLOAT4 lightColors[10];
    XMFLOAT4 ambient;
};

struct CBGltfMaterialData
{
    XMFLOAT4 baseColorFactor;
    float    metallicFactor;
    float    roughnessFactor;
    int      hasBaseColorTex;
    int      hasMRTex;
    XMFLOAT4 cameraPos;
    int      displayMode;
    int      iblEnable;
    int      hasEmissiveTex;
    int      pad0;
    XMFLOAT4 emissiveFactor;
};

struct CBBloomParams
{
    XMFLOAT4 thresholdAndTexel; // x=threshold, y=intensity, zw=texel size
    XMFLOAT4 blurDir;           // xy = direction (1,0) или (0,1)
};

struct GltfDxVertex
{
    float position[3];
    float normal[3];
    float texCoord[2];
};

template<typename T>
inline void SetObjectLabel(ComPtr<T>& obj, const char* label)
{
    if (obj)
        obj->SetPrivateData(WKPDID_D3DDebugObjectName, static_cast<UINT>(strlen(label)), label);
}

// ===== Генерация геометрии сферы (UV-сфера) =====
static void BuildUVSphere(int stacks, int slices, float radius,
                          std::vector<SceneVertex>& outVerts,
                          std::vector<WORD>& outIdx)
{
    outVerts.clear();
    outIdx.clear();

    for (int s = 0; s <= stacks; s++)
    {
        float phi = XM_PI * static_cast<float>(s) / static_cast<float>(stacks);
        float cp = cosf(phi);
        float sp = sinf(phi);

        for (int t = 0; t <= slices; t++)
        {
            float theta = XM_2PI * static_cast<float>(t) / static_cast<float>(slices);
            float ct = cosf(theta);
            float st = sinf(theta);

            float nx = sp * ct;
            float ny = cp;
            float nz = sp * st;

            SceneVertex v;
            v.pos[0] = nx * radius;
            v.pos[1] = ny * radius;
            v.pos[2] = nz * radius;
            v.normal[0] = nx;
            v.normal[1] = ny;
            v.normal[2] = nz;
            v.color[0] = 1.0f;
            v.color[1] = 1.0f;
            v.color[2] = 1.0f;
            v.color[3] = 1.0f;
            outVerts.push_back(v);
        }
    }

    const int ringVerts = slices + 1;
    for (int s = 0; s < stacks; s++)
    {
        for (int t = 0; t < slices; t++)
        {
            WORD a = static_cast<WORD>( s      * ringVerts + t);
            WORD b = static_cast<WORD>( s      * ringVerts + t + 1);
            WORD c = static_cast<WORD>((s + 1) * ringVerts + t);
            WORD d = static_cast<WORD>((s + 1) * ringVerts + t + 1);

            // CW при виде снаружи
            outIdx.push_back(a); outIdx.push_back(b); outIdx.push_back(d);
            outIdx.push_back(a); outIdx.push_back(d); outIdx.push_back(c);
        }
    }
}

// ===== Процедурное окружение =====
static XMFLOAT3 EvaluateSky(const XMFLOAT3& dir)
{
    XMFLOAT3 zenith (0.25f, 0.45f, 0.92f);
    XMFLOAT3 horizon(0.62f, 0.72f, 0.85f);
    XMFLOAT3 nadir  (0.08f, 0.07f, 0.06f);

    XMFLOAT3 col;
    if (dir.y >= 0.0f)
    {
        float t = powf(dir.y, 0.5f);
        col.x = horizon.x * (1 - t) + zenith.x * t;
        col.y = horizon.y * (1 - t) + zenith.y * t;
        col.z = horizon.z * (1 - t) + zenith.z * t;
    }
    else
    {
        float t = powf(-dir.y, 0.6f);
        col.x = horizon.x * (1 - t) + nadir.x * t;
        col.y = horizon.y * (1 - t) + nadir.y * t;
        col.z = horizon.z * (1 - t) + nadir.z * t;
    }

    // Область вроде солнца
    XMFLOAT3 sun{ 0.55f, 0.6f, 0.25f };
    float sl = sqrtf(sun.x * sun.x + sun.y * sun.y + sun.z * sun.z);
    sun.x /= sl; sun.y /= sl; sun.z /= sl;

    float cs = dir.x * sun.x + dir.y * sun.y + dir.z * sun.z;
    if (cs < 0) cs = 0;
    float halo = powf(cs, 128.0f);

    col.x = (std::min)(1.0f, col.x + halo * 1.4f);
    col.y = (std::min)(1.0f, col.y + halo * 1.35f);
    col.z = (std::min)(1.0f, col.z + halo * 1.15f);

    return col;
}

static UINT PackRGBA8(const XMFLOAT3& c)
{
    UINT r = static_cast<UINT>((std::min)(1.0f, (std::max)(0.0f, c.x)) * 255.0f);
    UINT g = static_cast<UINT>((std::min)(1.0f, (std::max)(0.0f, c.y)) * 255.0f);
    UINT b = static_cast<UINT>((std::min)(1.0f, (std::max)(0.0f, c.z)) * 255.0f);
    return r | (g << 8) | (b << 16) | (0xFFu << 24);
}

// Маппинг координат грани cubemap → направление
static XMFLOAT3 CubeFaceDir(int face, float u, float v)
{
    switch (face)
    {
        case 0: return XMFLOAT3( 1.0f, -v, -u); // +X
        case 1: return XMFLOAT3(-1.0f, -v,  u); // -X
        case 2: return XMFLOAT3( u,  1.0f,  v); // +Y
        case 3: return XMFLOAT3( u, -1.0f, -v); // -Y
        case 4: return XMFLOAT3( u, -v,  1.0f); // +Z
        case 5: return XMFLOAT3(-u, -v, -1.0f); // -Z
    }
    return XMFLOAT3(0, 0, 0);
}

// ===== Парсер Radiance .hdr (RGBE) =====
// Поддерживает RLE и uncompressed scanline'ы, ориентацию -Y +X (наиболее частая).
static bool LoadRadianceHDR(const char* path,
                            std::vector<float>& outRGBA,  // R32G32B32A32_FLOAT
                            int& outW, int& outH)
{
    FILE* fp = nullptr;
    if (fopen_s(&fp, path, "rb") != 0 || !fp) return false;

    auto readLine = [&](char* buf, int n) -> bool {
        int i = 0;
        int c;
        while (i < n - 1 && (c = fgetc(fp)) != EOF)
        {
            buf[i++] = static_cast<char>(c);
            if (c == '\n') break;
        }
        buf[i] = 0;
        return i > 0;
    };

    char line[256];
    if (!readLine(line, sizeof(line)) || strncmp(line, "#?", 2) != 0)
    {
        fclose(fp); return false;
    }

    // Пропускаем заголовки до пустой строки
    while (readLine(line, sizeof(line)))
    {
        if (line[0] == '\n' || line[0] == 0) break;
    }

    // Размер: ожидаем "-Y <h> +X <w>"
    if (!readLine(line, sizeof(line))) { fclose(fp); return false; }
    int w = 0, h = 0;
    bool flipY = false;
    {
        char a[8] = {}, b[8] = {};
        int n = sscanf_s(line, "%7s %d %7s %d",
                         a, (unsigned)_countof(a), &h,
                         b, (unsigned)_countof(b), &w);
        if (n != 4) { fclose(fp); return false; }
        // -Y → сверху вниз (стандарт), +Y → снизу вверх
        if (a[0] == '+' && a[1] == 'Y') flipY = true;
    }

    if (w <= 0 || h <= 0 || w > 16384 || h > 16384) { fclose(fp); return false; }

    outW = w; outH = h;
    outRGBA.assign(static_cast<size_t>(w) * h * 4, 0.0f);

    std::vector<unsigned char> scan(static_cast<size_t>(w) * 4);

    auto decodeRGBEScanline = [&](int y) -> bool
    {
        if (w < 8 || w > 0x7fff)
        {
            // Uncompressed
            if (fread(scan.data(), 1, scan.size(), fp) != scan.size()) return false;
            return true;
        }

        unsigned char hdr[4];
        if (fread(hdr, 1, 4, fp) != 4) return false;

        bool newRLE = (hdr[0] == 2 && hdr[1] == 2 && (hdr[2] & 0x80) == 0);
        int  hdrWidth = ((int)hdr[2] << 8) | hdr[3];

        if (!newRLE || hdrWidth != w)
        {
            // Старый формат: первый пиксель уже прочитан
            scan[0] = hdr[0]; scan[1] = hdr[1]; scan[2] = hdr[2]; scan[3] = hdr[3];
            size_t rest = static_cast<size_t>(w - 1) * 4;
            if (fread(scan.data() + 4, 1, rest, fp) != rest) return false;
            return true;
        }

        // Новый RLE: каждый канал отдельно
        for (int ch = 0; ch < 4; ++ch)
        {
            int x = 0;
            while (x < w)
            {
                unsigned char c;
                if (fread(&c, 1, 1, fp) != 1) return false;

                if (c > 128)
                {
                    int run = c - 128;
                    unsigned char val;
                    if (fread(&val, 1, 1, fp) != 1) return false;
                    if (x + run > w) return false;
                    for (int i = 0; i < run; ++i)
                        scan[(static_cast<size_t>(x + i)) * 4 + ch] = val;
                    x += run;
                }
                else
                {
                    int run = c;
                    if (run == 0 || x + run > w) return false;
                    for (int i = 0; i < run; ++i)
                    {
                        unsigned char v;
                        if (fread(&v, 1, 1, fp) != 1) return false;
                        scan[(static_cast<size_t>(x + i)) * 4 + ch] = v;
                    }
                    x += run;
                }
            }
        }
        return true;
    };

    for (int y = 0; y < h; ++y)
    {
        if (!decodeRGBEScanline(y)) { fclose(fp); return false; }

        int dstY = flipY ? (h - 1 - y) : y;
        float* row = outRGBA.data() + static_cast<size_t>(dstY) * w * 4;

        for (int x = 0; x < w; ++x)
        {
            unsigned char r = scan[x * 4 + 0];
            unsigned char g = scan[x * 4 + 1];
            unsigned char b = scan[x * 4 + 2];
            unsigned char e = scan[x * 4 + 3];

            float scale = (e == 0) ? 0.0f : ldexpf(1.0f, static_cast<int>(e) - 128 - 8);
            row[x * 4 + 0] = r * scale;
            row[x * 4 + 1] = g * scale;
            row[x * 4 + 2] = b * scale;
            row[x * 4 + 3] = 1.0f;
        }
    }

    fclose(fp);
    return true;
}

// CB структура для baking-проходов
struct CBFaceParams
{
    int faceIndex;
    int pad[3];
};

// CB структура для prefilter-прохода (specular IBL)
struct CBPrefilterParams
{
    int   faceIndex;
    float roughness;
    float sourceMipCount;
    float pad0;
};

Render::Render()
    : m_camPosition(0.0f, 0.0f, -14.0f)
    , m_camYaw(0.0f)
    , m_camPitch(0.0f)
    , m_sphereIndexCount(0)
    , m_displayMode(0)
    , m_iblEnabled(true)
    , m_adaptedLuminance(0.3f)
    , m_currentExposure(0.5f)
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

    // Три точечных источника света
    m_lights.resize(3);
    m_lights[0].position = XMFLOAT4( 5.0f,  4.5f, -4.0f, 1.0f);
    m_lights[0].color    = XMFLOAT4(1.0f, 0.75f, 0.55f, 20.0f);
    m_lights[1].position = XMFLOAT4(-5.0f,  4.5f, -4.0f, 1.0f);
    m_lights[1].color    = XMFLOAT4(0.55f, 0.75f, 1.0f, 20.0f);
    m_lights[2].position = XMFLOAT4( 0.0f, -5.0f, -4.0f, 1.0f);
    m_lights[2].color    = XMFLOAT4(0.9f, 0.95f, 0.9f, 20.0f);

    hr = CompileAndCreateShaders();
    if (FAILED(hr))
    {
        OutputDebugString(L"[ERROR] Не удалось скомпилировать шейдеры\n");
        return hr;
    }

    // ImGui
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

    hr = CreateBloomResources(w, h);
    if (FAILED(hr))
    {
        OutputDebugString(L"[ERROR] Не удалось создать bloom-ресурсы\n");
        return hr;
    }

    // Rasterizer states нужны раньше environment cubemap'а (baking-проходы используют m_rsNoCull)
    hr = CreateRasterizerStates();
    if (FAILED(hr))
    {
        OutputDebugString(L"[ERROR] Не удалось создать rasterizer states\n");
        return hr;
    }

    hr = CreateEnvironmentCubemap();
    if (FAILED(hr))
    {
        OutputDebugString(L"[ERROR] Не удалось создать environment cubemap\n");
        return hr;
    }

    hr = CreateIrradianceMap();
    if (FAILED(hr))
    {
        OutputDebugString(L"[ERROR] Не удалось создать irradiance map\n");
        return hr;
    }

    hr = CreatePrefilteredEnvMap();
    if (FAILED(hr))
    {
        OutputDebugString(L"[ERROR] Не удалось создать prefiltered env map\n");
        return hr;
    }

    hr = CreateBRDFIntegrationLUT();
    if (FAILED(hr))
    {
        OutputDebugString(L"[ERROR] Не удалось создать BRDF LUT\n");
        return hr;
    }

    if (SUCCEEDED(LoadGltfModel(L"models/model/model.gltf")))
    {
        if (FAILED(BuildGltfGpuResources()))
        {
            OutputDebugString(L"[WARN] Не удалось построить GPU-ресурсы GLTF — модель не будет отрисована\n");
            m_gltfLoaded = false;
        }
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
    m_envCubeTex.Reset();
    m_envCubeSRV.Reset();
    m_irradianceTex.Reset();
    m_irradianceSRV.Reset();
    m_prefilteredEnvTex.Reset();
    m_prefilteredEnvSRV.Reset();
    m_brdfLUTTex.Reset();
    m_brdfLUTSRV.Reset();
    m_equirectToCubePS.Reset();
    m_irradiancePS.Reset();
    m_prefilterEnvPS.Reset();
    m_brdfIntegrationPS.Reset();
    m_cbFace.Reset();
    m_cbPrefilter.Reset();
    m_quadVB.Reset();
    m_quadIB.Reset();
    m_quadVS.Reset();
    m_quadLayout.Reset();
    m_lumCalcPS.Reset();
    m_lumDownPS.Reset();
    m_tonemapPS.Reset();
    m_linearSampler.Reset();
    m_cbTonemap.Reset();
    m_cbGltfMaterial.Reset();
    m_bloomTexA.Reset();
    m_bloomRTVA.Reset();
    m_bloomSRVA.Reset();
    m_bloomTexB.Reset();
    m_bloomRTVB.Reset();
    m_bloomSRVB.Reset();
    m_bloomExtractPS.Reset();
    m_bloomBlurPS.Reset();
    m_cbBloom.Reset();
    m_gltfVS.Reset();
    m_gltfPS.Reset();
    m_gltfLayout.Reset();
    m_gltfMeshes.clear();
    m_gltfTextures.clear();
    m_gltfScene = {};
    m_gltfLoaded = false;
    m_rsDefault.Reset();
    m_rsFrontCull.Reset();
    m_rsNoCull.Reset();

    if (m_deviceCtx)
        m_deviceCtx->ClearState();
}

// ========== Инициализация устройства ==========

HRESULT Render::InitDeviceAndSwapChain(HWND hWnd)
{
    ComPtr<IDXGIFactory> dxgiFactory;
    HRESULT hr = CreateDXGIFactory(__uuidof(IDXGIFactory), &dxgiFactory);
    if (FAILED(hr))
    {
        OutputDebugString(L"[ERROR] CreateDXGIFactory не удался\n");
        return hr;
    }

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

    m_deviceCtx->OMSetRenderTargets(1, m_backBufferRTV.GetAddressOf(), m_depthDSV.Get());

    D3D11_VIEWPORT viewport = {};
    viewport.Width = static_cast<float>(width);
    viewport.Height = static_cast<float>(height);
    viewport.MinDepth = 0.0f;
    viewport.MaxDepth = 1.0f;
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

    auto buildLevel = [&](UINT lw, UINT lh) -> HRESULT {
        LuminanceLevel level;
        level.width = lw;
        level.height = lh;

        D3D11_TEXTURE2D_DESC desc = {};
        desc.Width = lw;
        desc.Height = lh;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R32_FLOAT;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

        HRESULT hr = m_d3dDevice->CreateTexture2D(&desc, nullptr, &level.texture);
        if (FAILED(hr)) return hr;
        hr = m_d3dDevice->CreateRenderTargetView(level.texture.Get(), nullptr, &level.rtv);
        if (FAILED(hr)) return hr;
        hr = m_d3dDevice->CreateShaderResourceView(level.texture.Get(), nullptr, &level.srv);
        if (FAILED(hr)) return hr;

        m_lumChain.push_back(std::move(level));
        return S_OK;
    };

    HRESULT hr = buildLevel(w, h);
    if (FAILED(hr)) return hr;

    while (w > 1 || h > 1)
    {
        w = (std::max)(1u, w / 2);
        h = (std::max)(1u, h / 2);
        hr = buildLevel(w, h);
        if (FAILED(hr)) return hr;
    }

    // Staging 1x1 для чтения результата на CPU
    D3D11_TEXTURE2D_DESC stagingDesc = {};
    stagingDesc.Width = 1;
    stagingDesc.Height = 1;
    stagingDesc.MipLevels = 1;
    stagingDesc.ArraySize = 1;
    stagingDesc.Format = DXGI_FORMAT_R32_FLOAT;
    stagingDesc.SampleDesc.Count = 1;
    stagingDesc.Usage = D3D11_USAGE_STAGING;
    stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

    return m_d3dDevice->CreateTexture2D(&stagingDesc, nullptr, &m_lumStaging);
}

// ========== Bloom (separable Gaussian) ==========

HRESULT Render::CreateBloomResources(UINT width, UINT height)
{
    m_bloomTexA.Reset(); m_bloomRTVA.Reset(); m_bloomSRVA.Reset();
    m_bloomTexB.Reset(); m_bloomRTVB.Reset(); m_bloomSRVB.Reset();

    m_bloomWidth  = (std::max)(1u, width  / 2);
    m_bloomHeight = (std::max)(1u, height / 2);

    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = m_bloomWidth;
    desc.Height = m_bloomHeight;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

    auto buildTarget = [&](ComPtr<ID3D11Texture2D>& tex,
                           ComPtr<ID3D11RenderTargetView>& rtv,
                           ComPtr<ID3D11ShaderResourceView>& srv) -> HRESULT {
        HRESULT hr = m_d3dDevice->CreateTexture2D(&desc, nullptr, &tex);
        if (FAILED(hr)) return hr;
        hr = m_d3dDevice->CreateRenderTargetView(tex.Get(), nullptr, &rtv);
        if (FAILED(hr)) return hr;
        return m_d3dDevice->CreateShaderResourceView(tex.Get(), nullptr, &srv);
    };

    HRESULT hr = buildTarget(m_bloomTexA, m_bloomRTVA, m_bloomSRVA);
    if (FAILED(hr)) return hr;
    return buildTarget(m_bloomTexB, m_bloomRTVB, m_bloomSRVB);
}

void Render::ApplyBloom()
{
    if (!m_bloomEnabled || !m_bloomExtractPS || !m_bloomBlurPS ||
        !m_bloomRTVA || !m_bloomRTVB || !m_hdrSRV)
        return;

    if (m_debugAnnotation) m_debugAnnotation->BeginEvent(L"Bloom");

    D3D11_VIEWPORT prevVP = {};
    UINT numVP = 1;
    m_deviceCtx->RSGetViewports(&numVP, &prevVP);

    D3D11_VIEWPORT vp = {};
    vp.Width = static_cast<float>(m_bloomWidth);
    vp.Height = static_cast<float>(m_bloomHeight);
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    m_deviceCtx->RSSetViewports(1, &vp);

    m_deviceCtx->RSSetState(m_rsNoCull.Get());
    m_deviceCtx->VSSetShader(m_quadVS.Get(), nullptr, 0);
    m_deviceCtx->IASetInputLayout(m_quadLayout.Get());
    m_deviceCtx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    UINT stride = sizeof(QuadVertex), offset = 0;
    m_deviceCtx->IASetVertexBuffers(0, 1, m_quadVB.GetAddressOf(), &stride, &offset);
    m_deviceCtx->IASetIndexBuffer(m_quadIB.Get(), DXGI_FORMAT_R16_UINT, 0);
    m_deviceCtx->PSSetSamplers(0, 1, m_linearSampler.GetAddressOf());
    m_deviceCtx->PSSetConstantBuffers(0, 1, m_cbBloom.GetAddressOf());

    const float clr[4] = { 0, 0, 0, 0 };
    ID3D11ShaderResourceView* nullSRV = nullptr;

    XMFLOAT4 texelAndParams(
        m_bloomThreshold,
        m_bloomIntensity,
        (1.0f / static_cast<float>(m_bloomWidth))  * m_bloomBlurScale,
        (1.0f / static_cast<float>(m_bloomHeight)) * m_bloomBlurScale);

    auto writeBloomCB = [&](XMFLOAT4 dir) {
        D3D11_MAPPED_SUBRESOURCE mapped;
        if (SUCCEEDED(m_deviceCtx->Map(m_cbBloom.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
        {
            CBBloomParams* cb = static_cast<CBBloomParams*>(mapped.pData);
            cb->thresholdAndTexel = texelAndParams;
            cb->blurDir = dir;
            m_deviceCtx->Unmap(m_cbBloom.Get(), 0);
        }
    };

    // 1) Extract: HDR → A
    writeBloomCB(XMFLOAT4(1, 0, 0, 0));
    m_deviceCtx->OMSetRenderTargets(1, m_bloomRTVA.GetAddressOf(), nullptr);
    m_deviceCtx->ClearRenderTargetView(m_bloomRTVA.Get(), clr);
    m_deviceCtx->PSSetShader(m_bloomExtractPS.Get(), nullptr, 0);
    m_deviceCtx->PSSetShaderResources(0, 1, m_hdrSRV.GetAddressOf());
    m_deviceCtx->DrawIndexed(6, 0, 0);
    m_deviceCtx->PSSetShaderResources(0, 1, &nullSRV);

    // 2) H-blur: A → B
    writeBloomCB(XMFLOAT4(1, 0, 0, 0));
    m_deviceCtx->OMSetRenderTargets(1, m_bloomRTVB.GetAddressOf(), nullptr);
    m_deviceCtx->ClearRenderTargetView(m_bloomRTVB.Get(), clr);
    m_deviceCtx->PSSetShader(m_bloomBlurPS.Get(), nullptr, 0);
    m_deviceCtx->PSSetShaderResources(0, 1, m_bloomSRVA.GetAddressOf());
    m_deviceCtx->DrawIndexed(6, 0, 0);
    m_deviceCtx->PSSetShaderResources(0, 1, &nullSRV);

    // 3) V-blur: B → A
    writeBloomCB(XMFLOAT4(0, 1, 0, 0));
    m_deviceCtx->OMSetRenderTargets(1, m_bloomRTVA.GetAddressOf(), nullptr);
    m_deviceCtx->ClearRenderTargetView(m_bloomRTVA.Get(), clr);
    m_deviceCtx->PSSetShader(m_bloomBlurPS.Get(), nullptr, 0);
    m_deviceCtx->PSSetShaderResources(0, 1, m_bloomSRVB.GetAddressOf());
    m_deviceCtx->DrawIndexed(6, 0, 0);
    m_deviceCtx->PSSetShaderResources(0, 1, &nullSRV);

    m_deviceCtx->RSSetViewports(1, &prevVP);
    m_deviceCtx->RSSetState(m_rsDefault.Get());

    if (m_debugAnnotation) m_debugAnnotation->EndEvent();
}

// ========== Environment cubemap (HDR) ==========

HRESULT Render::CreateEnvironmentCubemap()
{
    // Cubemap в HDR-формате с мип-цепочкой (для specular IBL по roughness)
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width  = ENV_CUBE_SIZE;
    desc.Height = ENV_CUBE_SIZE;
    desc.MipLevels = 0;            // авто-кол-во мипов
    desc.ArraySize = 6;
    desc.Format    = DXGI_FORMAT_R16G16B16A16_FLOAT;
    desc.SampleDesc.Count = 1;
    desc.Usage     = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    desc.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE | D3D11_RESOURCE_MISC_GENERATE_MIPS;

    HRESULT hr = m_d3dDevice->CreateTexture2D(&desc, nullptr, &m_envCubeTex);
    if (FAILED(hr)) return hr;

    D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
    srvDesc.Format = desc.Format;
    srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE;
    srvDesc.TextureCube.MostDetailedMip = 0;
    srvDesc.TextureCube.MipLevels = static_cast<UINT>(-1);

    hr = m_d3dDevice->CreateShaderResourceView(m_envCubeTex.Get(), &srvDesc, &m_envCubeSRV);
    if (FAILED(hr)) return hr;

    // CB для baking-проходов (передача face index)
    if (!m_cbFace)
    {
        D3D11_BUFFER_DESC cbDesc = {};
        cbDesc.ByteWidth = sizeof(CBFaceParams);
        cbDesc.Usage = D3D11_USAGE_DYNAMIC;
        cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        cbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        hr = m_d3dDevice->CreateBuffer(&cbDesc, nullptr, &m_cbFace);
        if (FAILED(hr)) return hr;
    }

    // Пытаемся загрузить HDRI; если не получилось — fallback на процедурное окружение.
    ComPtr<ID3D11ShaderResourceView> equirectSRV;
    if (LoadHDRIEquirect("environment.hdr", equirectSRV))
    {
        OutputDebugString(L"[INFO] Загружен HDRI 'environment.hdr', выполняется конвертация в cubemap...\n");
        hr = BakeEquirectToCubemap(equirectSRV.Get());
        if (FAILED(hr))
        {
            OutputDebugString(L"[WARN] BakeEquirectToCubemap не удалось, используем процедурное окружение\n");
            hr = FillCubemapProcedural();
        }
    }
    else
    {
        OutputDebugString(L"[INFO] 'environment.hdr' не найден — используется процедурное окружение\n");
        hr = FillCubemapProcedural();
    }
    if (FAILED(hr)) return hr;

    // Строим мип-цепочку для specular IBL по roughness
    m_deviceCtx->GenerateMips(m_envCubeSRV.Get());

    return S_OK;
}

// Заполнение cubemap процедурной "небесной" функцией (формат R16G16B16A16_FLOAT)
HRESULT Render::FillCubemapProcedural()
{
    const UINT size = ENV_CUBE_SIZE;
    D3D11_TEXTURE2D_DESC actualDesc;
    m_envCubeTex->GetDesc(&actualDesc);

    std::vector<uint16_t> pixels(size * size * 4); // half-float 4 канала

    auto floatToHalf = [](float f) -> uint16_t {
        union { float f; uint32_t u; } v; v.f = f;
        uint32_t b = v.u + 0x00001000u;
        uint32_t e = (b & 0x7F800000u) >> 23;
        uint32_t m =  b & 0x007FFFFFu;
        uint16_t s = static_cast<uint16_t>((b & 0x80000000u) >> 16);
        if (e < 113)                 return s;
        if (e < 142) {
            uint16_t out = s | static_cast<uint16_t>(((e - 112) << 10) | (m >> 13));
            return out;
        }
        if (e < 255) return s | 0x7C00; // overflow → inf
        return s | 0x7C00 | static_cast<uint16_t>(m >> 13);
    };

    for (int face = 0; face < 6; ++face)
    {
        for (UINT y = 0; y < size; ++y)
        {
            for (UINT x = 0; x < size; ++x)
            {
                float u = (2.0f * (static_cast<float>(x) + 0.5f) / static_cast<float>(size)) - 1.0f;
                float v = (2.0f * (static_cast<float>(y) + 0.5f) / static_cast<float>(size)) - 1.0f;

                XMFLOAT3 dir = CubeFaceDir(face, u, v);
                float len = sqrtf(dir.x * dir.x + dir.y * dir.y + dir.z * dir.z);
                dir.x /= len; dir.y /= len; dir.z /= len;

                XMFLOAT3 col = EvaluateSky(dir);
                size_t idx = (static_cast<size_t>(y) * size + x) * 4;
                pixels[idx + 0] = floatToHalf(col.x);
                pixels[idx + 1] = floatToHalf(col.y);
                pixels[idx + 2] = floatToHalf(col.z);
                pixels[idx + 3] = floatToHalf(1.0f);
            }
        }

        UINT sub = D3D11CalcSubresource(0, face, actualDesc.MipLevels);
        m_deviceCtx->UpdateSubresource(m_envCubeTex.Get(), sub, nullptr,
                                       pixels.data(), size * 4 * sizeof(uint16_t), 0);
    }
    return S_OK;
}

// Загрузка equirectangular HDRI из .hdr → R32G32B32A32_FLOAT текстура + SRV.
bool Render::LoadHDRIEquirect(const char* path, ComPtr<ID3D11ShaderResourceView>& outSRV)
{
    std::vector<float> pixels;
    int w = 0, h = 0;
    if (!LoadRadianceHDR(path, pixels, w, h))
        return false;

    D3D11_TEXTURE2D_DESC td = {};
    td.Width  = static_cast<UINT>(w);
    td.Height = static_cast<UINT>(h);
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    td.SampleDesc.Count = 1;
    td.Usage     = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    D3D11_SUBRESOURCE_DATA init = {};
    init.pSysMem = pixels.data();
    init.SysMemPitch = static_cast<UINT>(w * 4 * sizeof(float));

    ComPtr<ID3D11Texture2D> tex;
    HRESULT hr = m_d3dDevice->CreateTexture2D(&td, &init, &tex);
    if (FAILED(hr)) return false;

    hr = m_d3dDevice->CreateShaderResourceView(tex.Get(), nullptr, &outSRV);
    return SUCCEEDED(hr);
}

// Рендер equirectangular SRV в 6 граней environment cubemap (мип 0).
HRESULT Render::BakeEquirectToCubemap(ID3D11ShaderResourceView* equirectSRV)
{
    if (!m_equirectToCubePS) return E_FAIL;

    if (m_debugAnnotation) m_debugAnnotation->BeginEvent(L"Bake Equirect->Cube");

    // Сохраняем текущие RT
    ComPtr<ID3D11RenderTargetView> prevRTV;
    ComPtr<ID3D11DepthStencilView> prevDSV;
    m_deviceCtx->OMGetRenderTargets(1, &prevRTV, &prevDSV);

    D3D11_VIEWPORT savedVP = {};
    UINT numVP = 1;
    m_deviceCtx->RSGetViewports(&numVP, &savedVP);

    // Состояния пайплайна
    m_deviceCtx->RSSetState(m_rsNoCull.Get());
    m_deviceCtx->VSSetShader(m_quadVS.Get(), nullptr, 0);
    m_deviceCtx->PSSetShader(m_equirectToCubePS.Get(), nullptr, 0);
    m_deviceCtx->PSSetShaderResources(0, 1, &equirectSRV);
    m_deviceCtx->PSSetSamplers(0, 1, m_linearSampler.GetAddressOf());
    m_deviceCtx->PSSetConstantBuffers(0, 1, m_cbFace.GetAddressOf());

    UINT stride = sizeof(QuadVertex);
    UINT offset = 0;
    m_deviceCtx->IASetVertexBuffers(0, 1, m_quadVB.GetAddressOf(), &stride, &offset);
    m_deviceCtx->IASetIndexBuffer(m_quadIB.Get(), DXGI_FORMAT_R16_UINT, 0);
    m_deviceCtx->IASetInputLayout(m_quadLayout.Get());
    m_deviceCtx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    D3D11_VIEWPORT vp = {};
    vp.Width  = static_cast<float>(ENV_CUBE_SIZE);
    vp.Height = static_cast<float>(ENV_CUBE_SIZE);
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    m_deviceCtx->RSSetViewports(1, &vp);

    D3D11_TEXTURE2D_DESC envDesc;
    m_envCubeTex->GetDesc(&envDesc);

    for (int face = 0; face < 6; ++face)
    {
        D3D11_RENDER_TARGET_VIEW_DESC rtvDesc = {};
        rtvDesc.Format = envDesc.Format;
        rtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DARRAY;
        rtvDesc.Texture2DArray.MipSlice = 0;
        rtvDesc.Texture2DArray.FirstArraySlice = face;
        rtvDesc.Texture2DArray.ArraySize = 1;

        ComPtr<ID3D11RenderTargetView> faceRTV;
        HRESULT hr = m_d3dDevice->CreateRenderTargetView(m_envCubeTex.Get(), &rtvDesc, &faceRTV);
        if (FAILED(hr)) { if (m_debugAnnotation) m_debugAnnotation->EndEvent(); return hr; }

        // Обновляем face index
        D3D11_MAPPED_SUBRESOURCE mapped;
        if (SUCCEEDED(m_deviceCtx->Map(m_cbFace.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
        {
            CBFaceParams* cb = static_cast<CBFaceParams*>(mapped.pData);
            cb->faceIndex = face;
            cb->pad[0] = cb->pad[1] = cb->pad[2] = 0;
            m_deviceCtx->Unmap(m_cbFace.Get(), 0);
        }

        m_deviceCtx->OMSetRenderTargets(1, faceRTV.GetAddressOf(), nullptr);
        m_deviceCtx->DrawIndexed(6, 0, 0);
    }

    // Снимаем SRV/RTV, чтобы не было конфликтов при последующем GenerateMips
    ID3D11ShaderResourceView* nullSRV = nullptr;
    m_deviceCtx->PSSetShaderResources(0, 1, &nullSRV);
    m_deviceCtx->OMSetRenderTargets(1, prevRTV.GetAddressOf(), prevDSV.Get());
    m_deviceCtx->RSSetViewports(1, &savedVP);
    m_deviceCtx->RSSetState(m_rsDefault.Get());

    if (m_debugAnnotation) m_debugAnnotation->EndEvent();
    return S_OK;
}

// ========== Irradiance map ==========

HRESULT Render::CreateIrradianceMap()
{
    if (!m_irradiancePS) return E_FAIL;
    if (!m_envCubeSRV)   return E_FAIL;

    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width  = IRRADIANCE_CUBE_SIZE;
    desc.Height = IRRADIANCE_CUBE_SIZE;
    desc.MipLevels = 1;
    desc.ArraySize = 6;
    desc.Format    = DXGI_FORMAT_R16G16B16A16_FLOAT;
    desc.SampleDesc.Count = 1;
    desc.Usage     = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    desc.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE;

    HRESULT hr = m_d3dDevice->CreateTexture2D(&desc, nullptr, &m_irradianceTex);
    if (FAILED(hr)) return hr;

    D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
    srvDesc.Format = desc.Format;
    srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE;
    srvDesc.TextureCube.MostDetailedMip = 0;
    srvDesc.TextureCube.MipLevels = 1;
    hr = m_d3dDevice->CreateShaderResourceView(m_irradianceTex.Get(), &srvDesc, &m_irradianceSRV);
    if (FAILED(hr)) return hr;

    if (m_debugAnnotation) m_debugAnnotation->BeginEvent(L"Bake Irradiance");

    ComPtr<ID3D11RenderTargetView> prevRTV;
    ComPtr<ID3D11DepthStencilView> prevDSV;
    m_deviceCtx->OMGetRenderTargets(1, &prevRTV, &prevDSV);

    D3D11_VIEWPORT savedVP = {};
    UINT numVP = 1;
    m_deviceCtx->RSGetViewports(&numVP, &savedVP);

    m_deviceCtx->RSSetState(m_rsNoCull.Get());
    m_deviceCtx->VSSetShader(m_quadVS.Get(), nullptr, 0);
    m_deviceCtx->PSSetShader(m_irradiancePS.Get(), nullptr, 0);
    m_deviceCtx->PSSetShaderResources(0, 1, m_envCubeSRV.GetAddressOf());
    m_deviceCtx->PSSetSamplers(0, 1, m_linearSampler.GetAddressOf());
    m_deviceCtx->PSSetConstantBuffers(0, 1, m_cbFace.GetAddressOf());

    UINT stride = sizeof(QuadVertex);
    UINT offset = 0;
    m_deviceCtx->IASetVertexBuffers(0, 1, m_quadVB.GetAddressOf(), &stride, &offset);
    m_deviceCtx->IASetIndexBuffer(m_quadIB.Get(), DXGI_FORMAT_R16_UINT, 0);
    m_deviceCtx->IASetInputLayout(m_quadLayout.Get());
    m_deviceCtx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    D3D11_VIEWPORT vp = {};
    vp.Width  = static_cast<float>(IRRADIANCE_CUBE_SIZE);
    vp.Height = static_cast<float>(IRRADIANCE_CUBE_SIZE);
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    m_deviceCtx->RSSetViewports(1, &vp);

    for (int face = 0; face < 6; ++face)
    {
        D3D11_RENDER_TARGET_VIEW_DESC rtvDesc = {};
        rtvDesc.Format = desc.Format;
        rtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DARRAY;
        rtvDesc.Texture2DArray.MipSlice = 0;
        rtvDesc.Texture2DArray.FirstArraySlice = face;
        rtvDesc.Texture2DArray.ArraySize = 1;

        ComPtr<ID3D11RenderTargetView> faceRTV;
        hr = m_d3dDevice->CreateRenderTargetView(m_irradianceTex.Get(), &rtvDesc, &faceRTV);
        if (FAILED(hr)) { if (m_debugAnnotation) m_debugAnnotation->EndEvent(); return hr; }

        D3D11_MAPPED_SUBRESOURCE mapped;
        if (SUCCEEDED(m_deviceCtx->Map(m_cbFace.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
        {
            CBFaceParams* cb = static_cast<CBFaceParams*>(mapped.pData);
            cb->faceIndex = face;
            cb->pad[0] = cb->pad[1] = cb->pad[2] = 0;
            m_deviceCtx->Unmap(m_cbFace.Get(), 0);
        }

        m_deviceCtx->OMSetRenderTargets(1, faceRTV.GetAddressOf(), nullptr);
        m_deviceCtx->DrawIndexed(6, 0, 0);
    }

    ID3D11ShaderResourceView* nullSRV = nullptr;
    m_deviceCtx->PSSetShaderResources(0, 1, &nullSRV);
    m_deviceCtx->OMSetRenderTargets(1, prevRTV.GetAddressOf(), prevDSV.Get());
    m_deviceCtx->RSSetViewports(1, &savedVP);
    m_deviceCtx->RSSetState(m_rsDefault.Get());

    if (m_debugAnnotation) m_debugAnnotation->EndEvent();
    return S_OK;
}

// ========== Prefiltered environment cubemap (specular IBL) ==========

HRESULT Render::CreatePrefilteredEnvMap()
{
    if (!m_prefilterEnvPS) return E_FAIL;
    if (!m_envCubeSRV)     return E_FAIL;

    // Cubemap с явной mip-цепочкой: на каждом мипе свой уровень roughness
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width  = PREFILTER_CUBE_SIZE;
    desc.Height = PREFILTER_CUBE_SIZE;
    desc.MipLevels = PREFILTER_MIP_LEVELS;
    desc.ArraySize = 6;
    desc.Format    = DXGI_FORMAT_R16G16B16A16_FLOAT;
    desc.SampleDesc.Count = 1;
    desc.Usage     = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    desc.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE;

    HRESULT hr = m_d3dDevice->CreateTexture2D(&desc, nullptr, &m_prefilteredEnvTex);
    if (FAILED(hr)) return hr;

    D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
    srvDesc.Format = desc.Format;
    srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE;
    srvDesc.TextureCube.MostDetailedMip = 0;
    srvDesc.TextureCube.MipLevels = PREFILTER_MIP_LEVELS;
    hr = m_d3dDevice->CreateShaderResourceView(m_prefilteredEnvTex.Get(), &srvDesc, &m_prefilteredEnvSRV);
    if (FAILED(hr)) return hr;

    // Кол-во мипов исходного env (для выбора мипа в шейдере по pdf)
    D3D11_TEXTURE2D_DESC envDesc;
    m_envCubeTex->GetDesc(&envDesc);
    float sourceMipCount = static_cast<float>(envDesc.MipLevels);

    if (m_debugAnnotation) m_debugAnnotation->BeginEvent(L"Bake Prefiltered Env");

    ComPtr<ID3D11RenderTargetView> prevRTV;
    ComPtr<ID3D11DepthStencilView> prevDSV;
    m_deviceCtx->OMGetRenderTargets(1, &prevRTV, &prevDSV);

    D3D11_VIEWPORT savedVP = {};
    UINT numVP = 1;
    m_deviceCtx->RSGetViewports(&numVP, &savedVP);

    m_deviceCtx->RSSetState(m_rsNoCull.Get());
    m_deviceCtx->VSSetShader(m_quadVS.Get(), nullptr, 0);
    m_deviceCtx->PSSetShader(m_prefilterEnvPS.Get(), nullptr, 0);
    m_deviceCtx->PSSetShaderResources(0, 1, m_envCubeSRV.GetAddressOf());
    m_deviceCtx->PSSetSamplers(0, 1, m_linearSampler.GetAddressOf());
    m_deviceCtx->PSSetConstantBuffers(0, 1, m_cbPrefilter.GetAddressOf());

    UINT stride = sizeof(QuadVertex);
    UINT offset = 0;
    m_deviceCtx->IASetVertexBuffers(0, 1, m_quadVB.GetAddressOf(), &stride, &offset);
    m_deviceCtx->IASetIndexBuffer(m_quadIB.Get(), DXGI_FORMAT_R16_UINT, 0);
    m_deviceCtx->IASetInputLayout(m_quadLayout.Get());
    m_deviceCtx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    for (UINT mip = 0; mip < PREFILTER_MIP_LEVELS; ++mip)
    {
        UINT mipSize = (std::max)(1u, PREFILTER_CUBE_SIZE >> mip);

        D3D11_VIEWPORT vp = {};
        vp.Width  = static_cast<float>(mipSize);
        vp.Height = static_cast<float>(mipSize);
        vp.MinDepth = 0.0f;
        vp.MaxDepth = 1.0f;
        m_deviceCtx->RSSetViewports(1, &vp);

        float mipRoughness = static_cast<float>(mip) / static_cast<float>(PREFILTER_MIP_LEVELS - 1);

        for (int face = 0; face < 6; ++face)
        {
            D3D11_RENDER_TARGET_VIEW_DESC rtvDesc = {};
            rtvDesc.Format = desc.Format;
            rtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DARRAY;
            rtvDesc.Texture2DArray.MipSlice = mip;
            rtvDesc.Texture2DArray.FirstArraySlice = face;
            rtvDesc.Texture2DArray.ArraySize = 1;

            ComPtr<ID3D11RenderTargetView> faceRTV;
            hr = m_d3dDevice->CreateRenderTargetView(m_prefilteredEnvTex.Get(), &rtvDesc, &faceRTV);
            if (FAILED(hr)) { if (m_debugAnnotation) m_debugAnnotation->EndEvent(); return hr; }

            D3D11_MAPPED_SUBRESOURCE mapped;
            if (SUCCEEDED(m_deviceCtx->Map(m_cbPrefilter.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
            {
                CBPrefilterParams* cb = static_cast<CBPrefilterParams*>(mapped.pData);
                cb->faceIndex      = face;
                cb->roughness      = mipRoughness;
                cb->sourceMipCount = sourceMipCount;
                cb->pad0           = 0.0f;
                m_deviceCtx->Unmap(m_cbPrefilter.Get(), 0);
            }

            m_deviceCtx->OMSetRenderTargets(1, faceRTV.GetAddressOf(), nullptr);
            m_deviceCtx->DrawIndexed(6, 0, 0);
        }
    }

    ID3D11ShaderResourceView* nullSRV = nullptr;
    m_deviceCtx->PSSetShaderResources(0, 1, &nullSRV);
    m_deviceCtx->OMSetRenderTargets(1, prevRTV.GetAddressOf(), prevDSV.Get());
    m_deviceCtx->RSSetViewports(1, &savedVP);
    m_deviceCtx->RSSetState(m_rsDefault.Get());

    if (m_debugAnnotation) m_debugAnnotation->EndEvent();
    return S_OK;
}

// ========== BRDF integration LUT (split-sum specular IBL) ==========

HRESULT Render::CreateBRDFIntegrationLUT()
{
    if (!m_brdfIntegrationPS) return E_FAIL;

    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width  = BRDF_LUT_SIZE;
    desc.Height = BRDF_LUT_SIZE;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format    = DXGI_FORMAT_R16G16_FLOAT;
    desc.SampleDesc.Count = 1;
    desc.Usage     = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;

    HRESULT hr = m_d3dDevice->CreateTexture2D(&desc, nullptr, &m_brdfLUTTex);
    if (FAILED(hr)) return hr;

    hr = m_d3dDevice->CreateShaderResourceView(m_brdfLUTTex.Get(), nullptr, &m_brdfLUTSRV);
    if (FAILED(hr)) return hr;

    ComPtr<ID3D11RenderTargetView> brdfRTV;
    hr = m_d3dDevice->CreateRenderTargetView(m_brdfLUTTex.Get(), nullptr, &brdfRTV);
    if (FAILED(hr)) return hr;

    if (m_debugAnnotation) m_debugAnnotation->BeginEvent(L"Bake BRDF LUT");

    ComPtr<ID3D11RenderTargetView> prevRTV;
    ComPtr<ID3D11DepthStencilView> prevDSV;
    m_deviceCtx->OMGetRenderTargets(1, &prevRTV, &prevDSV);

    D3D11_VIEWPORT savedVP = {};
    UINT numVP = 1;
    m_deviceCtx->RSGetViewports(&numVP, &savedVP);

    m_deviceCtx->RSSetState(m_rsNoCull.Get());
    m_deviceCtx->VSSetShader(m_quadVS.Get(), nullptr, 0);
    m_deviceCtx->PSSetShader(m_brdfIntegrationPS.Get(), nullptr, 0);

    UINT stride = sizeof(QuadVertex);
    UINT offset = 0;
    m_deviceCtx->IASetVertexBuffers(0, 1, m_quadVB.GetAddressOf(), &stride, &offset);
    m_deviceCtx->IASetIndexBuffer(m_quadIB.Get(), DXGI_FORMAT_R16_UINT, 0);
    m_deviceCtx->IASetInputLayout(m_quadLayout.Get());
    m_deviceCtx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    D3D11_VIEWPORT vp = {};
    vp.Width  = static_cast<float>(BRDF_LUT_SIZE);
    vp.Height = static_cast<float>(BRDF_LUT_SIZE);
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    m_deviceCtx->RSSetViewports(1, &vp);

    m_deviceCtx->OMSetRenderTargets(1, brdfRTV.GetAddressOf(), nullptr);
    m_deviceCtx->DrawIndexed(6, 0, 0);

    m_deviceCtx->OMSetRenderTargets(1, prevRTV.GetAddressOf(), prevDSV.Get());
    m_deviceCtx->RSSetViewports(1, &savedVP);
    m_deviceCtx->RSSetState(m_rsDefault.Get());

    if (m_debugAnnotation) m_debugAnnotation->EndEvent();
    return S_OK;
}

HRESULT Render::CreateRasterizerStates()
{
    D3D11_RASTERIZER_DESC rsDesc = {};
    rsDesc.FillMode = D3D11_FILL_SOLID;
    rsDesc.CullMode = D3D11_CULL_BACK;
    rsDesc.FrontCounterClockwise = FALSE;
    rsDesc.DepthClipEnable = TRUE;
    HRESULT hr = m_d3dDevice->CreateRasterizerState(&rsDesc, &m_rsDefault);
    if (FAILED(hr)) return hr;

    rsDesc.CullMode = D3D11_CULL_FRONT;
    hr = m_d3dDevice->CreateRasterizerState(&rsDesc, &m_rsFrontCull);
    if (FAILED(hr)) return hr;

    rsDesc.CullMode = D3D11_CULL_NONE;
    hr = m_d3dDevice->CreateRasterizerState(&rsDesc, &m_rsNoCull);
    return hr;
}

// ========== Полноэкранный quad ==========

HRESULT Render::InitQuadResources()
{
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

    D3D11_INPUT_ELEMENT_DESC quadDesc[] =
    {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0,  0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,    0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 }
    };
    hr = m_d3dDevice->CreateInputLayout(quadDesc, 2, vsCode->GetBufferPointer(), vsCode->GetBufferSize(), &m_quadLayout);
    if (FAILED(hr)) return hr;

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
    ComPtr<ID3DBlob> compileErrors;

    HRESULT hr = D3DCompileFromFile(L"LuminanceCalc.ps", nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
        "main", "ps_5_0", shaderFlags, 0, &psCode, &compileErrors);
    if (FAILED(hr)) { if (compileErrors) OutputDebugStringA(static_cast<const char*>(compileErrors->GetBufferPointer())); return hr; }
    hr = m_d3dDevice->CreatePixelShader(psCode->GetBufferPointer(), psCode->GetBufferSize(), nullptr, &m_lumCalcPS);
    if (FAILED(hr)) return hr;

    hr = D3DCompileFromFile(L"LuminanceDown.ps", nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
        "main", "ps_5_0", shaderFlags, 0, &psCode, &compileErrors);
    if (FAILED(hr)) { if (compileErrors) OutputDebugStringA(static_cast<const char*>(compileErrors->GetBufferPointer())); return hr; }
    hr = m_d3dDevice->CreatePixelShader(psCode->GetBufferPointer(), psCode->GetBufferSize(), nullptr, &m_lumDownPS);
    if (FAILED(hr)) return hr;

    hr = D3DCompileFromFile(L"ToneMapping.ps", nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
        "main", "ps_5_0", shaderFlags, 0, &psCode, &compileErrors);
    if (FAILED(hr)) { if (compileErrors) OutputDebugStringA(static_cast<const char*>(compileErrors->GetBufferPointer())); return hr; }
    hr = m_d3dDevice->CreatePixelShader(psCode->GetBufferPointer(), psCode->GetBufferSize(), nullptr, &m_tonemapPS);
    if (FAILED(hr)) return hr;

    // Equirectangular HDR → cubemap face
    hr = D3DCompileFromFile(L"EquirectToCubePS.ps", nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
        "main", "ps_5_0", shaderFlags, 0, &psCode, &compileErrors);
    if (FAILED(hr)) { if (compileErrors) OutputDebugStringA(static_cast<const char*>(compileErrors->GetBufferPointer())); return hr; }
    hr = m_d3dDevice->CreatePixelShader(psCode->GetBufferPointer(), psCode->GetBufferSize(), nullptr, &m_equirectToCubePS);
    if (FAILED(hr)) return hr;

    // Свёртка cubemap → irradiance
    hr = D3DCompileFromFile(L"IrradiancePS.ps", nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
        "main", "ps_5_0", shaderFlags, 0, &psCode, &compileErrors);
    if (FAILED(hr)) { if (compileErrors) OutputDebugStringA(static_cast<const char*>(compileErrors->GetBufferPointer())); return hr; }
    hr = m_d3dDevice->CreatePixelShader(psCode->GetBufferPointer(), psCode->GetBufferSize(), nullptr, &m_irradiancePS);
    if (FAILED(hr)) return hr;

    // Prefilter env cubemap (specular IBL)
    hr = D3DCompileFromFile(L"PrefilteredEnvPS.ps", nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
        "main", "ps_5_0", shaderFlags, 0, &psCode, &compileErrors);
    if (FAILED(hr)) { if (compileErrors) OutputDebugStringA(static_cast<const char*>(compileErrors->GetBufferPointer())); return hr; }
    hr = m_d3dDevice->CreatePixelShader(psCode->GetBufferPointer(), psCode->GetBufferSize(), nullptr, &m_prefilterEnvPS);
    if (FAILED(hr)) return hr;

    // BRDF integration LUT
    hr = D3DCompileFromFile(L"BRDFIntegrationPS.ps", nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
        "main", "ps_5_0", shaderFlags, 0, &psCode, &compileErrors);
    if (FAILED(hr)) { if (compileErrors) OutputDebugStringA(static_cast<const char*>(compileErrors->GetBufferPointer())); return hr; }
    hr = m_d3dDevice->CreatePixelShader(psCode->GetBufferPointer(), psCode->GetBufferSize(), nullptr, &m_brdfIntegrationPS);
    if (FAILED(hr)) return hr;

    // Bloom extract / blur
    hr = D3DCompileFromFile(L"BloomExtract.ps", nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
        "main", "ps_5_0", shaderFlags, 0, &psCode, &compileErrors);
    if (FAILED(hr)) { if (compileErrors) OutputDebugStringA(static_cast<const char*>(compileErrors->GetBufferPointer())); return hr; }
    hr = m_d3dDevice->CreatePixelShader(psCode->GetBufferPointer(), psCode->GetBufferSize(), nullptr, &m_bloomExtractPS);
    if (FAILED(hr)) return hr;

    hr = D3DCompileFromFile(L"BloomBlur.ps", nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
        "main", "ps_5_0", shaderFlags, 0, &psCode, &compileErrors);
    if (FAILED(hr)) { if (compileErrors) OutputDebugStringA(static_cast<const char*>(compileErrors->GetBufferPointer())); return hr; }
    hr = m_d3dDevice->CreatePixelShader(psCode->GetBufferPointer(), psCode->GetBufferSize(), nullptr, &m_bloomBlurPS);
    if (FAILED(hr)) return hr;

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

    // CB для tone mapping (экспозиция + режим отображения)
    D3D11_BUFFER_DESC cbDesc = {};
    cbDesc.ByteWidth = sizeof(CBTonemap);
    cbDesc.Usage = D3D11_USAGE_DYNAMIC;
    cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    hr = m_d3dDevice->CreateBuffer(&cbDesc, nullptr, &m_cbTonemap);
    if (FAILED(hr)) return hr;

    // Начальное содержимое CB, чтобы первые кадры не выглядели "выгоревшими"
    D3D11_MAPPED_SUBRESOURCE init;
    if (SUCCEEDED(m_deviceCtx->Map(m_cbTonemap.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &init)))
    {
        CBTonemap* cb = static_cast<CBTonemap*>(init.pData);
        cb->exposure = m_currentExposure;
        cb->displayMode = m_displayMode;
        cb->bloomIntensity = m_bloomIntensity;
        cb->bloomEnabled = m_bloomEnabled ? 1.0f : 0.0f;
        m_deviceCtx->Unmap(m_cbTonemap.Get(), 0);
    }

    // CB для prefilter-прохода (face index + roughness + mip count)
    cbDesc.ByteWidth = sizeof(CBPrefilterParams);
    hr = m_d3dDevice->CreateBuffer(&cbDesc, nullptr, &m_cbPrefilter);
    if (FAILED(hr)) return hr;

    // CB для bloom-проходов
    cbDesc.ByteWidth = sizeof(CBBloomParams);
    hr = m_d3dDevice->CreateBuffer(&cbDesc, nullptr, &m_cbBloom);
    if (FAILED(hr)) return hr;

    return S_OK;
}

// ========== Геометрия ==========

HRESULT Render::InitGeometryBuffers()
{
    std::vector<SceneVertex> verts;
    std::vector<WORD> idx;
    BuildUVSphere(32, 48, 1.0f, verts, idx);
    m_sphereIndexCount = static_cast<UINT>(idx.size());

    D3D11_BUFFER_DESC vbDesc = {};
    vbDesc.ByteWidth = static_cast<UINT>(verts.size() * sizeof(SceneVertex));
    vbDesc.Usage = D3D11_USAGE_DEFAULT;
    vbDesc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    D3D11_SUBRESOURCE_DATA vbInit = {};
    vbInit.pSysMem = verts.data();
    HRESULT hr = m_d3dDevice->CreateBuffer(&vbDesc, &vbInit, &m_sphereVB);
    if (FAILED(hr)) return hr;

    D3D11_BUFFER_DESC ibDesc = {};
    ibDesc.ByteWidth = static_cast<UINT>(idx.size() * sizeof(WORD));
    ibDesc.Usage = D3D11_USAGE_DEFAULT;
    ibDesc.BindFlags = D3D11_BIND_INDEX_BUFFER;
    D3D11_SUBRESOURCE_DATA ibInit = {};
    ibInit.pSysMem = idx.data();
    hr = m_d3dDevice->CreateBuffer(&ibDesc, &ibInit, &m_sphereIB);
    if (FAILED(hr)) return hr;

    D3D11_BUFFER_DESC cbDesc = {};
    cbDesc.ByteWidth = sizeof(CBWorld);
    cbDesc.Usage = D3D11_USAGE_DYNAMIC;
    cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    hr = m_d3dDevice->CreateBuffer(&cbDesc, nullptr, &m_cbWorld);
    if (FAILED(hr)) return hr;

    cbDesc.ByteWidth = sizeof(CBViewProjection);
    hr = m_d3dDevice->CreateBuffer(&cbDesc, nullptr, &m_cbViewProj);
    if (FAILED(hr)) return hr;

    cbDesc.ByteWidth = sizeof(CBLightData);
    hr = m_d3dDevice->CreateBuffer(&cbDesc, nullptr, &m_cbLights);
    if (FAILED(hr)) return hr;

    return S_OK;
}

// ========== Компиляция шейдеров сцены ==========

HRESULT Render::CompileAndCreateShaders()
{
    UINT shaderFlags = D3DCOMPILE_ENABLE_STRICTNESS;
#if defined(_DEBUG)
    shaderFlags |= D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#endif

    ComPtr<ID3DBlob> compileErrors;

    // --- Sky VS ---
    ComPtr<ID3DBlob> skyVsCode;
    HRESULT hr = D3DCompileFromFile(L"SkyVS.vs", nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
        "main", "vs_5_0", shaderFlags, 0, &skyVsCode, &compileErrors);
    if (FAILED(hr))
    {
        if (compileErrors) OutputDebugStringA(static_cast<const char*>(compileErrors->GetBufferPointer()));
        OutputDebugString(L"[ERROR] Компиляция SkyVS.vs не удалась\n");
        return hr;
    }
    hr = m_d3dDevice->CreateVertexShader(skyVsCode->GetBufferPointer(), skyVsCode->GetBufferSize(), nullptr, &m_skyVS);
    if (FAILED(hr)) return hr;

    // --- Sky PS ---
    ComPtr<ID3DBlob> skyPsCode;
    hr = D3DCompileFromFile(L"SkyPS.ps", nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
        "main", "ps_5_0", shaderFlags, 0, &skyPsCode, &compileErrors);
    if (FAILED(hr))
    {
        if (compileErrors) OutputDebugStringA(static_cast<const char*>(compileErrors->GetBufferPointer()));
        OutputDebugString(L"[ERROR] Компиляция SkyPS.ps не удалась\n");
        return hr;
    }
    hr = m_d3dDevice->CreatePixelShader(skyPsCode->GetBufferPointer(), skyPsCode->GetBufferSize(), nullptr, &m_skyPS);
    if (FAILED(hr)) return hr;

    // --- Sky input layout ---
    D3D11_INPUT_ELEMENT_DESC skyInputDesc[] =
    {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT,    0,  0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "NORMAL",   0, DXGI_FORMAT_R32G32B32_FLOAT,    0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0 }
    };
    hr = m_d3dDevice->CreateInputLayout(skyInputDesc, 3,
        skyVsCode->GetBufferPointer(), skyVsCode->GetBufferSize(), &m_skyInputLayout);
    if (FAILED(hr)) return hr;

    // --- GLTF VS / PS ---
    ComPtr<ID3DBlob> gltfVsCode;
    hr = D3DCompileFromFile(L"GltfVS.vs", nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
        "main", "vs_5_0", shaderFlags, 0, &gltfVsCode, &compileErrors);
    if (FAILED(hr))
    {
        if (compileErrors) OutputDebugStringA(static_cast<const char*>(compileErrors->GetBufferPointer()));
        OutputDebugString(L"[ERROR] Компиляция GltfVS.vs не удалась\n");
        return hr;
    }
    hr = m_d3dDevice->CreateVertexShader(gltfVsCode->GetBufferPointer(), gltfVsCode->GetBufferSize(), nullptr, &m_gltfVS);
    if (FAILED(hr)) return hr;

    ComPtr<ID3DBlob> gltfPsCode;
    hr = D3DCompileFromFile(L"GltfPS.ps", nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
        "main", "ps_5_0", shaderFlags, 0, &gltfPsCode, &compileErrors);
    if (FAILED(hr))
    {
        if (compileErrors) OutputDebugStringA(static_cast<const char*>(compileErrors->GetBufferPointer()));
        OutputDebugString(L"[ERROR] Компиляция GltfPS.ps не удалась\n");
        return hr;
    }
    hr = m_d3dDevice->CreatePixelShader(gltfPsCode->GetBufferPointer(), gltfPsCode->GetBufferSize(), nullptr, &m_gltfPS);
    if (FAILED(hr)) return hr;

    D3D11_INPUT_ELEMENT_DESC gltfDesc[] =
    {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0,  0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "NORMAL",   0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,    0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0 }
    };
    hr = m_d3dDevice->CreateInputLayout(gltfDesc, 3,
        gltfVsCode->GetBufferPointer(), gltfVsCode->GetBufferSize(), &m_gltfLayout);
    if (FAILED(hr)) return hr;

    D3D11_BUFFER_DESC cbDesc = {};
    cbDesc.ByteWidth = sizeof(CBGltfMaterialData);
    cbDesc.Usage = D3D11_USAGE_DYNAMIC;
    cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    hr = m_d3dDevice->CreateBuffer(&cbDesc, nullptr, &m_cbGltfMaterial);
    if (FAILED(hr)) return hr;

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
    SetObjectLabel(m_sphereVB, "Sphere VB (sky)");
    SetObjectLabel(m_sphereIB, "Sphere IB (sky)");
    SetObjectLabel(m_cbWorld, "CB World");
    SetObjectLabel(m_cbViewProj, "CB ViewProj");
    SetObjectLabel(m_skyVS, "Sky VS");
    SetObjectLabel(m_skyPS, "Sky PS");
    SetObjectLabel(m_gltfVS, "GLTF VS");
    SetObjectLabel(m_gltfPS, "GLTF PS");
#endif
}

// ========== Основной рендер-цикл ==========

void Render::RenderFrame()
{
    if (m_debugAnnotation)
        m_debugAnnotation->BeginEvent(L"Frame Render");

    float bgColor[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
    m_deviceCtx->ClearRenderTargetView(m_hdrRTV.Get(), bgColor);
    m_deviceCtx->ClearDepthStencilView(m_depthDSV.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);

    // Привязка HDR render target
    ID3D11RenderTargetView* rtvs[] = { m_hdrRTV.Get() };
    m_deviceCtx->OMSetRenderTargets(1, rtvs, m_depthDSV.Get());

    RECT rc;
    GetClientRect(m_hWnd, &rc);
    D3D11_VIEWPORT vp = { 0, 0, static_cast<float>(rc.right - rc.left), static_cast<float>(rc.bottom - rc.top), 0, 1 };
    m_deviceCtx->RSSetViewports(1, &vp);

    UpdateMatrices();

    m_deviceCtx->VSSetConstantBuffers(0, 1, m_cbWorld.GetAddressOf());
    m_deviceCtx->VSSetConstantBuffers(1, 1, m_cbViewProj.GetAddressOf());
    m_deviceCtx->PSSetConstantBuffers(2, 1, m_cbLights.GetAddressOf());
    m_deviceCtx->PSSetSamplers(0, 1, m_linearSampler.GetAddressOf());

    UINT stride = sizeof(SceneVertex);
    UINT offset = 0;
    m_deviceCtx->IASetVertexBuffers(0, 1, m_sphereVB.GetAddressOf(), &stride, &offset);
    m_deviceCtx->IASetIndexBuffer(m_sphereIB.Get(), DXGI_FORMAT_R16_UINT, 0);
    m_deviceCtx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    m_deviceCtx->IASetInputLayout(m_skyInputLayout.Get());

    m_deviceCtx->PSSetShaderResources(0, 1, m_envCubeSRV.GetAddressOf());
    DrawSky();

    if (m_showGltf && m_gltfLoaded)
        DrawGltfModel();

    // Вычисление средней яркости и экспозиции
    ComputeAverageLuminance();

    // Bloom (separable Gaussian) — пишет в m_bloomSRVA, который читается в ApplyToneMapping
    ApplyBloom();

    // Tone mapping в back buffer
    m_deviceCtx->OMSetRenderTargets(1, m_backBufferRTV.GetAddressOf(), nullptr);
    m_deviceCtx->ClearRenderTargetView(m_backBufferRTV.Get(), bgColor);
    ApplyToneMapping();

    if (m_debugAnnotation)
        m_debugAnnotation->EndEvent();

    // ImGui панель
    if (m_imguiReady)
    {
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();

        ImGui::SetNextWindowSize(ImVec2(310, 0), ImGuiCond_FirstUseEver);
        ImGui::Begin("Scene Controls");

        // Режим отображения
        if (ImGui::CollapsingHeader("Display Mode", ImGuiTreeNodeFlags_DefaultOpen))
        {
            const char* modeNames[] = { "PBR", "Normal Distribution (D)", "Geometry (G)", "Fresnel (F)" };
            for (int m = 0; m < 4; ++m)
            {
                if (ImGui::RadioButton(modeNames[m], m_displayMode == m))
                    m_displayMode = m;
            }
        }

        // Параметры GLTF-модели
        if (ImGui::CollapsingHeader("Model", ImGuiTreeNodeFlags_DefaultOpen))
        {
            ImGui::BeginDisabled(!m_gltfLoaded);
            ImGui::Checkbox("Show GLTF model", &m_showGltf);
            if (!m_gltfLoaded)
                ImGui::TextDisabled("GLTF model not loaded");
            ImGui::SliderFloat("Model scale", &m_gltfScale, 0.001f, 10.0f, "%.4f",
                               ImGuiSliderFlags_Logarithmic);
            ImGui::SliderFloat("Model rot Y", &m_gltfRotationY, -XM_PI, XM_PI);
            ImGui::DragFloat3("Model offset", &m_gltfOffset.x, 0.1f);
            ImGui::EndDisabled();
        }

        // Image-Based Lighting
        if (ImGui::CollapsingHeader("Image-Based Lighting", ImGuiTreeNodeFlags_DefaultOpen))
        {
            ImGui::Checkbox("Enable IBL", &m_iblEnabled);
        }

        if (ImGui::CollapsingHeader("Bloom", ImGuiTreeNodeFlags_DefaultOpen))
        {
            ImGui::Checkbox("Enable bloom", &m_bloomEnabled);
            ImGui::BeginDisabled(!m_bloomEnabled);
            ImGui::SliderFloat("Threshold", &m_bloomThreshold, 0.0f, 5.0f);
            ImGui::SliderFloat("Intensity", &m_bloomIntensity, 0.0f, 3.0f);
            ImGui::SliderFloat("Blur scale", &m_bloomBlurScale, 0.5f, 3.0f);
            ImGui::EndDisabled();
        }

        // Точечные источники
        if (ImGui::CollapsingHeader("Point Lights", ImGuiTreeNodeFlags_DefaultOpen))
        {
            const char* lightNames[] = { "Warm", "Cool", "Fill" };
            ImVec4 labelColors[] = {
                ImVec4(1.0f, 0.7f, 0.3f, 1.0f),
                ImVec4(0.4f, 0.7f, 1.0f, 1.0f),
                ImVec4(0.8f, 0.8f, 0.8f, 1.0f)
            };
            static const float presets[] = { 1.0f, 10.0f, 100.0f };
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

        if (ImGui::CollapsingHeader("Tone Mapping Info"))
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

// ========== Отрисовка окружения ==========

void Render::DrawSky()
{
    if (m_debugAnnotation) m_debugAnnotation->BeginEvent(L"Sky");

    // World: сфера увеличена и следует за камерой
    XMMATRIX sky = XMMatrixScaling(50.0f, 50.0f, 50.0f)
                 * XMMatrixTranslation(m_camPosition.x, m_camPosition.y, m_camPosition.z);
    XMMATRIX skyT = XMMatrixTranspose(sky);

    D3D11_MAPPED_SUBRESOURCE mapped;
    if (SUCCEEDED(m_deviceCtx->Map(m_cbWorld.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
    {
        memcpy(mapped.pData, &skyT, sizeof(XMMATRIX));
        m_deviceCtx->Unmap(m_cbWorld.Get(), 0);
    }

    m_deviceCtx->RSSetState(m_rsFrontCull.Get());
    m_deviceCtx->VSSetShader(m_skyVS.Get(), nullptr, 0);
    m_deviceCtx->PSSetShader(m_skyPS.Get(), nullptr, 0);
    m_deviceCtx->DrawIndexed(m_sphereIndexCount, 0, 0);

    m_deviceCtx->RSSetState(m_rsDefault.Get());

    if (m_debugAnnotation) m_debugAnnotation->EndEvent();
}

// ========== Загрузка GLTF-модели ==========

HRESULT Render::LoadGltfModel(const std::wstring& gltfPath)
{
    if (!LoadGltfScene(gltfPath, m_gltfScene))
    {
        OutputDebugString(L"[INFO] GLTF-модель не загружена (файл не найден или ошибка парсинга)\n");
        return E_FAIL;
    }
    return S_OK;
}

HRESULT Render::CreateTextureFromImageFile(const std::wstring& path, bool sRGB,
                                           ComPtr<ID3D11ShaderResourceView>& outSRV)
{
    outSRV.Reset();

    // Чтение в память — единственный способ скормить stb_image wide-путь
    std::ifstream file(path, std::ios::binary);
    if (!file)
        return E_FAIL;

    std::vector<unsigned char> fileData(
        (std::istreambuf_iterator<char>(file)),
        std::istreambuf_iterator<char>());
    if (fileData.empty())
        return E_FAIL;

    int w = 0, h = 0, ch = 0;
    unsigned char* pixels = stbi_load_from_memory(
        fileData.data(), static_cast<int>(fileData.size()), &w, &h, &ch, 4);
    if (!pixels)
        return E_FAIL;

    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width  = static_cast<UINT>(w);
    desc.Height = static_cast<UINT>(h);
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = sRGB ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    D3D11_SUBRESOURCE_DATA init = {};
    init.pSysMem = pixels;
    init.SysMemPitch = static_cast<UINT>(w * 4);

    ComPtr<ID3D11Texture2D> tex;
    HRESULT hr = m_d3dDevice->CreateTexture2D(&desc, &init, &tex);
    stbi_image_free(pixels);
    if (FAILED(hr)) return hr;

    return m_d3dDevice->CreateShaderResourceView(tex.Get(), nullptr, &outSRV);
}

HRESULT Render::BuildGltfGpuResources()
{
    m_gltfMeshes.clear();
    m_gltfTextures.clear();
    m_gltfLoaded = false;

    m_gltfMeshes.resize(m_gltfScene.meshes.size());
    for (size_t mi = 0; mi < m_gltfScene.meshes.size(); ++mi)
    {
        const GltfMesh& src = m_gltfScene.meshes[mi];
        GltfGpuMesh& dst    = m_gltfMeshes[mi];
        dst.primitives.resize(src.primitives.size());

        for (size_t pi = 0; pi < src.primitives.size(); ++pi)
        {
            const GltfPrimitive& sp = src.primitives[pi];
            GltfGpuPrimitive&    dp = dst.primitives[pi];

            dp.materialIndex = sp.materialIndex;
            dp.indexCount    = static_cast<UINT>(sp.indices.size());
            if (sp.vertices.empty() || sp.indices.empty())
                continue;

            static_assert(sizeof(GltfVertex) == sizeof(GltfDxVertex),
                "GltfVertex layout mismatch");

            D3D11_BUFFER_DESC vbDesc = {};
            vbDesc.ByteWidth = static_cast<UINT>(sp.vertices.size() * sizeof(GltfVertex));
            vbDesc.Usage = D3D11_USAGE_IMMUTABLE;
            vbDesc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
            D3D11_SUBRESOURCE_DATA vbInit = { sp.vertices.data(), 0, 0 };
            HRESULT hr = m_d3dDevice->CreateBuffer(&vbDesc, &vbInit, &dp.vertexBuffer);
            if (FAILED(hr)) return hr;

            D3D11_BUFFER_DESC ibDesc = {};
            ibDesc.ByteWidth = static_cast<UINT>(sp.indices.size() * sizeof(uint32_t));
            ibDesc.Usage = D3D11_USAGE_IMMUTABLE;
            ibDesc.BindFlags = D3D11_BIND_INDEX_BUFFER;
            D3D11_SUBRESOURCE_DATA ibInit = { sp.indices.data(), 0, 0 };
            hr = m_d3dDevice->CreateBuffer(&ibDesc, &ibInit, &dp.indexBuffer);
            if (FAILED(hr)) return hr;
        }
    }

    // baseColor и emissive — в sRGB, остальные карты — линейные
    std::vector<bool> texIsSRGB(m_gltfScene.textures.size(), false);
    for (const GltfMaterial& mat : m_gltfScene.materials)
    {
        if (mat.baseColorTexture >= 0 &&
            mat.baseColorTexture < static_cast<int>(texIsSRGB.size()))
            texIsSRGB[mat.baseColorTexture] = true;
        if (mat.emissiveTexture >= 0 &&
            mat.emissiveTexture < static_cast<int>(texIsSRGB.size()))
            texIsSRGB[mat.emissiveTexture] = true;
    }

    m_gltfTextures.resize(m_gltfScene.textures.size());
    for (size_t i = 0; i < m_gltfScene.textures.size(); ++i)
    {
        const std::wstring& uri = m_gltfScene.textures[i].uri;
        if (uri.empty())
            continue;
        HRESULT hr = CreateTextureFromImageFile(uri, texIsSRGB[i], m_gltfTextures[i]);
        if (FAILED(hr))
            OutputDebugString(L"[WARN] Не удалось загрузить текстуру GLTF\n");
    }

    m_gltfLoaded = true;
    return S_OK;
}

// ========== Отрисовка GLTF-модели ==========

void Render::DrawGltfModel()
{
    if (m_debugAnnotation) m_debugAnnotation->BeginEvent(L"GLTF Model");

    m_deviceCtx->VSSetShader(m_gltfVS.Get(), nullptr, 0);
    m_deviceCtx->PSSetShader(m_gltfPS.Get(), nullptr, 0);
    m_deviceCtx->IASetInputLayout(m_gltfLayout.Get());
    m_deviceCtx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    m_deviceCtx->PSSetConstantBuffers(3, 1, m_cbGltfMaterial.GetAddressOf());

    ID3D11ShaderResourceView* iblSRVs[3] = {
        m_irradianceSRV.Get(),
        m_prefilteredEnvSRV.Get(),
        m_brdfLUTSRV.Get()
    };
    m_deviceCtx->PSSetShaderResources(2, 3, iblSRVs);
    m_deviceCtx->PSSetSamplers(0, 1, m_linearSampler.GetAddressOf());

    XMMATRIX rootTransform =
        XMMatrixScaling(m_gltfScale, m_gltfScale, m_gltfScale) *
        XMMatrixRotationY(m_gltfRotationY) *
        XMMatrixTranslation(m_gltfOffset.x, m_gltfOffset.y, m_gltfOffset.z);

    for (int rootIdx : m_gltfScene.rootNodes)
        DrawGltfNode(rootIdx, rootTransform);

    ID3D11ShaderResourceView* nullSRVs[6] = { nullptr };
    m_deviceCtx->PSSetShaderResources(0, 6, nullSRVs);

    if (m_debugAnnotation) m_debugAnnotation->EndEvent();
}

void Render::DrawGltfNode(int nodeIndex, const XMMATRIX& rootTransform)
{
    if (nodeIndex < 0 || nodeIndex >= static_cast<int>(m_gltfScene.nodes.size()))
        return;

    const GltfNode& node = m_gltfScene.nodes[nodeIndex];

    if (node.meshIndex >= 0 && node.meshIndex < static_cast<int>(m_gltfMeshes.size()))
    {
        XMMATRIX nodeWorld = XMLoadFloat4x4(&node.worldMatrix);
        XMMATRIX world     = nodeWorld * rootTransform;
        XMMATRIX worldT    = XMMatrixTranspose(world);

        D3D11_MAPPED_SUBRESOURCE mapped;
        if (SUCCEEDED(m_deviceCtx->Map(m_cbWorld.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
        {
            memcpy(mapped.pData, &worldT, sizeof(XMMATRIX));
            m_deviceCtx->Unmap(m_cbWorld.Get(), 0);
        }

        const GltfGpuMesh& mesh = m_gltfMeshes[node.meshIndex];
        for (const GltfGpuPrimitive& prim : mesh.primitives)
        {
            if (!prim.vertexBuffer || !prim.indexBuffer || prim.indexCount == 0)
                continue;

            CBGltfMaterialData mat = {};
            mat.baseColorFactor  = XMFLOAT4(1, 1, 1, 1);
            mat.metallicFactor   = 1.0f;
            mat.roughnessFactor  = 1.0f;
            mat.hasBaseColorTex  = 0;
            mat.hasMRTex         = 0;
            mat.cameraPos        = XMFLOAT4(m_camPosition.x, m_camPosition.y, m_camPosition.z, 1.0f);
            mat.displayMode      = m_displayMode;
            mat.iblEnable        = m_iblEnabled ? 1 : 0;
            mat.hasEmissiveTex   = 0;
            mat.emissiveFactor   = XMFLOAT4(0, 0, 0, 0);

            ID3D11ShaderResourceView* baseColorSRV = nullptr;
            ID3D11ShaderResourceView* mrSRV        = nullptr;
            ID3D11ShaderResourceView* emissiveSRV  = nullptr;

            if (prim.materialIndex >= 0 &&
                prim.materialIndex < static_cast<int>(m_gltfScene.materials.size()))
            {
                const GltfMaterial& src = m_gltfScene.materials[prim.materialIndex];
                mat.baseColorFactor = src.baseColorFactor;
                mat.metallicFactor  = src.metallicFactor;
                mat.roughnessFactor = src.roughnessFactor;
                mat.emissiveFactor  = XMFLOAT4(
                    src.emissiveFactor.x, src.emissiveFactor.y, src.emissiveFactor.z, 0.0f);

                if (src.baseColorTexture >= 0 &&
                    src.baseColorTexture < static_cast<int>(m_gltfTextures.size()) &&
                    m_gltfTextures[src.baseColorTexture])
                {
                    baseColorSRV = m_gltfTextures[src.baseColorTexture].Get();
                    mat.hasBaseColorTex = 1;
                }
                if (src.metallicRoughnessTexture >= 0 &&
                    src.metallicRoughnessTexture < static_cast<int>(m_gltfTextures.size()) &&
                    m_gltfTextures[src.metallicRoughnessTexture])
                {
                    mrSRV = m_gltfTextures[src.metallicRoughnessTexture].Get();
                    mat.hasMRTex = 1;
                }
                if (src.emissiveTexture >= 0 &&
                    src.emissiveTexture < static_cast<int>(m_gltfTextures.size()) &&
                    m_gltfTextures[src.emissiveTexture])
                {
                    emissiveSRV = m_gltfTextures[src.emissiveTexture].Get();
                    mat.hasEmissiveTex = 1;
                }
            }

            if (SUCCEEDED(m_deviceCtx->Map(m_cbGltfMaterial.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
            {
                memcpy(mapped.pData, &mat, sizeof(mat));
                m_deviceCtx->Unmap(m_cbGltfMaterial.Get(), 0);
            }

            UINT stride = sizeof(GltfVertex);
            UINT offset = 0;
            m_deviceCtx->IASetVertexBuffers(0, 1, prim.vertexBuffer.GetAddressOf(), &stride, &offset);
            m_deviceCtx->IASetIndexBuffer(prim.indexBuffer.Get(), DXGI_FORMAT_R32_UINT, 0);

            m_deviceCtx->PSSetShaderResources(0, 1, &baseColorSRV);
            m_deviceCtx->PSSetShaderResources(1, 1, &mrSRV);
            m_deviceCtx->PSSetShaderResources(5, 1, &emissiveSRV);

            m_deviceCtx->DrawIndexed(prim.indexCount, 0, 0);
        }
    }

    for (int child : node.children)
        DrawGltfNode(child, rootTransform);
}

// ========== Обновление матриц и источников света ==========

void Render::UpdateMatrices()
{
    // Матрица вида из yaw/pitch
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

    RECT rc;
    GetClientRect(m_hWnd, &rc);
    float aspectRatio = static_cast<float>(rc.right - rc.left) / static_cast<float>(rc.bottom - rc.top);
    XMMATRIX projMtx = XMMatrixPerspectiveFovLH(XM_PIDIV4, aspectRatio, 0.1f, 200.0f);

    XMMATRIX vpT = XMMatrixTranspose(viewMtx * projMtx);

    D3D11_MAPPED_SUBRESOURCE mapped;
    if (SUCCEEDED(m_deviceCtx->Map(m_cbViewProj.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
    {
        memcpy(mapped.pData, &vpT, sizeof(XMMATRIX));
        m_deviceCtx->Unmap(m_cbViewProj.Get(), 0);
    }

    // Источники света
    CBLightData lightData;
    lightData.lightCount = XMINT4(static_cast<int>(m_lights.size()), 0, 0, 0);
    for (size_t i = 0; i < m_lights.size(); ++i)
    {
        lightData.lightPositions[i] = m_lights[i].position;
        lightData.lightColors[i]    = m_lights[i].color;
    }
    lightData.ambient = XMFLOAT4(0.08f, 0.08f, 0.08f, 1.0f);

    if (SUCCEEDED(m_deviceCtx->Map(m_cbLights.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
    {
        memcpy(mapped.pData, &lightData, sizeof(lightData));
        m_deviceCtx->Unmap(m_cbLights.Get(), 0);
    }
}

// ========== Вычисление средней яркости ==========

void Render::ComputeAverageLuminance()
{
    if (m_lumChain.empty()) return;

    if (m_debugAnnotation) m_debugAnnotation->BeginEvent(L"Luminance");

    ComPtr<ID3D11RenderTargetView> prevRTV;
    ComPtr<ID3D11DepthStencilView> prevDSV;
    m_deviceCtx->OMGetRenderTargets(1, &prevRTV, &prevDSV);

    // Полноэкранному квадру нужен растеризатор без отсечения граней
    m_deviceCtx->RSSetState(m_rsNoCull.Get());

    D3D11_VIEWPORT vp = {};
    vp.MinDepth = 0;
    vp.MaxDepth = 1;

    // Шаг 1: HDR → лог-яркость (уровень 0)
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

        ID3D11ShaderResourceView* nullSRV = nullptr;
        m_deviceCtx->PSSetShaderResources(0, 1, &nullSRV);
    }

    // Шаг 2: последовательное уменьшение до 1x1
    m_deviceCtx->PSSetShader(m_lumDownPS.Get(), nullptr, 0);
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

        m_deviceCtx->PSSetShaderResources(0, 1, src.srv.GetAddressOf());
        m_deviceCtx->DrawIndexed(6, 0, 0);

        ID3D11ShaderResourceView* nullSRV = nullptr;
        m_deviceCtx->PSSetShaderResources(0, 1, &nullSRV);
    }

    // Копирование 1x1 в staging
    auto& lastLevel = m_lumChain.back();
    m_deviceCtx->CopyResource(m_lumStaging.Get(), lastLevel.texture.Get());

    D3D11_MAPPED_SUBRESOURCE mapped;
    if (SUCCEEDED(m_deviceCtx->Map(m_lumStaging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
    {
        float meanLogL = *static_cast<float*>(mapped.pData);
        m_deviceCtx->Unmap(m_lumStaging.Get(), 0);

        float sceneLum = expf(meanLogL) - 1.0f;
        if (sceneLum < 0.001f) sceneLum = 0.001f;

        auto now = std::chrono::steady_clock::now();
        float frameDt = std::chrono::duration<float>(now - m_prevFrameTime).count();
        m_prevFrameTime = now;

        float smoothing = 1.0f - expf(-frameDt / m_adaptationSpeed);
        m_adaptedLuminance += (sceneLum - m_adaptedLuminance) * smoothing;
        if (m_adaptedLuminance < 0.001f) m_adaptedLuminance = 0.001f;

        float key = 1.03f - 2.0f / (2.0f + log10f(m_adaptedLuminance + 1.0f));
        m_currentExposure = key / m_adaptedLuminance;

        // Записываем в tonemap CB
        D3D11_MAPPED_SUBRESOURCE cbMap;
        if (SUCCEEDED(m_deviceCtx->Map(m_cbTonemap.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &cbMap)))
        {
            CBTonemap* cb = static_cast<CBTonemap*>(cbMap.pData);
            cb->exposure = m_currentExposure;
            cb->displayMode = m_displayMode;
            cb->bloomIntensity = m_bloomIntensity;
            cb->bloomEnabled = m_bloomEnabled ? 1.0f : 0.0f;
            m_deviceCtx->Unmap(m_cbTonemap.Get(), 0);
        }
    }

    m_deviceCtx->OMSetRenderTargets(1, prevRTV.GetAddressOf(), prevDSV.Get());
    RECT rc;
    GetClientRect(m_hWnd, &rc);
    vp.Width = static_cast<float>(rc.right - rc.left);
    vp.Height = static_cast<float>(rc.bottom - rc.top);
    vp.TopLeftX = 0;
    vp.TopLeftY = 0;
    m_deviceCtx->RSSetViewports(1, &vp);

    if (m_debugAnnotation) m_debugAnnotation->EndEvent();
}

// ========== Tone Mapping ==========

void Render::ApplyToneMapping()
{
    if (m_debugAnnotation) m_debugAnnotation->BeginEvent(L"Tone Mapping");

    m_deviceCtx->VSSetShader(m_quadVS.Get(), nullptr, 0);
    m_deviceCtx->PSSetShader(m_tonemapPS.Get(), nullptr, 0);

    ID3D11ShaderResourceView* srvs[2] = {
        m_hdrSRV.Get(),
        m_bloomSRVA ? m_bloomSRVA.Get() : nullptr
    };
    m_deviceCtx->PSSetShaderResources(0, 2, srvs);
    m_deviceCtx->PSSetSamplers(0, 1, m_linearSampler.GetAddressOf());
    m_deviceCtx->PSSetConstantBuffers(0, 1, m_cbTonemap.GetAddressOf());

    m_deviceCtx->RSSetState(m_rsNoCull.Get());

    UINT stride = sizeof(QuadVertex);
    UINT offset = 0;
    m_deviceCtx->IASetVertexBuffers(0, 1, m_quadVB.GetAddressOf(), &stride, &offset);
    m_deviceCtx->IASetIndexBuffer(m_quadIB.Get(), DXGI_FORMAT_R16_UINT, 0);
    m_deviceCtx->IASetInputLayout(m_quadLayout.Get());
    m_deviceCtx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    m_deviceCtx->DrawIndexed(6, 0, 0);

    ID3D11ShaderResourceView* nullSRVs[2] = { nullptr, nullptr };
    m_deviceCtx->PSSetShaderResources(0, 2, nullSRVs);

    m_deviceCtx->RSSetState(m_rsDefault.Get());

    if (m_debugAnnotation) m_debugAnnotation->EndEvent();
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
    if (dist < 2.0f) dist = 2.0f;

    XMVECTOR n = offset / XMVector3Length(offset);
    XMStoreFloat3(&m_camPosition, pivot + dist * n);
}

// ========== Свет и режим отображения ==========

void Render::CycleLightBrightness(int lightIndex)
{
    if (lightIndex < 0 || lightIndex >= static_cast<int>(m_lights.size()))
        return;

    float current = m_lights[lightIndex].color.w;
    if (current < 5.0f)       m_lights[lightIndex].color.w = 10.0f;
    else if (current < 50.0f) m_lights[lightIndex].color.w = 100.0f;
    else                      m_lights[lightIndex].color.w = 1.0f;
}

void Render::SetDisplayMode(int mode)
{
    if (mode < 0) mode = 0;
    if (mode > 3) mode = 3;
    m_displayMode = mode;
}

// ========== Обработка изменения размера окна ==========

void Render::OnWindowResize(HWND hWnd)
{
    if (!m_pSwapChain)
        return;

    m_deviceCtx->OMSetRenderTargets(0, nullptr, nullptr);
    m_backBufferRTV.Reset();
    m_depthDSV.Reset();
    m_depthTex.Reset();

    m_hdrTex.Reset();
    m_hdrRTV.Reset();
    m_hdrSRV.Reset();
    m_lumChain.clear();
    m_lumStaging.Reset();
    m_bloomTexA.Reset(); m_bloomRTVA.Reset(); m_bloomSRVA.Reset();
    m_bloomTexB.Reset(); m_bloomRTVB.Reset(); m_bloomSRVB.Reset();

    RECT rc;
    GetClientRect(hWnd, &rc);
    UINT newW = rc.right - rc.left;
    UINT newH = rc.bottom - rc.top;

    if (newW == 0 || newH == 0) return;

    HRESULT hr = m_pSwapChain->ResizeBuffers(0, newW, newH, DXGI_FORMAT_UNKNOWN, 0);
    if (FAILED(hr))
    {
        OutputDebugString(L"[ERROR] ResizeBuffers не удался\n");
        return;
    }

    CreateBackBufferRTV();
    CreateDepthBuffer(newW, newH);
    CreateHDRResources(newW, newH);
    CreateLuminanceChain(newW, newH);
    CreateBloomResources(newW, newH);
}
