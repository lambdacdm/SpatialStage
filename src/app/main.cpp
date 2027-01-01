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
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "app/gui_app.h"
#include "app/ui_widgets.h"
#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"
#include "imgui_internal.h"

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
bool                    g_justBecameVisible = false;
bool                    g_needKeyboardResync = false;
float                   g_currentDpiScale = 1.0f;
spatial::SpatialStageApp* g_app = nullptr;
bool                    g_sessionEnded = false;
bool                    g_isOsShutdown = false;
bool                    g_shutdownReasonCreated = false;

constexpr wchar_t kMainWindowClass[] = L"SpatialStage_MainWindow";
constexpr UINT WM_SHOW_EXISTING = WM_APP + 202;

// Zero-copy read-only Win32 memory-mapped font view.
// Closes hFile & hMapping immediately after MapViewOfFile; UnmapViewOfFile runs strictly in
// destructor (MUST outlive ImGui::DestroyContext() since ImGui 1.93+ rasterizes glyphs on demand!).
class MappedFontView {
public:
    MappedFontView() = default;
    ~MappedFontView() { reset(); }
    MappedFontView(const MappedFontView&) = delete;
    MappedFontView& operator=(const MappedFontView&) = delete;
    MappedFontView(MappedFontView&& o) noexcept : view_(o.view_), size_(o.size_) {
        o.view_ = nullptr;
        o.size_ = 0;
    }
    MappedFontView& operator=(MappedFontView&& o) noexcept {
        if (this != &o) {
            reset();
            view_ = o.view_;
            size_ = o.size_;
            o.view_ = nullptr;
            o.size_ = 0;
        }
        return *this;
    }

    bool open(const wchar_t* path) noexcept {
        reset();
        HANDLE hFile = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                                   nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hFile == INVALID_HANDLE_VALUE) return false;

        LARGE_INTEGER fileSize{};
        if (!GetFileSizeEx(hFile, &fileSize) ||
            fileSize.QuadPart <= 100 ||
            fileSize.QuadPart > 256LL * 1024LL * 1024LL) {
            CloseHandle(hFile);
            return false;
        }

        HANDLE hMap = CreateFileMappingW(hFile, nullptr, PAGE_READONLY, 0, 0, nullptr);
        CloseHandle(hFile);
        if (!hMap) return false;

        void* ptr = MapViewOfFile(hMap, FILE_MAP_READ, 0, 0, 0);
        CloseHandle(hMap);
        if (!ptr) return false;

        view_ = ptr;
        size_ = static_cast<size_t>(fileSize.QuadPart);
        return true;
    }

    void reset() noexcept {
        if (view_) {
            UnmapViewOfFile(view_);
            view_ = nullptr;
            size_ = 0;
        }
    }

    void* data() const noexcept { return view_; }
    int sizeInt() const noexcept { return static_cast<int>(size_); }
    bool valid() const noexcept { return view_ != nullptr && size_ > 0; }

private:
    void* view_ = nullptr;
    size_t size_ = 0;
};

