// main_win32.cpp - afebench.exe: the AFE Test Bench application on Windows (SOFTWARE_PLAN.md
// 6): a Win32 window with Direct3D 11 (Dear ImGui backends), the App frame loop, native
// open / save dialogs, settings in %APPDATA%, results in Documents.
//
// Folders:
//   %APPDATA%\AFE Test Bench\settings.json, boardmap.json    (App::Options settings / boardmap)
//   %APPDATA%\AFE Test Bench\logs\actions_*.log (+ .dmp)    debug action log: --debug, a Debug
//                                                            build, or Options > Record user actions
//   Documents\AFE Test Bench\results                         (App::Options outdir)
//   shared\ (fonts, JSON): next to afebench.exe when present (an installed copy; sets
//   AFE_SOFTWARE_DIR for afecore), else the repository's Software folder (compile time).
//
// Scale: integer (the 3.11 skin is pixel art). The first start takes it from the monitor's
// DPI (96 dpi = 100 %); later starts use the stored setting; WM_DPICHANGED (window moved to
// another monitor, display settings changed) re-applies the skin at the new scale.
// A skin or scale change rebuilds the font atlas after the frame (App::end_frame); the
// font texture is then dropped here and recreated by the DX11 backend's next NewFrame().
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <commdlg.h>
#include <d3d11.h>
#include <shellapi.h>
#include <shlobj.h>
#include <dbghelp.h>   // MiniDumpWriteDump (crash record)

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <string>

#include "afe/results.hpp"
#include "app/actionlog.hpp"
#include "app/app.hpp"
#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"
#include "implot.h"
#include "resource.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace fs = std::filesystem;

namespace {

ID3D11Device* g_device = nullptr;
ID3D11DeviceContext* g_context = nullptr;
IDXGISwapChain* g_swap = nullptr;
ID3D11RenderTargetView* g_rtv = nullptr;
bool g_occluded = false;
UINT g_resize_w = 0, g_resize_h = 0;
afeui::App* g_app = nullptr;
HWND g_hwnd = nullptr;

// ---------------------------------------------------------------- strings, folders
std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string narrow(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

fs::path known_folder(REFKNOWNFOLDERID id) {
    PWSTR p = nullptr;
    fs::path r;
    if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_CREATE, nullptr, &p)) && p) r = p;
    CoTaskMemFree(p);
    return r;
}

fs::path exe_dir() {
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (n == 0) return {};
        if (n < buf.size()) {
            buf.resize(n);
            break;
        }
        buf.resize(buf.size() * 2);
    }
    return fs::path(buf).parent_path();
}

// ---------------------------------------------------------------- Direct3D 11
void create_rtv() {
    ID3D11Texture2D* back = nullptr;
    if (SUCCEEDED(g_swap->GetBuffer(0, IID_PPV_ARGS(&back))) && back) {
        g_device->CreateRenderTargetView(back, nullptr, &g_rtv);
        back->Release();
    }
}

void release_rtv() {
    if (g_rtv) {
        g_rtv->Release();
        g_rtv = nullptr;
    }
}

bool create_device(HWND hwnd) {
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    D3D_FEATURE_LEVEL got{};
    HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2, D3D11_SDK_VERSION, &sd,
                                               &g_swap, &g_device, &got, &g_context);
    if (hr == DXGI_ERROR_UNSUPPORTED)   // no hardware device (remote desktop, VM): software
        hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 2, D3D11_SDK_VERSION, &sd, &g_swap,
                                           &g_device, &got, &g_context);
    if (FAILED(hr)) return false;
    create_rtv();
    return true;
}

void destroy_device() {
    release_rtv();
    if (g_swap) g_swap->Release();
    if (g_context) g_context->Release();
    if (g_device) g_device->Release();
    g_swap = nullptr;
    g_context = nullptr;
    g_device = nullptr;
}

int scale_for_dpi(float dpi_scale) { return std::clamp(static_cast<int>(std::lround(dpi_scale)), 1, 4); }

