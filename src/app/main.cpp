// SpatialStage — Standalone Real-Time Headphone Virtual Surround & Home Theater App
// Win32 + D3D11 + Dear ImGui v1.93.2 (Obsidian Aurora Dolby Access x APL Virtuoso UI) + OBR v2 (3OA)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <dwmapi.h>
#include <roapi.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "app/gui_app.h"
#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "dwmapi.lib")

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace {

ID3D11Device*           g_pd3dDevice = nullptr;
ID3D11DeviceContext*    g_pd3dDeviceContext = nullptr;
IDXGISwapChain*         g_pSwapChain = nullptr;
ID3D11RenderTargetView* g_mainRenderTargetView = nullptr;
UINT                    g_resizeWidth = 0;
UINT                    g_resizeHeight = 0;
bool                    g_windowVisible = true;
bool                    g_needKeyboardResync = false;
float                   g_currentDpiScale = 1.0f;
spatial::SpatialStageApp* g_app = nullptr;

constexpr wchar_t kMainWindowClass[] = L"SpatialStage_MainWindow";
constexpr UINT WM_SHOW_EXISTING = WM_APP + 202;

void CreateRenderTarget() {
    ID3D11Texture2D* pBackBuffer = nullptr;
    if (SUCCEEDED(g_pSwapChain->GetBuffer(0, IID_PPV_ARGS(&pBackBuffer))) && pBackBuffer) {
        g_pd3dDevice->CreateRenderTargetView(pBackBuffer, nullptr, &g_mainRenderTargetView);
        pBackBuffer->Release();
    }
}

void CleanupRenderTarget() {
    if (g_mainRenderTargetView) {
        g_mainRenderTargetView->Release();
        g_mainRenderTargetView = nullptr;
    }
}

bool CreateDeviceD3D(HWND hWnd) {
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Width = 0;
    sd.BufferDesc.Height = 0;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 0;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.Flags = 0;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hWnd;
    sd.SampleDesc.Count = 1;
    sd.SampleDesc.Quality = 0;
    sd.Windowed = TRUE;
    // Prefer modern Win10/11 FLIP_DISCARD (zero extra DWM Blt copy & rock-solid VSync pacing),
    // falling back cleanly to legacy DISCARD -> WARP on older drivers/VMs.
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;

    D3D_FEATURE_LEVEL featureLevel;
    const D3D_FEATURE_LEVEL featureLevelArray[2] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0 };
    HRESULT res = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
                                                featureLevelArray, 2, D3D11_SDK_VERSION,
                                                &sd, &g_pSwapChain, &g_pd3dDevice, &featureLevel,
                                                &g_pd3dDeviceContext);
    if (FAILED(res)) {
        sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
        res = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
                                            featureLevelArray, 2, D3D11_SDK_VERSION,
                                            &sd, &g_pSwapChain, &g_pd3dDevice, &featureLevel,
                                            &g_pd3dDeviceContext);
    }
    if (FAILED(res)) {
        res = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
                                            featureLevelArray, 2, D3D11_SDK_VERSION,
                                            &sd, &g_pSwapChain, &g_pd3dDevice, &featureLevel,
                                            &g_pd3dDeviceContext);
    }
    if (FAILED(res)) return false;
    CreateRenderTarget();
    return true;
}

UINT queryMonitorSyncInterval(HWND hWnd) noexcept {
    int hz = 60;
    if (HMONITOR hMon = MonitorFromWindow(hWnd, MONITOR_DEFAULTTONEAREST)) {
        MONITORINFOEXW mi{};
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(hMon, &mi)) {
            DEVMODEW dm{};
            dm.dmSize = sizeof(dm);
            if (EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) &&
                dm.dmDisplayFrequency >= 30 && dm.dmDisplayFrequency <= 1000) {
                hz = static_cast<int>(dm.dmDisplayFrequency);
            }
        }
    }
    // Exact integer VSync divisor -> silky tear-free 60..90 FPS on 60/75/120/144/165/180/240/360 Hz
    // displays with ZERO post-Present sleep jitter and ZERO 60 Hz -> 30 FPS VBlank misses!
    return static_cast<UINT>(std::clamp(hz / 60, 1, 4));
}

