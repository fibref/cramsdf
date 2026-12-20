#include "atlas.h"
#include "config.h"
#include "renderer.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <windowsx.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

struct AppState {
    testbed::TestbedConfig cfg;
    testbed::GlyphAtlas atlas;
    testbed::OrbitCamera camera;
    testbed::SceneRenderer renderer;
    std::filesystem::path config_path;
    std::filesystem::path export_dir = std::filesystem::current_path();
    bool has_config_file = false;

    bool dragging_orbit = false;
    bool dragging_pan = false;
    int last_x = 0;
    int last_y = 0;

    HWND hwnd = nullptr;
    bool should_close = false;
};

void update_window_title(AppState& app) {
    if (!app.hwnd) return;
    std::ostringstream oss;
    oss << "cramsdf testbed | '" << app.cfg.letter << "' (U+" << std::hex << std::uppercase
        << app.cfg.codepoint << std::dec << ")"
        << " | alg: " << testbed::algorithm_name(app.cfg.algorithm)
        << " | mode: " << testbed::render_mode_name(app.cfg.mode)
        << " | atlas: " << app.atlas.width << "x" << app.atlas.height
        << " | spread: " << app.atlas.spread;
    std::string title = oss.str();

    int wlen = MultiByteToWideChar(CP_UTF8, 0, title.data(), static_cast<int>(title.size()), nullptr, 0);
    if (wlen > 0) {
        std::wstring wtitle(static_cast<size_t>(wlen), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, title.data(), static_cast<int>(title.size()), wtitle.data(), wlen);
        SetWindowTextW(app.hwnd, wtitle.c_str());
    }
}

bool reload_and_upload(AppState& app) {
    testbed::TestbedConfig next_cfg = app.cfg;
    if (app.has_config_file) {
        std::string err;
        if (!testbed::load_config(app.config_path, next_cfg, err)) {
            std::cerr << "[config] " << err << "\n";
            return false;
        }
    }

    testbed::GlyphAtlas next_atlas;
    std::string err;
    if (!testbed::generate_glyph_atlas(next_cfg, next_atlas, err)) {
        std::cerr << "[atlas] " << err << "\n";
        return false;
    }

    app.cfg = std::move(next_cfg);
    app.atlas = std::move(next_atlas);
    app.renderer.upload_atlas(app.atlas);
    update_window_title(app);

    std::cout << "[atlas] Generated '" << app.cfg.letter << "' (" << app.atlas.width << "x"
              << app.atlas.height << ", spread=" << app.atlas.spread
              << ", alg=" << testbed::algorithm_name(app.cfg.algorithm) << ")\n";

    if (app.cfg.save_png) {
        std::error_code ec;
        std::filesystem::create_directories(app.export_dir, ec);
        std::string png_err;
        if (testbed::save_atlas_pngs(app.atlas, app.export_dir, png_err)) {
            std::cout << "[atlas] Saved sdf.png and cmsdf.png to " << app.export_dir.string() << "\n";
        } else {
            std::cerr << "[atlas] " << png_err << "\n";
        }
    }
    return true;
}

void print_controls() {
    std::cout << "\nControls:\n"
              << "  Left-drag       : Orbit camera\n"
              << "  Right/Mid-drag  : Pan camera\n"
              << "  Scroll wheel    : Zoom\n"
              << "  W/A/S/D/Q/E     : Move camera target\n"
              << "  R               : Reset camera\n"
              << "  1..5 / M        : Mode (1:CMSDF 2:SDF 3:Ch0 4:Ch1 5:Flag)\n"
              << "  F5              : Reload config & regenerate atlas\n"
              << "  P               : Save atlas PNGs (sdf.png, cmsdf.png)\n"
              << "  S               : Save rendered frame (render_<mode>.png)\n"
              << "  Esc             : Quit\n\n";
}

void print_usage() {
    std::cout << "Usage: cramsdf_testbed [path/to/testbed.conf] [options]\n\n"
              << "Options:\n"
              << "  --export-modes <list>  Export rendered PNGs headless and exit.\n"
              << "                         <list> is 'all' or comma-separated modes:\n"
              << "                         cmsdf, sdf, ch0, ch1, flag\n"
              << "  --export-dir <dir>     Output directory for exported PNGs (default: CWD)\n"
              << "  --front                Set straight-on front camera (yaw=0, pitch=0, dist=1.6)\n"
              << "  --save-png             Also save raw atlas buffers (sdf.png, cmsdf.png)\n"
              << "  --frames <N>           Render N interactive frames and exit\n"
              << "  -h, --help             Show this help message\n";
}