// ---------------------------------------------------------------- native file dialog
std::string file_dialog(bool save, const std::string& title, const std::string& initial) {
    fs::path init(widen(initial));
    std::wstring dir = init.has_parent_path() ? init.parent_path().wstring() : std::wstring();
    std::wstring name = init.filename().wstring();
    std::wstring wtitle = widen(title);
    std::wstring ext = init.extension().wstring();
    if (!ext.empty() && ext[0] == L'.') ext.erase(0, 1);
    // filter: "*.ext" when the proposed name has an extension, then everything
    std::wstring filter;
    if (!ext.empty()) {
        filter += ext + L" files";
        filter.push_back(L'\0');
        filter += L"*." + ext;
        filter.push_back(L'\0');
    }
    filter += L"All files";
    filter.push_back(L'\0');
    filter += L"*.*";
    filter.push_back(L'\0');
    filter.push_back(L'\0');

    std::wstring buf(32768, L'\0');
    std::copy(name.begin(), name.begin() + static_cast<std::ptrdiff_t>(std::min(name.size(), buf.size() - 1)), buf.begin());
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof ofn;
    ofn.hwndOwner = g_hwnd;
    ofn.lpstrFilter = filter.c_str();
    ofn.lpstrFile = buf.data();
    ofn.nMaxFile = static_cast<DWORD>(buf.size());
    ofn.lpstrInitialDir = dir.empty() ? nullptr : dir.c_str();
    ofn.lpstrTitle = wtitle.c_str();
    ofn.lpstrDefExt = ext.empty() ? nullptr : ext.c_str();
    ofn.Flags = OFN_NOCHANGEDIR | OFN_EXPLORER | (save ? OFN_OVERWRITEPROMPT : (OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST));
    if (!dir.empty()) {
        std::error_code ec;
        fs::create_directories(fs::path(dir), ec);   // a proposed results folder may not exist yet
    }
    BOOL ok = save ? GetSaveFileNameW(&ofn) : GetOpenFileNameW(&ofn);
    // the dialog ran its own message loop and took the mouse: release the button ImGui saw
    // go down on the button that opened it
    ImGui::GetIO().AddMouseButtonEvent(0, false);
    if (!ok) return {};
    buf.resize(wcslen(buf.c_str()));
    return narrow(buf);
}

// ---------------------------------------------------------------- window procedure
LRESULT WINAPI wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp)) return 1;
    switch (msg) {
    case WM_SIZE:
        if (wp == SIZE_MINIMIZED) return 0;
        g_resize_w = LOWORD(lp);   // resized in the loop, not here
        g_resize_h = HIWORD(lp);
        return 0;
    case WM_DPICHANGED: {
        if (g_app) {
            int sc = scale_for_dpi(static_cast<float>(HIWORD(wp)) / 96.0f);
            if (sc != g_app->settings.scale) g_app->request_skin(g_app->settings.skin, sc);
        }
        const RECT* r = reinterpret_cast<const RECT*>(lp);
        SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_GETMINMAXINFO: {
        auto* mm = reinterpret_cast<MINMAXINFO*>(lp);
        mm->ptMinTrackSize.x = 640;
        mm->ptMinTrackSize.y = 480;
        return 0;
    }
    case WM_SYSCOMMAND:
        if ((wp & 0xfff0) == SC_KEYMENU) return 0;   // Alt alone: no native menu loop
        break;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ---------------------------------------------------------------- crash record (debug)
// With the action log on: the exception code, the address as module+offset (resolve it
// with the PDB of the same build, e.g. RelWithDebInfo) and a minidump beside the log
// (open the .dmp in Visual Studio with the PDB).  Windows error reporting continues as usual.
LONG WINAPI on_crash(EXCEPTION_POINTERS* ep) {
    if (!afeui::actionlog::enabled()) return EXCEPTION_CONTINUE_SEARCH;
    const EXCEPTION_RECORD* er = ep->ExceptionRecord;
    std::string where = "?";
    HMODULE mod = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           static_cast<LPCWSTR>(er->ExceptionAddress), &mod)) {
        wchar_t name[MAX_PATH] = L"";
        GetModuleFileNameW(mod, name, MAX_PATH);
        char off[32];
        std::snprintf(off, sizeof off, "+0x%llx",
                      static_cast<unsigned long long>(static_cast<const char*>(er->ExceptionAddress) - reinterpret_cast<const char*>(mod)));
        where = narrow(fs::path(name).filename().wstring()) + off;
    }
    char code[32];
    std::snprintf(code, sizeof code, "0x%08lX", static_cast<unsigned long>(er->ExceptionCode));
    afeui::actionlog::write("CRASH", std::string("exception ") + code + " at " + where);
    std::string log = afeui::actionlog::path();
    if (!log.empty()) {
        std::wstring dump = fs::path(widen(log)).replace_extension(L".dmp").wstring();
        HANDLE f = CreateFileW(dump.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f != INVALID_HANDLE_VALUE) {
            MINIDUMP_EXCEPTION_INFORMATION mei{GetCurrentThreadId(), ep, FALSE};
            BOOL ok = MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), f,
                                        static_cast<MINIDUMP_TYPE>(MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithThreadInfo),
                                        &mei, nullptr, nullptr);
            CloseHandle(f);
            if (ok) afeui::actionlog::write("CRASH", "minidump " + narrow(dump));
        }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