// Classify Win32 messages that represent real UI input/window/async state changes.
// WM_TIMER deliberately returns false so our 200 ms periodic heartbeat never breaks 0-FPS idle sleep!
bool shouldArmSettleFrames(UINT msg) noexcept {
    if (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) return true;
    if (msg >= WM_KEYFIRST && msg <= WM_KEYLAST) return true;
    if (msg >= WM_IME_STARTCOMPOSITION && msg <= WM_IME_KEYLAST) return true;
    switch (msg) {
        case WM_NCMOUSEMOVE:
        case WM_MOUSELEAVE:
        case WM_NCMOUSELEAVE:
        case WM_INPUTLANGCHANGE:
        case WM_PAINT:
        case WM_SIZE:
        case WM_MOVE:
        case WM_WINDOWPOSCHANGED:
        case WM_DPICHANGED:
        case WM_SETFOCUS:
        case WM_KILLFOCUS:
        case WM_ACTIVATE:
        case WM_ACTIVATEAPP:
        case WM_SHOWWINDOW:
        case WM_DISPLAYCHANGE:
        case WM_HOTKEY:
        case WM_COMMAND:
        case WM_POWERBROADCAST:
        case WM_CAPTURECHANGED:
        case WM_CANCELMODE:
        case WM_EXITMENULOOP:
        case WM_SHOW_EXISTING:
        case spatial::WM_SPATIAL_TRAY:
        case spatial::WM_SPATIAL_UI_WAKE:
            return true;
        default:
            return false;
    }
}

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
            if (!g_windowVisible) g_justBecameVisible = true;
            g_windowVisible = true;
            g_resizeWidth = static_cast<UINT>(LOWORD(lParam));
            g_resizeHeight = static_cast<UINT>(HIWORD(lParam));
            return 0;

        case spatial::WM_SPATIAL_UI_WAKE:
            if (g_app && !g_sessionEnded) g_app->ackUiWake();
            return 0;

        case WM_HOTKEY:
            if (g_app && !g_sessionEnded) {
                if (wParam == spatial::kGlobalHotkeyId) {
                    g_app->toggleSpatialEnabled(true);
                } else if (wParam == spatial::kDevAbHotkeyId) {
                    g_app->onDevAbGlobalHotkey();
                }
            }
            return 0;

        case spatial::WM_SPATIAL_TRAY:
            if (g_app && !g_sessionEnded) {
                if (lParam == WM_LBUTTONDBLCLK || lParam == WM_LBUTTONUP) {
                    ShowWindow(hWnd, SW_RESTORE);
                    SetForegroundWindow(hWnd);
                    g_windowVisible = true;
                    g_justBecameVisible = true;
                } else if (lParam == WM_RBUTTONUP) {
                    g_app->showTrayMenu();
                }
            }
            return 0;

        case WM_COMMAND:
            if (g_app && !g_sessionEnded) g_app->onTrayCommand(LOWORD(wParam));
            return 0;

        case WM_POWERBROADCAST:
            if (g_app && !g_sessionEnded) {
                if (wParam == PBT_APMSUSPEND) g_app->onPowerSuspend();
                else if (wParam == PBT_APMRESUMEAUTOMATIC || wParam == PBT_APMRESUMESUSPEND) g_app->onPowerResume();
            }
            return TRUE;

        case WM_SHOW_EXISTING:
            if (!g_sessionEnded) {
                ShowWindow(hWnd, SW_RESTORE);
                SetForegroundWindow(hWnd);
                g_windowVisible = true;
                g_justBecameVisible = true;
            }
            return 0;

        case WM_QUERYENDSESSION:
            // Register BSDR reason during WM_QUERYENDSESSION (required for hidden tray windows!)
            // and return TRUE immediately without mutating state (shutdown may still be cancelled!).
            if (g_app && !g_sessionEnded && !g_shutdownReasonCreated) {
                g_shutdownReasonCreated =
                    (ShutdownBlockReasonCreate(hWnd, L"正在还原系统与应用音频路由...") != FALSE);
            }
            return TRUE;

        case WM_ENDSESSION:
            if (wParam == FALSE) {
                // Another application or the user cancelled shutdown: release block reason & keep running!
                if (g_shutdownReasonCreated) {
                    ShutdownBlockReasonDestroy(hWnd);
                    g_shutdownReasonCreated = false;
                }
                return 0;
            }
            // Genuine OS shutdown/logoff or Restart Manager (ENDSESSION_CLOSEAPP):
            // Synchronously restore Global Mode default device + per-app routes + HKCU registry
            // BEFORE returning 0 (CSRSS terminates the process right after WM_ENDSESSION returns!).
            if (!g_sessionEnded) {
                g_sessionEnded = true;
                g_isOsShutdown = ((lParam & ENDSESSION_CLOSEAPP) == 0);
                if (g_app) {
                    g_app->onSystemShutdown(g_isOsShutdown);
                }
            }
            if (g_shutdownReasonCreated) {
                ShutdownBlockReasonDestroy(hWnd);
                g_shutdownReasonCreated = false;
            }
            KillTimer(hWnd, 1);
            EndMenu();
            PostQuitMessage(0);
            return 0;

        case WM_CLOSE:
            if (g_app && g_app->closeToTray() && !g_app->wantsExit() && !g_sessionEnded) {
                ShowWindow(hWnd, SW_HIDE);
                g_windowVisible = false;
                return 0;
            }
            DestroyWindow(hWnd);
            return 0;

        case WM_DESTROY:
            if (g_shutdownReasonCreated) {
                ShutdownBlockReasonDestroy(hWnd);
                g_shutdownReasonCreated = false;
            }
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
    const bool cliBigSize   = cliSmokeTest && (lpCmdLine && wcsstr(lpCmdLine, L"--big-size") != nullptr);
    const bool cliSmokeOpenPopup = cliSmokeTest && (lpCmdLine && wcsstr(lpCmdLine, L"--smoke-open-hp-popup") != nullptr);
    const bool cliSmokeOpenPresetLib = cliSmokeTest && (lpCmdLine && wcsstr(lpCmdLine, L"--smoke-open-preset-lib") != nullptr);
    int cliSmokePresetLibTab = -1;
    const bool cliSmokeGreen     = cliSmokeTest && (lpCmdLine && wcsstr(lpCmdLine, L"--smoke-green") != nullptr);
    const bool cliSmokeStageAdv  = cliSmokeTest && (lpCmdLine && wcsstr(lpCmdLine, L"--smoke-stage-adv") != nullptr);
    const bool cliSmokeEqOff     = cliSmokeTest && (lpCmdLine && wcsstr(lpCmdLine, L"--smoke-eq-off") != nullptr);
    const bool cliSmokeDevMode   = cliSmokeTest && (lpCmdLine && wcsstr(lpCmdLine, L"--smoke-dev-mode") != nullptr);
    const bool cliSmokeDevLab    = cliSmokeTest && (lpCmdLine && wcsstr(lpCmdLine, L"--smoke-dev-lab") != nullptr);
    const bool cliSmokeDevProto  = cliSmokeTest && (lpCmdLine && (wcsstr(lpCmdLine, L"--smoke-dev-proto") != nullptr ||
                                                                  wcsstr(lpCmdLine, L"--smoke-dev-0db") != nullptr));
    if (cliSmokeTest) {
        // Hard process-wide isolation: smoke tests NEVER read/write real user config.ini or HKCU Run!
        spatial::ConfigStore::setSmokeTestMode(true);
    }
    int cliStartPage = 0;
    int cliStartScene = -1;
    int cliEqTab = -1;
    int cliCalTab = -1;
    int cliSmokeEarWizard = -1;
    int cliSmokeEqPreset = -1;
    int cliSmokeEqBand = -2;
    int cliSmokeEqAutoLoud = -1;
    int cliSmokeRoom = -1;
    float cliSmokeDist = -1.0f;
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
            if (const wchar_t* p = wcsstr(lpCmdLine, L"--smoke-eq-preset=")) {
                cliSmokeEqPreset = std::clamp(_wtoi(p + 18), 0, static_cast<int>(spatial::EqPresetId::Count) - 1);
            }
            if (const wchar_t* p = wcsstr(lpCmdLine, L"--smoke-eq-band=")) {
                cliSmokeEqBand = std::clamp(_wtoi(p + 16), -1, 15);
            }
            if (const wchar_t* p = wcsstr(lpCmdLine, L"--smoke-eq-autoloud=")) {
                cliSmokeEqAutoLoud = std::clamp(_wtoi(p + 20), 0, 1);
            }
            if (const wchar_t* p = wcsstr(lpCmdLine, L"--smoke-preset-lib-tab=")) {
                cliSmokePresetLibTab = std::clamp(_wtoi(p + 23), 0, 2);
            }
            if (const wchar_t* p = wcsstr(lpCmdLine, L"--smoke-room=")) {
                cliSmokeRoom = std::clamp(_wtoi(p + 13), 0, static_cast<int>(spatial::VirtualRoom::Count) - 1);
            }
            if (const wchar_t* p = wcsstr(lpCmdLine, L"--smoke-dist=")) {
                cliSmokeDist = static_cast<float>(_wtof(p + 13));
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
    if (!cliSmokeTest) {
        // Shut down STRICTLY BEFORE normal apps like Spotify/games (0x280) and our watchdog (0x100)
        // so WM_ENDSESSION clears both audiosrv's live-PID cache AND HKCU DefaultEndpoint cleanly!
        SetProcessShutdownParameters(0x380, SHUTDOWN_NORETRY);
    }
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
                                 : (cliBigSize ? std::min(static_cast<int>(std::round(1600.0f * g_currentDpiScale)), waW - 24)
                                               : std::min(static_cast<int>(std::round(1320.0f * g_currentDpiScale)), waW - 24));
    const int initH = cliMinSize ? static_cast<int>(std::round(670.0f * g_currentDpiScale))
                                 : (cliBigSize ? std::min(static_cast<int>(std::round(980.0f * g_currentDpiScale)), waH - 24)
                                               : std::min(static_cast<int>(std::round(840.0f * g_currentDpiScale)), waH - 24));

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

    // Declare read-only memory-mapped font views BEFORE ImGui::CreateContext() so C++ LIFO
    // destruction unmaps views strictly AFTER ImGui::DestroyContext() (zero on-demand glyph UAF!).
    std::vector<MappedFontView> mappedFonts;
    mappedFonts.reserve(4);
    auto mapFontView = [&](const wchar_t* path) -> const MappedFontView* {
        MappedFontView mv;
        if (!mv.open(path)) return nullptr;
        mappedFonts.push_back(std::move(mv));
        return &mappedFonts.back();
    };
    auto addMappedFont = [&](ImFontAtlas* atlas, const MappedFontView* mv, float sizePx,
                             const char* debugName, int fontNo = 0, bool mergeMode = false) -> ImFont* {
        if (!atlas || !mv || !mv->valid()) return nullptr;
        ImFontConfig cfg;
        cfg.FontNo = fontNo;
        cfg.MergeMode = mergeMode;
        cfg.FontDataOwnedByAtlas = false; // Read-only OS file mapping — NEVER free() via ImGui!
        if (debugName) {
            std::snprintf(cfg.Name, sizeof(cfg.Name), "%s, %.0fpx", debugName, sizePx);
        }
        return atlas->AddFontFromMemoryTTF(mv->data(), mv->sizeInt(), sizePx, &cfg);
    };

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.IniFilename = nullptr;

    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_pd3dDevice, g_pd3dDeviceContext);

    // Zero-copy read-only memory-mapped font loading at UNSCALED logical base size (21.0 dp):
    // shares ONE msyh.ttc mapping between regular & mono CJK merge (~60 MB private commit saved!).
    spatial::UiFonts fonts{};
    const MappedFontView* msyhView = mapFontView(L"C:\\Windows\\Fonts\\msyh.ttc");
    if (msyhView) {
        fonts.regular = addMappedFont(io.Fonts, msyhView, 21.0f, "msyh.ttc", 0, false);
    } else if (const MappedFontView* segoeView = mapFontView(L"C:\\Windows\\Fonts\\segoeui.ttf")) {
        fonts.regular = addMappedFont(io.Fonts, segoeView, 21.0f, "segoeui.ttf", 0, false);
    }
    if (!fonts.regular) {
        fonts.regular = io.Fonts->AddFontDefault();
    }

    if (const MappedFontView* msyhBdView = mapFontView(L"C:\\Windows\\Fonts\\msyhbd.ttc")) {
        fonts.bold = addMappedFont(io.Fonts, msyhBdView, 21.0f, "msyhbd.ttc", 0, false);
    }
    if (!fonts.bold) {
        fonts.bold = fonts.regular;
    }

    if (const MappedFontView* cascadiaView = mapFontView(L"C:\\Windows\\Fonts\\CascadiaMono.ttf")) {
        fonts.mono = addMappedFont(io.Fonts, cascadiaView, 19.0f, "CascadiaMono.ttf", 0, false);
        if (fonts.mono && msyhView) {
            addMappedFont(io.Fonts, msyhView, 19.0f, "msyh.ttc (mono-merge)", 0, true);
        }
    } else if (const MappedFontView* consolaView = mapFontView(L"C:\\Windows\\Fonts\\consola.ttf")) {
        fonts.mono = addMappedFont(io.Fonts, consolaView, 19.0f, "consola.ttf", 0, false);
        if (fonts.mono && msyhView) {
            addMappedFont(io.Fonts, msyhView, 19.0f, "msyh.ttc (mono-merge)", 0, true);
        }
    }
    if (!fonts.mono) {
        fonts.mono = fonts.regular;
    }

    auto app = std::make_unique<spatial::SpatialStageApp>();
    g_app = app.get();
    app->initialize(hwnd, hInstance, g_currentDpiScale, fonts, cliSmokeTest);
    if (cliSmokeGreen) app->smokeForceGreenMode();
    if (cliStartScene >= 0) app->selectScene(static_cast<spatial::SceneSlot>(cliStartScene), false, false);
    if (cliStartPage > 0) app->setActivePage(static_cast<spatial::AppPage>(cliStartPage));
    if (cliEqTab >= 0) {
        if (cliEqTab == 2) {
            app->setActivePage(spatial::AppPage::Hearing);
        } else {
            app->setActivePage(spatial::AppPage::Equalizer);
            app->setEqSubTab(cliEqTab);
        }
    } else if (cliCalTab >= 0) {
        if (cliCalTab == 1) {
            app->setActivePage(spatial::AppPage::Hearing);
        } else {
            app->setActivePage(spatial::AppPage::Equalizer);
            app->setEqSubTab(static_cast<int>(spatial::EqSubTab::Headphone));
        }
    }
    if (cliSmokeTest && !cliSmokeHp.empty()) app->smokeSelectHeadphoneByQuery(cliSmokeHp);
    if (cliSmokeTest && cliSmokeEqPreset >= 0) {
        app->smokeApplyEqPreset(static_cast<spatial::EqPresetId>(cliSmokeEqPreset));
    }
    if (cliSmokeTest && cliSmokeEqBand >= -1) app->smokeSelectEqBand(cliSmokeEqBand);
    if (cliSmokeTest && cliSmokeEqAutoLoud >= 0) app->smokeSetEqAutoLoud(cliSmokeEqAutoLoud != 0);
    if (cliSmokeEqOff) app->smokeSetEqMasterOff();
    if (cliSmokeOpenPopup) app->smokeRequestOpenHpPopup();
    if (cliSmokeOpenPresetLib) app->smokeRequestOpenPresetLib(cliSmokePresetLibTab);
    if (cliSmokeStageAdv) app->smokeOpenSoundstageAdv();
    if (cliSmokeDevMode || cliSmokeDevLab || cliSmokeDevProto) {
        app->smokeEnableDevMode(cliSmokeDevMode || cliSmokeDevLab, cliSmokeDevLab, cliSmokeDevProto);
    }
    if (cliSmokeTest && cliSmokeRoom >= 0) {
        const auto vr = static_cast<spatial::VirtualRoom>(cliSmokeRoom);
        const float d = (cliSmokeDist > 0.0f) ? cliSmokeDist : spatial::virtualRoomDefaultDistanceM(vr);
        app->smokeSetRoomAndDist(vr, d);
    }
    if (cliSmokeTest && cliSmokeEarWizard >= 0) app->smokeOpenEarWizard(cliSmokeEarWizard);

    if (!cliSmokeTest && (cliMinimized || app->startMinimized())) {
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

    // 3-tier smart frame pacing state:
    //   Tier 1: smooth VSync (input/animations/active radar/workshop/hearing test)
    //   Tier 2: 100..120 ms polling (text caret blink, focused Apps/Diagnostics telemetry, silent Soundstage onset)
    //   Tier 3: true 0-FPS idle sleep (200 ms MsgWait skipping ImGui/D3D11 completely!)
    int settleFrames = 6;
    bool idleGateActive = false;
    bool skippedIdleFrames = false;
    bool lastRenderedValid = false;
    spatial::UiFrameFingerprint lastRenderedFp{};
    ULONGLONG lastRenderTickMs = startTick;

    bool done = false;
    while (!done) {
        MSG msg;
        if (g_sessionEnded) break;

        if (!g_windowVisible) {
            skippedIdleFrames = true;
            BOOL r = GetMessageW(&msg, nullptr, 0, 0);
            if (r <= 0) break;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (!g_sessionEnded) app->tickPeriodic(false);
            continue;
        }

        while (PeekMessageW(&msg, nullptr, 0U, 0U, PM_REMOVE)) {
            if (shouldArmSettleFrames(msg.message)) {
                settleFrames = std::max(settleFrames, 4);
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT) done = true;
        }
        if (done || g_sessionEnded) break;

        if (g_justBecameVisible) {
            g_justBecameVisible = false;
            settleFrames = std::max(settleFrames, 4);
        }

        app->tickPeriodic(true);

        if (cliSmokeTest && (GetTickCount64() - startTick) > 2600) {
            app->requestExit();
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
        }

        // True 0-FPS Idle Gate: when static and no input/state/motion change occurred, skip ImGui & D3D11!
        if (!cliSmokeTest && idleGateActive) {
            const bool isFocused = (GetForegroundWindow() == hwnd);
            const ULONGLONG nowMs = GetTickCount64();
            const bool wantCaretPoll = isFocused && io.WantTextInput;
            const bool wantDiagPoll  = isFocused && (app->activePage() == spatial::AppPage::AppsGlobal);
            const DWORD periodicRenderMs = wantCaretPoll ? 120u : (wantDiagPoll ? 100u : 0u);
            const bool periodicRenderDue = (periodicRenderMs > 0u) && ((nowMs - lastRenderTickMs) >= periodicRenderMs);
            const spatial::UiFrameFingerprint curFp = app->computeUiFrameFingerprint();
            const bool fpChanged = !lastRenderedValid || !(curFp == lastRenderedFp);
            const bool needRender = (settleFrames > 0) ||
                                    (g_resizeWidth != 0 && g_resizeHeight != 0) ||
                                    fpChanged ||
                                    app->hasActiveVisualMotion() ||
                                    periodicRenderDue;
            if (!needRender) {
                skippedIdleFrames = true;
                DWORD waitMs = 200u;
                if (wantDiagPoll || app->activePage() == spatial::AppPage::Soundstage) waitMs = 100u;
                else if (wantCaretPoll) waitMs = 120u;
                MsgWaitForMultipleObjectsEx(0, nullptr, waitMs, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
                continue;
            }
            if (fpChanged && settleFrames < 2) {
                settleFrames = 2;
            }
            idleGateActive = false;
        }

        if (g_resizeWidth != 0 && g_resizeHeight != 0) {
            CleanupRenderTarget();
            g_pSwapChain->ResizeBuffers(0, g_resizeWidth, g_resizeHeight, DXGI_FORMAT_UNKNOWN, 0);
            g_resizeWidth = g_resizeHeight = 0;
            CreateRenderTarget();
        }

        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();

        // Clamp io.DeltaTime right after ImGui_ImplWin32_NewFrame so waking from a 0-FPS idle gap
        // NEVER teleports toggle slides, tooltip fades, or hover timers!
        if (skippedIdleFrames) {
            io.DeltaTime = 1.0f / 60.0f;
            skippedIdleFrames = false;
        } else {
            io.DeltaTime = std::clamp(io.DeltaTime, 1.0f / 1000.0f, 0.05f);
        }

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

        spatial::ui::BeginWidgetAnimFrame();
        ImGui::NewFrame();

        app->renderUi(io.DisplaySize.x, io.DisplaySize.y);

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
            app->requestExit();
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
        }

        const ULONGLONG nowTick = GetTickCount64();
        if (!cliSmokeTest && (nowTick - lastHzCheckTick >= 2000)) {
            cachedSyncInterval = queryMonitorSyncInterval(hwnd);
            lastHzCheckTick = nowTick;
        }

        const HRESULT presentHr = g_pSwapChain->Present(cachedSyncInterval, 0);
        lastRenderedFp = app->computeUiFrameFingerprint();
        lastRenderedValid = true;
        lastRenderTickMs = nowTick;
        if (settleFrames > 0) --settleFrames;

        LARGE_INTEGER nowQpc{};
        QueryPerformanceCounter(&nowQpc);
        const double frameMs = (qpcFreq.QuadPart > 0)
            ? (static_cast<double>(nowQpc.QuadPart - lastPresentQpc.QuadPart) * 1000.0 /
               static_cast<double>(qpcFreq.QuadPart))
            : 16.0;
        lastPresentQpc = nowQpc;

        if (!cliSmokeTest) {
            const bool isFocused = (GetForegroundWindow() == hwnd);
            ImGuiContext* g = ImGui::GetCurrentContext();
            const bool dimTransitioning = g && (g->DimBgRatio > 0.0f && g->DimBgRatio < 1.0f);
            const bool wheelMomentum    = g && (g->WheelingWindowReleaseTimer > 0.0f);
            const bool hoverCountdown   = g && (g->HoverItemDelayId != 0) &&
                                          !spatial::ui::WasTooltipRenderedThisFrame() &&
                                          (g->HoverItemDelayTimer < (g->Style.HoverDelayNormal + 0.08f));
            const bool draggingItem     = ImGui::IsAnyItemActive() && !io.WantTextInput;
            const bool tier1Smooth      = (settleFrames > 0) ||
                                          spatial::ui::HasActiveWidgetAnimations() ||
                                          ImGui::IsAnyMouseDown() ||
                                          draggingItem ||
                                          dimTransitioning ||
                                          wheelMomentum ||
                                          hoverCountdown ||
                                          app->hasActiveVisualMotion();

            if (presentHr == DXGI_STATUS_OCCLUDED) {
                // Window completely hidden behind fullscreen app or locked desktop -> ultra-low power
                idleGateActive = !app->isHearingTestActive();
                MsgWaitForMultipleObjectsEx(0, nullptr, 50, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            } else if (tier1Smooth) {
                idleGateActive = false;
                if (!isFocused && !app->isHearingTestActive()) {
                    // Unfocused active motion (e.g., visible Soundstage/Workshop radar) -> gentle ~30 FPS cap
                    MsgWaitForMultipleObjectsEx(0, nullptr, 30, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
                } else if (frameMs < 4.0) {
                    // Safety guard ONLY if GPU driver globally forces VSync OFF (prevents 1000+ FPS runaway spin!)
                    MsgWaitForMultipleObjectsEx(0, nullptr, 10, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
                }
            } else {
                // Static UI frame settled -> engage 0-FPS Idle Gate & wait for input/timer/worker wakeup!
                idleGateActive = true;
                DWORD waitMs = 200u;
                if (isFocused && io.WantTextInput) {
                    waitMs = 120u;
                } else if ((isFocused && app->activePage() == spatial::AppPage::AppsGlobal) ||
                           app->activePage() == spatial::AppPage::Soundstage) {
                    waitMs = 100u;
                }
                MsgWaitForMultipleObjectsEx(0, nullptr, waitMs, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            }
        }
    }

    KillTimer(hwnd, 1);

    if (g_isOsShutdown) {
        // Real OS logoff/shutdown already completed synchronous audio-route & config restoration
        // inside WM_ENDSESSION. Skip explorer.exe RPC (Shell_NotifyIconW), D3D11 teardown, and
        // blocking WinHTTP joins; avoid destroying `app` if a wedged worker was detached on timeout.
        g_app = nullptr;
        app.release();
        if (hSingleMutex) CloseHandle(hSingleMutex);
        return 0;
    }

    // CRITICAL SHUTDOWN ORDER: Detach tray icon + OSD + destroy HWND FIRST so Windows
    // explorer.exe taskbar can NEVER send synchronous messages while audio threads stop!
    app->detachShellUi();
    g_app = nullptr;

    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();

    CleanupDeviceD3D();
    DestroyWindow(hwnd);
    UnregisterClassW(kMainWindowClass, hInstance);
    if (appIcon) DestroyIcon(appIcon);

    // Now safely stop MTA control worker, restore Global Mode default device, stop WASAPI & watchdog!
    app->shutdown();
    app.reset();
    RoUninitialize();
    if (hSingleMutex) CloseHandle(hSingleMutex);
    return 0;
}
