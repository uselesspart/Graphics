#include <windowsx.h>
#include <DirectXMath.h>

#include "AppFramework.h"
#include "Render.h"
#include <string>

// ImGui
#include "imgui/imgui.h"
#include "imgui/imgui_impl_win32.h"
extern LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")

constexpr int MAX_STR_LEN = 100;

WCHAR g_title[MAX_STR_LEN] = L"Lab2 DirectX11 — HDR / Tone Mapping";
WCHAR g_wndClass[MAX_STR_LEN] = L"Lab2WindowClass";

Render* g_renderer = nullptr;

static bool  g_mousePressed = false;
static int   g_prevMouseX = 0;
static int   g_prevMouseY = 0;
static UINT  g_wndWidth = 800;
static UINT  g_wndHeight = 600;
static const float g_orbitSpeed = DirectX::XM_2PI;

// Прототипы
ATOM RegisterWindowClass(HINSTANCE hInst);
BOOL InitializeWindow(HINSTANCE hInst, int showCmd);
LRESULT CALLBACK WindowProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);
void HandleResizeEvent(HWND hWnd);

int APIENTRY wWinMain(_In_ HINSTANCE hInstance,
    _In_opt_ HINSTANCE hPrevInstance,
    _In_ LPWSTR lpCmdLine,
    _In_ int nCmdShow)
{
    UNREFERENCED_PARAMETER(hPrevInstance);
    UNREFERENCED_PARAMETER(lpCmdLine);

    if (!RegisterWindowClass(hInstance))
    {
        OutputDebugString(L"[ERROR] Не удалось зарегистрировать класс окна\n");
        return FALSE;
    }

    if (!InitializeWindow(hInstance, nCmdShow))
    {
        OutputDebugString(L"[ERROR] Не удалось создать окно приложения\n");
        return FALSE;
    }

    // Цикл сообщений с рендером в idle
    MSG msg = {};
    while (msg.message != WM_QUIT)
    {
        if (PeekMessage(&msg, nullptr, 0, 0, PM_REMOVE))
        {
            TranslateMessage(&msg);
            DispatchMessage(&msg);
        }
        else
        {
            if (g_renderer)
                g_renderer->RenderFrame();
        }
    }

    // Корректное завершение
    if (g_renderer)
    {
        g_renderer->Shutdown();
        delete g_renderer;
        g_renderer = nullptr;
    }

    return static_cast<int>(msg.wParam);
}

ATOM RegisterWindowClass(HINSTANCE hInst)
{
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(WNDCLASSEX);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WindowProc;
    wc.hInstance = hInst;
    wc.hIcon = LoadIcon(hInst, MAKEINTRESOURCE(IDI_LAB1));
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = g_wndClass;
    wc.hIconSm = LoadIcon(wc.hInstance, MAKEINTRESOURCE(IDI_SMALL));

    return RegisterClassExW(&wc);
}

BOOL InitializeWindow(HINSTANCE hInst, int showCmd)
{
    HWND hWnd = CreateWindowW(g_wndClass, g_title, WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, 0, 800, 600,
        nullptr, nullptr, hInst, nullptr);

    if (!hWnd)
    {
        OutputDebugString(L"[ERROR] CreateWindowW вернул NULL\n");
        return FALSE;
    }

    g_renderer = new Render();
    if (FAILED(g_renderer->Initialize(hWnd)))
    {
        OutputDebugString(L"[ERROR] Инициализация рендера не удалась\n");
        delete g_renderer;
        g_renderer = nullptr;
        return FALSE;
    }

    ShowWindow(hWnd, showCmd);
    UpdateWindow(hWnd);

    return TRUE;
}