// a C++ exception nobody caught
void on_terminate() {
    std::string what = "unknown";
    try {
        if (auto e = std::current_exception()) std::rethrow_exception(e);
    } catch (const std::exception& x) {
        what = x.what();
    } catch (...) {
    }
    afeui::actionlog::write("CRASH", "uncaught C++ exception: " + what);
    std::abort();
}

}  // namespace

int WINAPI WinMain(HINSTANCE inst, HINSTANCE, LPSTR, int show) {
    ImGui_ImplWin32_EnableDpiAwareness();
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);   // shell dialogs

    // ---- folders
    fs::path here = exe_dir();
    if (!here.empty() && fs::exists(here / "shared" / "fonts") && fs::exists(here / "shared" / "json"))
        _wputenv_s(L"AFE_SOFTWARE_DIR", here.wstring().c_str());
    fs::path appdata = known_folder(FOLDERID_RoamingAppData) / L"AFE Test Bench";
    fs::path results = known_folder(FOLDERID_Documents) / L"AFE Test Bench" / L"results";
    std::error_code ec;
    fs::create_directories(appdata, ec);
    fs::create_directories(results, ec);
    bool first_start = !fs::exists(appdata / L"settings.json");
    SetUnhandledExceptionFilter(on_crash);   // writes only while the action log is on
    std::set_terminate(on_terminate);

    // ---- window: 1280 x 900 at 100 %, scaled for the primary monitor
    float dpi = ImGui_ImplWin32_GetDpiScaleForMonitor(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY));
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof wc;
    wc.style = CS_CLASSDC;
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = inst;
    // the icon of the taskbar / Alt+Tab (large) and of the title bar (small); res/afebench.rc
    // (no LR_SHARED: its cache ignores the size, the second call would return the large icon)
    auto load_icon = [inst](int cx, int cy) {
        return static_cast<HICON>(LoadImageW(inst, MAKEINTRESOURCEW(IDI_AFEBENCH), IMAGE_ICON, GetSystemMetrics(cx),
                                             GetSystemMetrics(cy), LR_DEFAULTCOLOR));
    };
    wc.hIcon = load_icon(SM_CXICON, SM_CYICON);
    wc.hIconSm = load_icon(SM_CXSMICON, SM_CYSMICON);
    wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
    wc.lpszClassName = L"AfeTestBench";
    RegisterClassExW(&wc);
    g_hwnd = CreateWindowExW(0, wc.lpszClassName, L"AFE Test Bench", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                             static_cast<int>(1280 * dpi), static_cast<int>(900 * dpi), nullptr, nullptr, inst, nullptr);
    if (!g_hwnd || !create_device(g_hwnd)) {
        destroy_device();
        MessageBoxW(nullptr, L"Direct3D 11 is not available.", L"AFE Test Bench", MB_ICONERROR);
        UnregisterClassW(wc.lpszClassName, inst);
        return 1;
    }
    ShowWindow(g_hwnd, show == SW_SHOWDEFAULT ? SW_SHOWMAXIMIZED : show);
    UpdateWindow(g_hwnd);

    // ---- ImGui, ImPlot, backends
    IMGUI_CHECKVERSION();
    ImGuiContext* ctx = ImGui::CreateContext();
    ImPlotContext* pctx = ImPlot::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;   // the App keeps its own settings (window places are per session)
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    ImGui_ImplWin32_Init(g_hwnd);
    ImGui_ImplDX11_Init(g_device, g_context);

    {
        afeui::App::Options o;
        o.font_dir = afe::software_dir() + "/shared/fonts";
        o.outdir = narrow(results.wstring());
        o.settings_path = narrow((appdata / L"settings.json").wstring());
        o.boardmap_path = narrow((appdata / L"boardmap.json").wstring());
        o.threaded = true;
        o.caption = false;   // the native title bar
        o.log_dir = narrow((appdata / L"logs").wstring());   // debug action logs (actionlog.hpp)
        o.debug = std::wstring(GetCommandLineW()).find(L"--debug") != std::wstring::npos;
        afeui::App app(o);
        g_app = &app;
        app.file_dialog = file_dialog;
        app.open_document = [](const std::string& path) {
            ShellExecuteW(nullptr, L"open", widen(path).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        };
        if (first_start) app.apply_skin(app.settings.skin, scale_for_dpi(dpi));   // before the first frame
        app.take_font_changed();   // the backend creates the font texture in its first NewFrame

        const float clear[4] = {0.5f, 0.5f, 0.5f, 1.0f};
        bool done = false;
        while (!done && !app.quit) {
            MSG msg;
            while (PeekMessageW(&msg, nullptr, 0U, 0U, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
                if (msg.message == WM_QUIT) done = true;
            }
            if (done) break;
            if (g_occluded && g_swap->Present(0, DXGI_PRESENT_TEST) == DXGI_STATUS_OCCLUDED) {
                Sleep(10);   // minimised / locked: the workers keep running, no drawing
                continue;
            }
            g_occluded = false;
            if (g_resize_w != 0 && g_resize_h != 0) {
                release_rtv();
                g_swap->ResizeBuffers(0, g_resize_w, g_resize_h, DXGI_FORMAT_UNKNOWN, 0);
                g_resize_w = g_resize_h = 0;
                create_rtv();
            }

            ImGui_ImplDX11_NewFrame();
            ImGui_ImplWin32_NewFrame();
            ImGui::NewFrame();
            app.frame();
            ImGui::Render();
            g_context->OMSetRenderTargets(1, &g_rtv, nullptr);
            g_context->ClearRenderTargetView(g_rtv, clear);
            ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
            HRESULT hr = g_swap->Present(1, 0);   // vsync
            g_occluded = hr == DXGI_STATUS_OCCLUDED;

            app.end_frame();   // a requested skin / scale change
            if (app.take_font_changed()) ImGui_ImplDX11_InvalidateDeviceObjects();   // recreated by NewFrame
        }
        g_app = nullptr;
    }   // ~App: settings saved, workers stopped

    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImPlot::DestroyContext(pctx);
    ImGui::DestroyContext(ctx);
    destroy_device();
    DestroyWindow(g_hwnd);
    UnregisterClassW(wc.lpszClassName, inst);
    CoUninitialize();
    return 0;
}