void CleanupDeviceD3D() {
    CleanupRenderTarget();
    if (g_pSwapChain) { g_pSwapChain->Release(); g_pSwapChain = nullptr; }
    if (g_pd3dDeviceContext) { g_pd3dDeviceContext->Release(); g_pd3dDeviceContext = nullptr; }
    if (g_pd3dDevice) { g_pd3dDevice->Release(); g_pd3dDevice = nullptr; }
}

LRESULT WINAPI WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam)) return true;

    switch (msg) {
        case WM_GETMINMAXINFO: {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
            mmi->ptMinTrackSize.x = static_cast<LONG>(std::round(1020.0f * g_currentDpiScale));
            mmi->ptMinTrackSize.y = static_cast<LONG>(std::round(670.0f * g_currentDpiScale));
            return 0;
        }

        case WM_DPICHANGED: {
            const UINT newDpi = HIWORD(wParam);
            g_currentDpiScale = static_cast<float>(newDpi) / 96.0f;
            if (g_app) g_app->onDpiChanged(g_currentDpiScale);
            if (const RECT* suggested = reinterpret_cast<const RECT*>(lParam)) {
                SetWindowPos(hWnd, nullptr, suggested->left, suggested->top,
                             suggested->right - suggested->left, suggested->bottom - suggested->top,
                             SWP_NOZORDER | SWP_NOACTIVATE);
            }
            return 0;
        }

        case WM_SETFOCUS:
        case WM_KILLFOCUS:
        case WM_CANCELMODE:
        case WM_EXITMENULOOP:
            g_needKeyboardResync = true;
            break;

        case WM_ACTIVATE:
            if (LOWORD(wParam) == WA_INACTIVE || LOWORD(wParam) == WA_ACTIVE || LOWORD(wParam) == WA_CLICKACTIVE) {
                g_needKeyboardResync = true;
            }
            break;

        case WM_SIZE:
            if (wParam == SIZE_MINIMIZED) {
                g_windowVisible = false;
                return 0;
            }
            g_windowVisible = true;
            g_resizeWidth = static_cast<UINT>(LOWORD(lParam));
            g_resizeHeight = static_cast<UINT>(HIWORD(lParam));
            return 0;

        case WM_HOTKEY:
            if (wParam == spatial::kGlobalHotkeyId && g_app) {
                g_app->toggleSpatialEnabled(true);
            } else if (wParam == spatial::kPinnaHotkeyId && g_app) {
                g_app->cyclePinnaProfileHotkey(true);
            }
            return 0;

        case spatial::WM_SPATIAL_TRAY:
            if (g_app) {
                if (lParam == WM_LBUTTONDBLCLK || lParam == WM_LBUTTONUP) {
                    ShowWindow(hWnd, SW_RESTORE);
                    SetForegroundWindow(hWnd);
                    g_windowVisible = true;
                } else if (lParam == WM_RBUTTONUP) {
                    g_app->showTrayMenu();
                }
            }
            return 0;

        case WM_COMMAND:
            if (g_app) g_app->onTrayCommand(LOWORD(wParam));
            return 0;

        case WM_POWERBROADCAST:
            if (g_app) {
                if (wParam == PBT_APMSUSPEND) g_app->onPowerSuspend();
                else if (wParam == PBT_APMRESUMEAUTOMATIC || wParam == PBT_APMRESUMESUSPEND) g_app->onPowerResume();
            }
            return TRUE;

        case WM_SHOW_EXISTING:
            ShowWindow(hWnd, SW_RESTORE);
            SetForegroundWindow(hWnd);
            g_windowVisible = true;
            return 0;

        case WM_CLOSE:
            if (g_app && g_app->closeToTray() && !g_app->wantsExit()) {
                ShowWindow(hWnd, SW_HIDE);
                g_windowVisible = false;
                return 0;
            }
            DestroyWindow(hWnd);
            return 0;

        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;

        default:
            break;
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR lpCmdLine, int) {
    const bool cliMinimized = (lpCmdLine && wcsstr(lpCmdLine, L"--minimized") != nullptr);
    const bool cliSmokeTest = (lpCmdLine && wcsstr(lpCmdLine, L"--smoke-test") != nullptr);
    const bool cliMinSize   = cliSmokeTest && (lpCmdLine && wcsstr(lpCmdLine, L"--min-size") != nullptr);
    const bool cliSmokeOpenPopup = cliSmokeTest && (lpCmdLine && wcsstr(lpCmdLine, L"--smoke-open-hp-popup") != nullptr);
    const bool cliSmokeGreen     = cliSmokeTest && (lpCmdLine && wcsstr(lpCmdLine, L"--smoke-green") != nullptr);
    if (cliSmokeTest) {
        // Hard process-wide isolation: smoke tests NEVER read/write real user config.ini or HKCU Run!
        spatial::ConfigStore::setSmokeTestMode(true);
    }
    int cliStartPage = 0;
    int cliStartScene = -1;
    int cliEqTab = -1;
    int cliCalTab = -1;
    int cliSmokeEarWizard = -1;
    std::wstring cliSmokeShot;
    std::string cliSmokeHp;
    if (lpCmdLine) {
        if (const wchar_t* p = wcsstr(lpCmdLine, L"--page=")) {
            cliStartPage = std::clamp(_wtoi(p + 7), 0, static_cast<int>(spatial::AppPage::Count) - 1);
        }
        if (const wchar_t* p = wcsstr(lpCmdLine, L"--scene=")) {
            cliStartScene = std::clamp(_wtoi(p + 8), 0, static_cast<int>(spatial::SceneSlot::Count) - 1);
        }
        if (const wchar_t* p = wcsstr(lpCmdLine, L"--eq-tab=")) {
            cliEqTab = std::clamp(_wtoi(p + 9), 0, 2);
        }
        if (const wchar_t* p = wcsstr(lpCmdLine, L"--cal-tab=")) {
            cliCalTab = std::clamp(_wtoi(p + 10), 0, 1);
        }
        if (cliSmokeTest) {
            if (const wchar_t* p = wcsstr(lpCmdLine, L"--smoke-ear-wizard=")) {
                cliSmokeEarWizard = std::clamp(_wtoi(p + 19), 0, 5);
            }
            if (const wchar_t* p = wcsstr(lpCmdLine, L"--smoke-shot=")) {
                const wchar_t* s = p + 13;
                const wchar_t* e = s;
                while (*e && *e != L' ') ++e;
                cliSmokeShot.assign(s, e);
            }
            if (const wchar_t* p = wcsstr(lpCmdLine, L"--smoke-hp=")) {
                const wchar_t* s = p + 11;
                const wchar_t* e = s;
                while (*e && *e != L' ') ++e;
                cliSmokeHp = spatial::AudioDeviceManager::wideToUtf8(std::wstring(s, e));
                for (char& ch : cliSmokeHp) if (ch == '_') ch = ' ';
            }
        }
    }

    HANDLE hSingleMutex = nullptr;
    if (!cliSmokeTest) {
        hSingleMutex = CreateMutexW(nullptr, TRUE, L"Local\\SpatialStage_SingleInstance");
        if (GetLastError() == ERROR_ALREADY_EXISTS) {
            if (HWND existing = FindWindowW(kMainWindowClass, nullptr)) {
                PostMessageW(existing, WM_SHOW_EXISTING, 0, 0);
            }
            if (hSingleMutex) CloseHandle(hSingleMutex);
            return 0;
        }
    }

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    // CRITICAL: Win32 GUI + Shell_NotifyIconW + TrackPopupMenu + ShellExecuteW MUST use STA!
    // (Using MTA on the GUI/Tray thread causes cross-apartment deadlocks with Windows explorer.exe taskbar!)
    RoInitialize(RO_INIT_SINGLETHREADED);

    HICON appIcon = spatial::TrayAndHotkey::createAppIcon(true);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_CLASSDC;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInstance;
    wc.hIcon = appIcon;
    wc.hIconSm = appIcon;
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    wc.lpszClassName = kMainWindowClass;
    RegisterClassExW(&wc);

    const UINT sysDpi = GetDpiForSystem();
    g_currentDpiScale = static_cast<float>(sysDpi) / 96.0f;
    RECT wa{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    const int waW = std::max(800, static_cast<int>(wa.right - wa.left));
    const int waH = std::max(600, static_cast<int>(wa.bottom - wa.top));
    const int initW = cliMinSize ? static_cast<int>(std::round(1020.0f * g_currentDpiScale))
                                 : std::min(static_cast<int>(std::round(1320.0f * g_currentDpiScale)), waW - 24);
    const int initH = cliMinSize ? static_cast<int>(std::round(670.0f * g_currentDpiScale))
                                 : std::min(static_cast<int>(std::round(840.0f * g_currentDpiScale)), waH - 24);

    HWND hwnd = CreateWindowExW(0, kMainWindowClass, L"SpatialStage — 实时空间环绕声",
                                WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                                initW, initH, nullptr, nullptr, hInstance, nullptr);
    if (!hwnd) {
        RoUninitialize();
        if (hSingleMutex) CloseHandle(hSingleMutex);
        return 1;
    }

    // Refine scale using actual window monitor DPI!
    g_currentDpiScale = static_cast<float>(GetDpiForWindow(hwnd)) / 96.0f;

    BOOL darkMode = TRUE;
    DwmSetWindowAttribute(hwnd, 20, &darkMode, sizeof(darkMode));

    if (!CreateDeviceD3D(hwnd)) {
        CleanupDeviceD3D();
        DestroyWindow(hwnd);
        RoUninitialize();
        if (hSingleMutex) CloseHandle(hSingleMutex);
        return 1;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.IniFilename = nullptr;

    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_pd3dDevice, g_pd3dDeviceContext);

    // Load 3 crisp fonts at UNSCALED logical base size (21.0 dp) — FontScaleDpi handles DPI cleanly!
    spatial::UiFonts fonts{};
    ImFontConfig fc;
    fc.FontNo = 0;
    if (std::filesystem::exists("C:\\Windows\\Fonts\\msyh.ttc")) {
        fonts.regular = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\msyh.ttc", 21.0f, &fc);
    } else if (std::filesystem::exists("C:\\Windows\\Fonts\\segoeui.ttf")) {
        fonts.regular = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", 21.0f);
    }
    if (std::filesystem::exists("C:\\Windows\\Fonts\\msyhbd.ttc")) {
        fonts.bold = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\msyhbd.ttc", 21.0f, &fc);
    } else {
        fonts.bold = fonts.regular;
    }
    if (std::filesystem::exists("C:\\Windows\\Fonts\\CascadiaMono.ttf")) {
        fonts.mono = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\CascadiaMono.ttf", 19.0f);
        if (std::filesystem::exists("C:\\Windows\\Fonts\\msyh.ttc")) {
            ImFontConfig fcMerge;
            fcMerge.FontNo = 0;
            fcMerge.MergeMode = true;
            io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\msyh.ttc", 19.0f, &fcMerge);
        }
    } else if (std::filesystem::exists("C:\\Windows\\Fonts\\consola.ttf")) {
        fonts.mono = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\consola.ttf", 19.0f);
        if (std::filesystem::exists("C:\\Windows\\Fonts\\msyh.ttc")) {
            ImFontConfig fcMerge;
            fcMerge.FontNo = 0;
            fcMerge.MergeMode = true;
            io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\msyh.ttc", 19.0f, &fcMerge);
        }
    } else {
        fonts.mono = fonts.regular;
    }

    spatial::SpatialStageApp app;
    g_app = &app;
    app.initialize(hwnd, hInstance, g_currentDpiScale, fonts, cliSmokeTest);
    if (cliSmokeGreen) app.smokeForceGreenMode();
    if (cliStartScene >= 0) app.selectScene(static_cast<spatial::SceneSlot>(cliStartScene), false, false);
    if (cliStartPage > 0) app.setActivePage(static_cast<spatial::AppPage>(cliStartPage));
    if (cliEqTab >= 0) {
        if (cliEqTab == 2) {
            app.setActivePage(spatial::AppPage::Hearing);
        } else {
            app.setActivePage(spatial::AppPage::Equalizer);
            app.setEqSubTab(cliEqTab);
        }
    } else if (cliCalTab >= 0) {
        if (cliCalTab == 1) {
            app.setActivePage(spatial::AppPage::Hearing);
        } else {
            app.setActivePage(spatial::AppPage::Equalizer);
            app.setEqSubTab(static_cast<int>(spatial::EqSubTab::Headphone));
        }
    }
    if (cliSmokeTest && !cliSmokeHp.empty()) app.smokeSelectHeadphoneByQuery(cliSmokeHp);
    if (cliSmokeOpenPopup) app.smokeRequestOpenHpPopup();
    if (cliSmokeTest && cliSmokeEarWizard >= 0) app.smokeOpenEarWizard(cliSmokeEarWizard);

    if (!cliSmokeTest && (cliMinimized || app.startMinimized())) {
        ShowWindow(hwnd, SW_HIDE);
        g_windowVisible = false;
    } else {
        ShowWindow(hwnd, SW_SHOWDEFAULT);
        UpdateWindow(hwnd);
        g_windowVisible = true;
    }

    SetTimer(hwnd, 1, 200, nullptr);
    const ULONGLONG startTick = GetTickCount64();
    int smokeFrameCount = 0;
    bool smokeShotTaken = false;
    UINT cachedSyncInterval = cliSmokeTest ? 1u : queryMonitorSyncInterval(hwnd);
    ULONGLONG lastHzCheckTick = startTick;
    LARGE_INTEGER qpcFreq{}, lastPresentQpc{};
    QueryPerformanceFrequency(&qpcFreq);
    QueryPerformanceCounter(&lastPresentQpc);

    bool done = false;
    while (!done) {
        MSG msg;
        if (!g_windowVisible) {
            BOOL r = GetMessageW(&msg, nullptr, 0, 0);
            if (r <= 0) break;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            app.tickPeriodic(false);
            continue;
        }

        while (PeekMessageW(&msg, nullptr, 0U, 0U, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT) done = true;
        }
        if (done) break;

        app.tickPeriodic(true);

        if (cliSmokeTest && (GetTickCount64() - startTick) > 2600) {
            app.requestExit();
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
        }

        if (g_resizeWidth != 0 && g_resizeHeight != 0) {
            CleanupRenderTarget();
            g_pSwapChain->ResizeBuffers(0, g_resizeWidth, g_resizeHeight, DXGI_FORMAT_UNKNOWN, 0);
            g_resizeWidth = g_resizeHeight = 0;
            CreateRenderTarget();
        }

        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();

        // Guard against OS-swallowed WM_KEYUP (e.g. Alt+Tab / Win+Tab / elevated overlays leaving
        // ImGuiKey_Tab or ImGuiMod_* stuck down -> 20 Hz InputText ping-pong!).
        {
            const bool isFg = (GetForegroundWindow() == hwnd);
            auto physDown = [isFg](int vk) noexcept -> bool {
                return isFg && ((GetAsyncKeyState(vk) & 0x8000) != 0);
            };
            auto releaseIfStuck = [&](ImGuiKey key, int vk) {
                if ((g_needKeyboardResync || ImGui::IsKeyDown(key)) && !physDown(vk)) {
                    io.AddKeyEvent(key, false);
                }
            };
            releaseIfStuck(ImGuiKey_Tab, VK_TAB);
            releaseIfStuck(ImGuiKey_LeftAlt, VK_LMENU);
            releaseIfStuck(ImGuiKey_RightAlt, VK_RMENU);
            releaseIfStuck(ImGuiKey_LeftCtrl, VK_LCONTROL);
            releaseIfStuck(ImGuiKey_RightCtrl, VK_RCONTROL);
            releaseIfStuck(ImGuiKey_LeftShift, VK_LSHIFT);
            releaseIfStuck(ImGuiKey_RightShift, VK_RSHIFT);
            releaseIfStuck(ImGuiKey_LeftSuper, VK_LWIN);
            releaseIfStuck(ImGuiKey_RightSuper, VK_RWIN);
            // Dear ImGui 1.93+: io.KeyAlt/KeyCtrl/KeyShift/KeySuper come exclusively from ImGuiMod_*!
            if ((g_needKeyboardResync || io.KeyAlt)   && !physDown(VK_MENU))                     io.AddKeyEvent(ImGuiMod_Alt, false);
            if ((g_needKeyboardResync || io.KeyCtrl)  && !physDown(VK_CONTROL))                  io.AddKeyEvent(ImGuiMod_Ctrl, false);
            if ((g_needKeyboardResync || io.KeyShift) && !physDown(VK_SHIFT))                    io.AddKeyEvent(ImGuiMod_Shift, false);
            if ((g_needKeyboardResync || io.KeySuper) && !physDown(VK_LWIN) && !physDown(VK_RWIN)) io.AddKeyEvent(ImGuiMod_Super, false);
            if (!isFg) {
                for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_NamedKey_END; ++k) {
                    const ImGuiKey ik = static_cast<ImGuiKey>(k);
                    if (ik >= ImGuiKey_MouseLeft && ik <= ImGuiKey_MouseWheelY) continue;
                    if (ImGui::IsKeyDown(ik)) io.AddKeyEvent(ik, false);
                }
            }
            g_needKeyboardResync = false;
        }

        ImGui::NewFrame();

        app.renderUi(io.DisplaySize.x, io.DisplaySize.y);

        ImGui::Render();
        const float clearCol[4] = { 0.043f, 0.051f, 0.082f, 1.0f };
        g_pd3dDeviceContext->OMSetRenderTargets(1, &g_mainRenderTargetView, nullptr);
        g_pd3dDeviceContext->ClearRenderTargetView(g_mainRenderTargetView, clearCol);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());

        if (cliSmokeTest && !cliSmokeShot.empty() && !smokeShotTaken && ++smokeFrameCount >= 5) {
            smokeShotTaken = true;
            ID3D11Texture2D* backBuf = nullptr;
            if (SUCCEEDED(g_pSwapChain->GetBuffer(0, IID_PPV_ARGS(&backBuf))) && backBuf) {
                D3D11_TEXTURE2D_DESC desc{};
                backBuf->GetDesc(&desc);
                D3D11_TEXTURE2D_DESC stDesc = desc;
                stDesc.Usage = D3D11_USAGE_STAGING;
                stDesc.BindFlags = 0;
                stDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                stDesc.MiscFlags = 0;
                ID3D11Texture2D* staging = nullptr;
                if (SUCCEEDED(g_pd3dDevice->CreateTexture2D(&stDesc, nullptr, &staging)) && staging) {
                    g_pd3dDeviceContext->CopyResource(staging, backBuf);
                    D3D11_MAPPED_SUBRESOURCE mapped{};
                    if (SUCCEEDED(g_pd3dDeviceContext->Map(staging, 0, D3D11_MAP_READ, 0, &mapped))) {
                        const uint32_t w = desc.Width, h = desc.Height;
                        const uint32_t rowBytes = (w * 3u + 3u) & ~3u;
                        const uint32_t imgBytes = rowBytes * h;
                        BITMAPFILEHEADER bfh{};
                        bfh.bfType = 0x4D42;
                        bfh.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
                        bfh.bfSize = bfh.bfOffBits + imgBytes;
                        BITMAPINFOHEADER bih{};
                        bih.biSize = sizeof(BITMAPINFOHEADER);
                        bih.biWidth = static_cast<LONG>(w);
                        bih.biHeight = -static_cast<LONG>(h); // top-down
                        bih.biPlanes = 1;
                        bih.biBitCount = 24;
                        std::ofstream ofs(cliSmokeShot, std::ios::binary | std::ios::trunc);
                        if (ofs) {
                            ofs.write(reinterpret_cast<const char*>(&bfh), sizeof(bfh));
                            ofs.write(reinterpret_cast<const char*>(&bih), sizeof(bih));
                            std::vector<uint8_t> row(rowBytes, 0);
                            for (uint32_t y = 0; y < h; ++y) {
                                const auto* src = static_cast<const uint8_t*>(mapped.pData) + y * mapped.RowPitch;
                                for (uint32_t x = 0; x < w; ++x) {
                                    row[x * 3 + 0] = src[x * 4 + 2]; // B
                                    row[x * 3 + 1] = src[x * 4 + 1]; // G
                                    row[x * 3 + 2] = src[x * 4 + 0]; // R
                                }
                                ofs.write(reinterpret_cast<const char*>(row.data()), static_cast<std::streamsize>(rowBytes));
                            }
                        }
                        g_pd3dDeviceContext->Unmap(staging, 0);
                    }
                    staging->Release();
                }
                backBuf->Release();
            }
            app.requestExit();
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
        }

        if (!cliSmokeTest) {
            const ULONGLONG nowTick = GetTickCount64();
            if (nowTick - lastHzCheckTick >= 2000) {
                cachedSyncInterval = queryMonitorSyncInterval(hwnd);
                lastHzCheckTick = nowTick;
            }
        }

        const bool isFocused = (GetForegroundWindow() == hwnd);
        const bool keepSmooth = isFocused || app.needsSmoothRefresh();
        const HRESULT presentHr = g_pSwapChain->Present(cachedSyncInterval, 0);

        LARGE_INTEGER nowQpc{};
        QueryPerformanceCounter(&nowQpc);
        const double frameMs = (qpcFreq.QuadPart > 0)
            ? (static_cast<double>(nowQpc.QuadPart - lastPresentQpc.QuadPart) * 1000.0 /
               static_cast<double>(qpcFreq.QuadPart))
            : 16.0;
        lastPresentQpc = nowQpc;

        if (presentHr == DXGI_STATUS_OCCLUDED) {
            // Window completely hidden behind fullscreen app or locked desktop -> ultra-low power
            MsgWaitForMultipleObjectsEx(0, nullptr, 50, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        } else if (!cliSmokeTest && !keepSmooth) {
            // Unfocused on static pages (Settings/Apps/Advanced/EQ) -> gentle low-power throttle,
            // waking immediately on mouse/keyboard interaction while visible Soundstage/Workshop radar stays smooth!
            MsgWaitForMultipleObjectsEx(0, nullptr, 30, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        } else if (!cliSmokeTest && frameMs < 4.0) {
            // Safety guard ONLY if GPU driver globally forces VSync OFF (prevents 1000+ FPS runaway spin!)
            MsgWaitForMultipleObjectsEx(0, nullptr, 10, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        }
    }

    KillTimer(hwnd, 1);
    // CRITICAL SHUTDOWN ORDER: Detach tray icon + OSD + destroy HWND FIRST so Windows
    // explorer.exe taskbar can NEVER send synchronous messages while audio threads stop!
    app.detachShellUi();
    g_app = nullptr;

    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();

    CleanupDeviceD3D();
    DestroyWindow(hwnd);
    UnregisterClassW(kMainWindowClass, hInstance);
    if (appIcon) DestroyIcon(appIcon);

    // Now safely stop MTA control worker, restore Global Mode default device, stop WASAPI & watchdog!
    app.shutdown();
    RoUninitialize();
    if (hSingleMutex) CloseHandle(hSingleMutex);
    return 0;
}