bool parse_export_modes(const std::string& spec,
                        std::vector<testbed::RenderMode>& out,
                        std::string& err) {
    if (spec.empty()) {
        err = "--export-modes requires a non-empty mode list";
        return false;
    }

    auto append_unique = [&out](testbed::RenderMode mode) {
        if (std::find(out.begin(), out.end(), mode) == out.end()) {
            out.push_back(mode);
        }
    };

    std::stringstream ss(spec);
    std::string token;
    while (std::getline(ss, token, ',')) {
        std::string low = token;
        std::transform(low.begin(), low.end(), low.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        if (low == "all") {
            append_unique(testbed::RenderMode::Cmsdf);
            append_unique(testbed::RenderMode::Sdf);
            append_unique(testbed::RenderMode::Channel0);
            append_unique(testbed::RenderMode::Channel1);
            append_unique(testbed::RenderMode::Flag);
            continue;
        }
        testbed::RenderMode mode{};
        if (!testbed::parse_render_mode(token, mode)) {
            err = "Invalid mode in --export-modes: '" + token +
                  "' (expected cmsdf, sdf, ch0, ch1, flag, or all)";
            return false;
        }
        append_unique(mode);
    }

    if (out.empty()) {
        err = "--export-modes produced no valid modes";
        return false;
    }
    return true;
}

std::filesystem::path find_default_config(const char* argv0) {
    std::filesystem::path cwd_conf = std::filesystem::current_path() / "testbed.conf";
    if (std::filesystem::exists(cwd_conf)) return cwd_conf;

    std::error_code ec;
    std::filesystem::path exe_dir = std::filesystem::weakly_canonical(argv0, ec).parent_path();
    if (!exe_dir.empty()) {
        std::filesystem::path exe_conf = exe_dir / "testbed.conf";
        if (std::filesystem::exists(exe_conf)) return exe_conf;
    }
    return {};
}

LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* app = reinterpret_cast<AppState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!app) {
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    switch (msg) {
    case WM_CLOSE:
        app->should_close = true;
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        app->should_close = true;
        PostQuitMessage(0);
        return 0;
    case WM_SIZE: {
        int w = LOWORD(lp);
        int h = HIWORD(lp);
        if (wp != SIZE_MINIMIZED && w > 0 && h > 0) {
            app->renderer.resize(w, h);
        }
        return 0;
    }
    case WM_LBUTTONDOWN:
        app->dragging_orbit = true;
        app->last_x = GET_X_LPARAM(lp);
        app->last_y = GET_Y_LPARAM(lp);
        SetCapture(hwnd);
        return 0;
    case WM_LBUTTONUP:
        app->dragging_orbit = false;
        if (!app->dragging_pan) ReleaseCapture();
        return 0;
    case WM_RBUTTONDOWN:
    case WM_MBUTTONDOWN:
        app->dragging_pan = true;
        app->last_x = GET_X_LPARAM(lp);
        app->last_y = GET_Y_LPARAM(lp);
        SetCapture(hwnd);
        return 0;
    case WM_RBUTTONUP:
    case WM_MBUTTONUP:
        app->dragging_pan = false;
        if (!app->dragging_orbit) ReleaseCapture();
        return 0;
    case WM_MOUSEMOVE: {
        int x = GET_X_LPARAM(lp);
        int y = GET_Y_LPARAM(lp);
        float dx = static_cast<float>(x - app->last_x);
        float dy = static_cast<float>(y - app->last_y);
        app->last_x = x;
        app->last_y = y;
        if (app->dragging_orbit) app->camera.orbit(dx, dy);
        if (app->dragging_pan) app->camera.pan(dx, dy);
        return 0;
    }
    case WM_MOUSEWHEEL: {
        float notches = static_cast<float>(GET_WHEEL_DELTA_WPARAM(wp)) / static_cast<float>(WHEEL_DELTA);
        app->camera.zoom(notches);
        return 0;
    }
    case WM_KEYDOWN: {
        if ((lp & (1LL << 30)) != 0) return 0; // Ignore auto-repeat
        switch (wp) {
        case VK_ESCAPE:
            app->should_close = true;
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
            break;
        case 'R':
            app->camera.reset();
            break;
        case '1':
            app->cfg.mode = testbed::RenderMode::Cmsdf;
            update_window_title(*app);
            break;
        case '2':
            app->cfg.mode = testbed::RenderMode::Sdf;
            update_window_title(*app);
            break;
        case '3':
            app->cfg.mode = testbed::RenderMode::Channel0;
            update_window_title(*app);
            break;
        case '4':
            app->cfg.mode = testbed::RenderMode::Channel1;
            update_window_title(*app);
            break;
        case '5':
            app->cfg.mode = testbed::RenderMode::Flag;
            update_window_title(*app);
            break;
        case 'M':
            app->cfg.mode = static_cast<testbed::RenderMode>((static_cast<int>(app->cfg.mode) + 1) % 5);
            update_window_title(*app);
            break;
        case VK_F5:
            reload_and_upload(*app);
            break;
        case 'P': {
            std::error_code ec;
            std::filesystem::create_directories(app->export_dir, ec);
            std::string err;
            if (testbed::save_atlas_pngs(app->atlas, app->export_dir, err)) {
                std::cout << "[atlas] Saved sdf.png and cmsdf.png to " << app->export_dir.string() << "\n";
            } else {
                std::cerr << "[atlas] " << err << "\n";
            }
            break;
        }
        case 'S': {
            std::error_code ec;
            std::filesystem::create_directories(app->export_dir, ec);
            std::filesystem::path out_path =
                app->export_dir / ("render_" + std::string(testbed::render_mode_slug(app->cfg.mode)) + ".png");
            std::string err;
            if (app->renderer.capture_frame(app->camera, app->cfg.mode, out_path, err)) {
                std::cout << "[export] Saved " << out_path.string() << "\n";
            } else {
                std::cerr << "[export] " << err << "\n";
            }
            break;
        }
        default:
            break;
        }
        return 0;
    }
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

} // namespace

int main(int argc, char** argv) {
    AppState app;
    int max_frames = -1;
    bool cli_save_png = false;
    bool front_camera = false;
    std::vector<testbed::RenderMode> export_modes;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--frames" && i + 1 < argc) {
            max_frames = std::atoi(argv[++i]);
        } else if (arg == "--export-modes" && i + 1 < argc) {
            std::string err;
            if (!parse_export_modes(argv[++i], export_modes, err)) {
                std::cerr << err << "\n";
                return 1;
            }
        } else if (arg == "--export-dir" && i + 1 < argc) {
            app.export_dir = argv[++i];
        } else if (arg == "--front") {
            front_camera = true;
        } else if (arg == "--save-png") {
            cli_save_png = true;
        } else if (arg == "--help" || arg == "-h") {
            print_usage();
            return 0;
        } else if (!arg.empty() && arg[0] != '-' && app.config_path.empty()) {
            app.config_path = arg;
            app.has_config_file = true;
        } else {
            std::cerr << "Unknown or incomplete argument: " << arg << "\n";
            print_usage();
            return 1;
        }
    }

    if (front_camera) {
        app.camera.yaw = 0.0f;
        app.camera.pitch = 0.0f;
        app.camera.distance = 1.6f;
    }

    if (!app.has_config_file) {
        auto found = find_default_config(argv[0]);
        if (!found.empty()) {
            app.config_path = found;
            app.has_config_file = true;
        }
    }

    if (app.has_config_file) {
        std::string err;
        if (!testbed::load_config(app.config_path, app.cfg, err)) {
            std::cerr << "[config] " << err << "\n";
            return 1;
        }
        std::cout << "[config] Loaded " << app.config_path.string() << "\n";
    } else {
        std::cout << "[config] No testbed.conf found; using built-in defaults\n";
    }

    if (cli_save_png) {
        app.cfg.save_png = true;
    }

    {
        std::string err;
        if (!testbed::generate_glyph_atlas(app.cfg, app.atlas, err)) {
            std::cerr << "[atlas] " << err << "\n";
            return 1;
        }
        std::cout << "[atlas] Generated '" << app.cfg.letter << "' (" << app.atlas.width << "x"
                  << app.atlas.height << ", spread=" << app.atlas.spread
                  << ", alg=" << testbed::algorithm_name(app.cfg.algorithm) << ")\n";
        if (app.cfg.save_png) {
            std::error_code ec;
            std::filesystem::create_directories(app.export_dir, ec);
            std::string png_err;
            if (testbed::save_atlas_pngs(app.atlas, app.export_dir, png_err)) {
                std::cout << "[atlas] Saved sdf.png and cmsdf.png to " << app.export_dir.string() << "\n";
            } else {
                std::cerr << "[atlas] " << png_err << "\n";
            }
        }
    }

    HINSTANCE hinst = GetModuleHandleW(nullptr);
    const wchar_t* kClassName = L"CramsdfTestbedWindow";

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = window_proc;
    wc.hInstance = hinst;
    wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
    wc.lpszClassName = kClassName;
    if (!RegisterClassExW(&wc)) {
        std::cerr << "[win32] RegisterClassExW failed\n";
        return 1;
    }

    RECT rect{ 0, 0, app.cfg.width, app.cfg.height };
    AdjustWindowRect(&rect, WS_OVERLAPPEDWINDOW, FALSE);

    app.hwnd = CreateWindowExW(
        0,
        kClassName,
        L"cramsdf testbed",
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT,
        CW_USEDEFAULT,
        rect.right - rect.left,
        rect.bottom - rect.top,
        nullptr,
        nullptr,
        hinst,
        nullptr);
    if (!app.hwnd) {
        std::cerr << "[win32] CreateWindowExW failed\n";
        UnregisterClassW(kClassName, hinst);
        return 1;
    }

    SetWindowLongPtrW(app.hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&app));

    {
        std::string err;
        if (!app.renderer.init(app.hwnd, app.cfg.width, app.cfg.height, err)) {
            std::cerr << "[renderer] " << err << "\n";
            DestroyWindow(app.hwnd);
            UnregisterClassW(kClassName, hinst);
            return 1;
        }
    }

    app.renderer.upload_atlas(app.atlas);

    if (!export_modes.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(app.export_dir, ec);
        if (ec) {
            std::cerr << "[export] Failed to create export directory '"
                      << app.export_dir.string() << "': " << ec.message() << "\n";
            app.renderer.destroy();
            DestroyWindow(app.hwnd);
            UnregisterClassW(kClassName, hinst);
            return 1;
        }

        int exit_code = 0;
        for (testbed::RenderMode mode : export_modes) {
            std::filesystem::path out_path =
                app.export_dir / ("render_" + std::string(testbed::render_mode_slug(mode)) + ".png");
            std::string err;
            if (app.renderer.capture_frame(app.camera, mode, out_path, err)) {
                std::cout << "[export] Saved " << out_path.string() << "\n";
            } else {
                std::cerr << "[export] Failed to export " << testbed::render_mode_slug(mode)
                          << ": " << err << "\n";
                exit_code = 1;
                break;
            }
        }

        app.renderer.destroy();
        if (IsWindow(app.hwnd)) {
            DestroyWindow(app.hwnd);
        }
        UnregisterClassW(kClassName, hinst);
        return exit_code;
    }

    update_window_title(app);
    print_controls();

    ShowWindow(app.hwnd, SW_SHOW);
    UpdateWindow(app.hwnd);

    LARGE_INTEGER freq{};
    QueryPerformanceFrequency(&freq);
    LARGE_INTEGER prev_counter{};
    QueryPerformanceCounter(&prev_counter);

    int frames_rendered = 0;

    while (!app.should_close) {
        if (max_frames >= 0 && frames_rendered >= max_frames) {
            break;
        }

        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                app.should_close = true;
                break;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (app.should_close) break;

        LARGE_INTEGER now_counter{};
        QueryPerformanceCounter(&now_counter);
        float dt = static_cast<float>(now_counter.QuadPart - prev_counter.QuadPart) /
                   static_cast<float>(freq.QuadPart);
        prev_counter = now_counter;

        if (GetForegroundWindow() == app.hwnd) {
            float fwd = 0.0f;
            float rgt = 0.0f;
            float up = 0.0f;
            if (GetAsyncKeyState('W') & 0x8000) fwd += 1.0f;
            if (GetAsyncKeyState('S') & 0x8000) fwd -= 1.0f;
            if (GetAsyncKeyState('D') & 0x8000) rgt += 1.0f;
            if (GetAsyncKeyState('A') & 0x8000) rgt -= 1.0f;
            if (GetAsyncKeyState('E') & 0x8000) up += 1.0f;
            if (GetAsyncKeyState('Q') & 0x8000) up -= 1.0f;
            app.camera.move(fwd, rgt, up, dt);
        }

        app.renderer.render(app.camera, app.cfg.mode);
        ++frames_rendered;
    }

    app.renderer.destroy();
    if (IsWindow(app.hwnd)) {
        DestroyWindow(app.hwnd);
    }
    UnregisterClassW(kClassName, hinst);
    return 0;
}
