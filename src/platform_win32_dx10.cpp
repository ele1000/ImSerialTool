// Win32 + Direct3D 10 backend (Windows).
//
// 用 Dear ImGui 官方的 imgui_impl_win32（窗口/输入）+ imgui_impl_dx10（渲染）
// 两个 backend，不依赖 SDL2 / OpenGL，也不需要额外的运行时组件：
// D3D10 / DXGI 由系统自带（d3d10.dll、d3dcompiler_47.dll）。
//
// 参考 third_party/imgui/examples/example_win32_directx10/main.cpp。

#include "app.h"
#include "demo.h"

#include "imgui.h"
#include "backends/imgui_impl_dx10.h"
#include "backends/imgui_impl_win32.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <d3d10_1.h>
#include <d3d10.h>

#include <cstdio>

// imgui_impl_win32.cpp 导出的消息处理函数，用于把窗口消息转发给 ImGui。
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(
    HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace imgui_demo {
namespace {

ID3D10Device *g_pd3dDevice = nullptr;
IDXGISwapChain *g_pSwapChain = nullptr;
ID3D10RenderTargetView *g_mainRenderTargetView = nullptr;

bool g_swapChainOccluded = false;
bool g_quit = false;
UINT g_resizeWidth = 0;
UINT g_resizeHeight = 0;

void createRenderTarget()
{
    ID3D10Texture2D *backBuffer = nullptr;
    g_pSwapChain->GetBuffer(0, IID_PPV_ARGS(&backBuffer));
    if (backBuffer) {
        g_pd3dDevice->CreateRenderTargetView(backBuffer, nullptr, &g_mainRenderTargetView);
        backBuffer->Release();
    }
}

void cleanupRenderTarget()
{
    if (g_mainRenderTargetView) {
        g_mainRenderTargetView->Release();
        g_mainRenderTargetView = nullptr;
    }
}

bool createDeviceD3D(HWND hwnd)
{
    DXGI_SWAP_CHAIN_DESC sd;
    ZeroMemory(&sd, sizeof(sd));
    sd.BufferCount = 2;
    sd.BufferDesc.Width = 0;
    sd.BufferDesc.Height = 0;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.SampleDesc.Quality = 0;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    UINT createDeviceFlags = 0;
#ifdef _DEBUG
    // createDeviceFlags |= D3D10_CREATE_DEVICE_DEBUG; // 需要安装 D3D10 调试层
#endif

    HRESULT res = D3D10CreateDeviceAndSwapChain(
        nullptr, D3D10_DRIVER_TYPE_HARDWARE, nullptr, createDeviceFlags,
        D3D10_SDK_VERSION, &sd, &g_pSwapChain, &g_pd3dDevice);
    if (res == DXGI_ERROR_UNSUPPORTED) {
        // 没有可用硬件时退回到 WARP 软件光栅化（虚拟机/远程桌面常见）。
        res = D3D10CreateDeviceAndSwapChain(
            nullptr, D3D10_DRIVER_TYPE_WARP, nullptr, createDeviceFlags,
            D3D10_SDK_VERSION, &sd, &g_pSwapChain, &g_pd3dDevice);
    }
    if (FAILED(res)) {
        std::fprintf(stderr, "D3D10CreateDeviceAndSwapChain failed: 0x%08lx\n",
                     static_cast<unsigned long>(res));
        return false;
    }

    createRenderTarget();
    return true;
}

void cleanupDeviceD3D()
{
    cleanupRenderTarget();
    if (g_pSwapChain) {
        g_pSwapChain->Release();
        g_pSwapChain = nullptr;
    }
    if (g_pd3dDevice) {
        g_pd3dDevice->Release();
        g_pd3dDevice = nullptr;
    }
}

// Win32 窗口消息处理。
//
// 注意：消息先交给 ImGui（键盘/鼠标/输入法/滚轮），再处理应用自身的
// 关闭与尺寸变化。尺寸变化只记录，实际 ResizeBuffers 放在主循环里做，
// 避免在 WM_SIZE 中重建设备对象。
LRESULT WINAPI wndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wParam, lParam))
        return TRUE;

    switch (msg) {
    case WM_SIZE:
        if (wParam == SIZE_MINIMIZED)
            return 0;
        g_resizeWidth = static_cast<UINT>(LOWORD(lParam));
        g_resizeHeight = static_cast<UINT>(HIWORD(lParam));
        return 0;
    case WM_SYSCOMMAND:
        if ((wParam & 0xfff0) == SC_KEYMENU) // 禁用 ALT 菜单
            return 0;
        break;
    case WM_CLOSE:
        g_quit = true;
        return 0;
    case WM_DESTROY:
        g_quit = true;
        ::PostQuitMessage(0);
        return 0;
    }
    return ::DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

int RunApplication()
{
    // 打开进程 DPI 感知，否则高 DPI 屏上窗口会被系统拉伸变得模糊。
    ImGui_ImplWin32_EnableDpiAwareness();
    const float mainScale = ImGui_ImplWin32_GetDpiScaleForMonitor(
        ::MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY));

    WNDCLASSEXW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.style = CS_CLASSDC;
    wc.lpfnWndProc = wndProc;
    wc.hInstance = ::GetModuleHandleW(nullptr);
    wc.hCursor = ::LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = L"ImSerialWndClass";
    if (!::RegisterClassExW(&wc)) {
        std::fprintf(stderr, "RegisterClassExW failed: %lu\n",
                     static_cast<unsigned long>(::GetLastError()));
        return 1;
    }

    HWND hwnd = ::CreateWindowW(
        wc.lpszClassName,
        L"Serial Debug Assistant - Dear ImGui / Win32 / Direct3D 10",
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT,
        static_cast<int>(1280 * mainScale), static_cast<int>(800 * mainScale),
        nullptr, nullptr, wc.hInstance, nullptr);
    if (!hwnd) {
        std::fprintf(stderr, "CreateWindowW failed: %lu\n",
                     static_cast<unsigned long>(::GetLastError()));
        ::UnregisterClassW(wc.lpszClassName, wc.hInstance);
        return 1;
    }

    if (!createDeviceD3D(hwnd)) {
        cleanupDeviceD3D();
        ::DestroyWindow(hwnd);
        ::UnregisterClassW(wc.lpszClassName, wc.hInstance);
        return 1;
    }

    ::ShowWindow(hwnd, SW_SHOWDEFAULT);
    ::UpdateWindow(hwnd);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    imgui_demo::ConfigureUi();

    // 按显示器 DPI 缩放样式与字号（窗口创建尺寸已乘过 mainScale）。
    ImGuiStyle &style = ImGui::GetStyle();
    style.ScaleAllSizes(mainScale);
    style.FontScaleDpi = mainScale;

    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX10_Init(g_pd3dDevice);

    while (!g_quit) {
        MSG msg;
        while (::PeekMessageW(&msg, nullptr, 0U, 0U, PM_REMOVE)) {
            ::TranslateMessage(&msg);
            ::DispatchMessageW(&msg);
            if (msg.message == WM_QUIT)
                g_quit = true;
        }
        if (g_quit)
            break;

        // 窗口被最小化 / 屏锁时的处理，避免 Present 空转刷屏。
        if (g_swapChainOccluded
            && g_pSwapChain->Present(0, DXGI_PRESENT_TEST) == DXGI_STATUS_OCCLUDED) {
            ::Sleep(10);
            continue;
        }
        g_swapChainOccluded = false;

        if (g_resizeWidth != 0 && g_resizeHeight != 0) {
            cleanupRenderTarget();
            g_pSwapChain->ResizeBuffers(0, g_resizeWidth, g_resizeHeight,
                                        DXGI_FORMAT_UNKNOWN, 0);
            g_resizeWidth = 0;
            g_resizeHeight = 0;
            createRenderTarget();
        }

        ImGui_ImplDX10_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();

        DrawUi();

        ImGui::Render();

        const float clearColor[4] = {0.12f, 0.12f, 0.14f, 1.0f};
        g_pd3dDevice->OMSetRenderTargets(1, &g_mainRenderTargetView, nullptr);
        g_pd3dDevice->ClearRenderTargetView(g_mainRenderTargetView, clearColor);
        ImGui_ImplDX10_RenderDrawData(ImGui::GetDrawData());

        const HRESULT hr = g_pSwapChain->Present(1, 0); // 垂直同步
        g_swapChainOccluded = (hr == DXGI_STATUS_OCCLUDED);
    }

    ImGui_ImplDX10_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();

    cleanupDeviceD3D();
    ::DestroyWindow(hwnd);
    ::UnregisterClassW(wc.lpszClassName, wc.hInstance);
    return 0;
}

} // namespace imgui_demo