LRESULT CALLBACK WindowProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    // Передаём сообщения ImGui для обработки мыши/клавиатуры над UI
    if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam))
        return true;

    switch (msg)
    {
    case WM_SIZE:
        g_wndWidth = LOWORD(lParam);
        g_wndHeight = HIWORD(lParam);
        HandleResizeEvent(hWnd);
        break;

    // Навигация камеры мышкой (зажатая ПКМ + движение = вращение вокруг центра)
    case WM_RBUTTONDOWN:
        g_mousePressed = true;
        g_prevMouseX = GET_X_LPARAM(lParam);
        g_prevMouseY = GET_Y_LPARAM(lParam);
        SetCapture(hWnd);
        break;

    case WM_RBUTTONUP:
        g_mousePressed = false;
        ReleaseCapture();
        break;

    case WM_MOUSEMOVE:
        if (g_mousePressed && g_renderer)
        {
            int x = GET_X_LPARAM(lParam);
            int y = GET_Y_LPARAM(lParam);

            // Нормируем перемещение на размер окна
            float dx = static_cast<float>(x - g_prevMouseX)
                / (g_wndWidth > 0 ? static_cast<float>(g_wndWidth) : 1.0f) * g_orbitSpeed;
            float dy = static_cast<float>(y - g_prevMouseY)
                / (g_wndHeight > 0 ? static_cast<float>(g_wndHeight) : 1.0f) * g_orbitSpeed;

            g_renderer->OrbitAroundTarget(dx, dy);

            g_prevMouseX = x;
            g_prevMouseY = y;
        }
        break;

    case WM_MOUSEWHEEL:
        if (g_renderer)
        {
            short wheelDelta = GET_WHEEL_DELTA_WPARAM(wParam);
            float zoomStep = wheelDelta / 120.0f * 0.5f;
            g_renderer->ZoomCamera(zoomStep);
        }
        break;

    case WM_KEYDOWN:
        if (g_renderer)
        {
            switch (wParam)
            {
            // WASD — вращение камеры (yaw/pitch)
            case 'W':
                g_renderer->RotateCamera(0.0f, 0.02f);
                break;
            case 'S':
                g_renderer->RotateCamera(0.0f, -0.02f);
                break;
            case 'A':
                g_renderer->RotateCamera(-0.02f, 0.0f);
                break;
            case 'D':
                g_renderer->RotateCamera(0.02f, 0.0f);
                break;

            // Стрелочки — двигать точку, на которую камера смотрит
            case VK_UP:
                g_renderer->MoveCamera(0.0f, 0.1f, 0.0f);
                break;
            case VK_DOWN:
                g_renderer->MoveCamera(0.0f, -0.1f, 0.0f);
                break;
            case VK_LEFT:
                g_renderer->MoveCamera(-0.1f, 0.0f, 0.0f);
                break;
            case VK_RIGHT:
                g_renderer->MoveCamera(0.1f, 0.0f, 0.0f);
                break;

            // +/- — приближение/отдаление
            case VK_ADD:
            case 0xBB:
                g_renderer->MoveCamera(0.0f, 0.0f, 0.1f);
                break;
            case VK_SUBTRACT:
            case 0xBD:
                g_renderer->MoveCamera(0.0f, 0.0f, -0.1f);
                break;

            // 1, 2, 3 — переключение яркости отдельных источников (1 → 10 → 100 → 1)
            case '1':
                g_renderer->CycleLightBrightness(0);
                break;
            case '2':
                g_renderer->CycleLightBrightness(1);
                break;
            case '3':
                g_renderer->CycleLightBrightness(2);
                break;

            // 4, 5, 6, 7 — режим отображения (PBR / D / G / F)
            case '4':
                g_renderer->SetDisplayMode(0);
                break;
            case '5':
                g_renderer->SetDisplayMode(1);
                break;
            case '6':
                g_renderer->SetDisplayMode(2);
                break;
            case '7':
                g_renderer->SetDisplayMode(3);
                break;
            }
        }
        break;

    case WM_DESTROY:
        PostQuitMessage(0);
        break;

    default:
        return DefWindowProc(hWnd, msg, wParam, lParam);
    }
    return 0;
}

void HandleResizeEvent(HWND hWnd)
{
    if (g_renderer)
        g_renderer->OnWindowResize(hWnd);
}
